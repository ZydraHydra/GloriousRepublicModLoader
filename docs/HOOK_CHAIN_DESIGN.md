# Inline Hook Chaining — Implemented Design + Future Dispatcher Option

**Status:** IMPLEMENTED (retarget chaining) — dispatcher design in §6 is PROPOSED / not built.
**Date:** 2026-12-01
**Shared code:** `src/common/jump_decode.hpp` (`decodeHookJump`, `retargetHookJump`, `restorePatch`, `allocNear`)
**Call sites:** `src/runtime/tesmio_bridge.cpp` (`tsmInstallInlineHook` → `installChainedInlineHook`),
`src/runtime/hook_manager.cpp` (`GrmlHookApi::CreateHook` / `CreateApiHook` → `tryChainHook`)
**Tests:** `tests/jump_chain_test.cpp` (`grml_jump_tests`, 7 tests)
**Trigger:** Space Race [1.2.0.9] — `space-race.experts` / `space-race.resources` / `spacerace` / `tramdo`
all hook the same engine choke points.

---

## 1. Background

GRML hosts Tesmio API v4 / RML v1 plugins (`tesmio_bridge.cpp`) and GRML-native v2 plugins
(`hook_manager.cpp`). Both install inline hooks through **MinHook**.

MinHook is the right tool for a *pristine* target: it relocates the stolen prologue (fixing up
RIP-relative operands and relative branches) and writes `E9 rel32` at the entry. Its hard
limitation is that it cannot hook a target twice — a second `MH_CreateHook` returns
`MH_ERROR_ALREADY_CREATED`, and it cannot relocate an existing hook's jump. Several plugins
legitimately share choke points (`ResourceGet`, `TickAllBuildings`, `CanUseBuilding`), so the
2nd..Nth plugin needs a different mechanism.

---

## 2. Implemented design: retarget the existing jump

When `decodeHookJump()` recognises that the target already begins with a hook jump, GRML does
**not** patch the prologue. It rewrites only the *destination operand* of the jump the previous
hook installed:

```
before:  target: E9 <rel32 -> detourA>        (MinHook's hook, plugin A)
after :  target: E9 <rel32 -> detourB>        (plugin B, chained)

plugin B's "trampoline"/"original" = detourA
=> calling it runs plugin A, which calls its own original (MinHook trampoline) => real function
```

The chain is therefore LIFO: the newest plugin runs first and reaches the older ones through its
`original` pointer, exactly like the `pre → call original → post` contract plugins already use.

Supported entry forms (all decoded by `decodeHookJump`):

| Form | Bytes | Retarget operation |
|---|---|---|
| `E9 rel32` (MinHook) | 5 | rewrite `rel32`; allocate a nearby relay if the detour is out of ±2 GiB |
| `FF 25 disp32` | 6+ | `disp == 0`: rewrite the inline 8-byte slot. `disp != 0`: allocate our own slot and repoint `disp32` (never touches a shared IAT entry) |
| `EB rel8` (MinHook `patchAbove`) | 2 | follow to the `E9 rel32` five bytes earlier and retarget that |
| `48 B8 imm64 FF E0` | 12 | rewrite `imm64` |
| `49 BB imm64 41 FF E3` | 13 | rewrite `imm64` |
| `48 B8 imm64 50 C3` | 13 | rewrite `imm64` |
| `68 imm32 C3` | 6 | refused (cannot carry a 64-bit address) |

Each patch records `{address, size, previous bytes}` in a `grml::jump::Patch`, so rollback
restores the previous link exactly (`restorePatch`), in reverse install order.

Anything that is *not* a recognised jump is still refused rather than guessed at.

---

## 3. Post-mortem: why the first implementation crashed

The first shipped version did this instead:

```cpp
// WRONG — do not reintroduce
copy 14 bytes of the target
write FF 25 00000000 <detourB> over the target   // 14 bytes
trampoline = FF 25 00000000 <detourA>
```

That is unsound whenever the previous hook stole **fewer than 14 bytes**, which is the normal
case. `TickAllBuildings` (RVA `0x1523B0`) begins:

```
48 8B C4   mov rax, rsp     (3)
55         push rbp         (4)
41 54      push r12         (6)   <- MinHook's stolen length
```

MinHook's trampoline resumes at `target + 6` — which, after the 14-byte overwrite, was the middle
of the new jump's 8-byte detour pointer. The first in-game tick executed those pointer bytes as
code and faulted:

```
[CrashGuard] FATAL 0xC0000005 in module 'SOVIET64.exe' (+0x1523B6)
```

`+0x1523B6` = `target + 6`. Menu/boot smoke tests passed because the hook is not called until the
simulation ticks, which is why the crash only appeared after loading a save.

**Rule:** chaining must never write into the bytes the previous hook's trampoline resumes into.
Retargeting the destination operand is the only safe operation, because the instruction stream
and the relocated prologue stay byte-identical.

`tests/jump_chain_test.cpp` reproduces the 6-byte-stolen shape and asserts that
`target + 5 .. target + 15` is byte-identical after chaining.

---

## 4. Install flow (`tsmInstallInlineHook` / `tryChainHook`)

1. Validate args; register the target as an observed symbol (`wrsr.observed.rva_XXXXXXXX`).
2. `decodeHookJump(target, available, &prevDetour)`:
   - **recognised + `executablePtr(prevDetour)`** → `retargetHookJump(target, detour, &patch)`,
     record the patch, return `prevDetour` as the plugin's original. Refuse if retargeting fails
     (never silently fall through to MinHook on a modified target).
   - **not recognised** → `expect` byte check (Tesmio) → MinHook (`MH_CreateHook` +
     `MH_EnableHook`), the pristine path, unchanged.
3. Rollback (`rollbackPluginHooks`) / shutdown: `restorePatch` the chained hooks in reverse order
   first, then `MH_DisableHook`/`MH_RemoveHook` the MinHook ones.

`prevDetour == detour` (a plugin hooking the same site twice) is refused to avoid self-recursion.

---

## 5. Known limitations / caveats

1. **Ordering is LIFO and pre/post nests.** `B → A → real` means A's post-work runs *before* B's
   post-work. That matches the usual "call original in the middle" detour shape, but a plugin that
   assumes it is the outermost hook cannot be satisfied generically.
2. **A plugin that never calls `original` skips the older hooks** — normal hook semantics.
3. **MinHook disable/remove of an inner hook wipes the outer link.** If plugin A is later
   `MH_DisableHook`ed, MinHook restores the pristine prologue and the chained outer hook is gone.
   In practice hooks are installed at startup and only rolled back for failed plugins.
4. **Patching is not thread-suspended.** MinHook suspends threads while patching; the chain patch
   is a plain 4- or 8-byte write. Hooks are installed during plugin init before the simulation
   runs, so this window is not exercised today. If hooks ever become hot-pluggable at runtime,
   reuse MinHook's thread-halt approach.
5. **`expect` is not re-checked on a chained target** — the bytes are a jump by definition; the
   destination was validated instead (`executablePtr`).

---

## 6. Future option: MinHook-owned single hook + GRML dispatcher (NOT implemented)

Recorded for later. Instead of one inline patch per plugin, GRML would own exactly one MinHook
hook per unique target whose detour is a GRML dispatcher, with an ordered list of plugin entries:

```
game calls target
   -> MinHook trampoline (GRML dispatcher)
        -> plugin[last]   detour -> its trampoline -> next entry ...
        -> plugin[0]      detour -> its trampoline -> MinHook trampoline -> real function
```

Each plugin still receives a trampoline that runs "the rest of the chain", so the plugin ABI is
unchanged and MinHook remains the only component that relocates instructions.

```cpp
struct ChainEntry {
    void*       detour;
    void*       trampoline;   // GRML-built: runs the rest of the chain, or the real original
    std::string pluginId;
};

struct HookTarget {
    void*                   target;
    size_t                  stolen;
    void*                   mhookTramp;   // MinHook trampoline to the real original
    std::vector<ChainEntry> chain;        // load order
};
```

**Blocker (unchanged):** a generic dispatcher cannot know the target's signature. Options are a
per-signature generated stub, or letting the *first* plugin's detour be the MinHook detour (which
fixes the chain order and special-cases the first plugin). The shipped retarget approach avoids
this entirely, because every plugin's own detour remains the entry point and GRML only supplies a
trampoline pointer.

Secondary open issues for that design: mutable per-entry trampolines, chain mutation vs. running
threads, and trampoline lifetime if a plugin stores it.

---

## 7. Verification

| Check | Result |
|---|---|
| `grml_jump_tests` (7) — decode, retarget keeps prologue, 3-deep chain, `FF 25` slot, relay path, `patchAbove`, refusal | pass |
| `grml_tests` / `grml_config_tests` / `grml_proton_tests` (50) | pass |
| Boot smoke test | pass |
| Quick-load `autosave1` (×2) | pass |
| 50 s in-game simulation after load | no crash, `crashGuardHits: []`, `werCrash.found: false` |
| `spacerace TickAllBuildings` chained onto `experts`, `5/5 hooks` | yes |
| `tramdo CanUseBuilding` chained | yes |
| Chain actually executes in-game | yes — `experts` logged `0 experts in the republic…` 2 s into the simulation, reachable only through `spacerace`'s detour |
