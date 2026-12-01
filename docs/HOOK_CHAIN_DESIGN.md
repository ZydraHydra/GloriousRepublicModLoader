# Design: MinHook-owned single hook per target + GRML dispatcher

**Status:** PROPOSED — not implemented. Recorded so it can be built later.
**Date:** 2026-12-01
**Related code:** `src/runtime/tesmio_bridge.cpp` (`tsmInstallInlineHook`, `OwnedInlineHook`,
`OwnedManualHook`, `rollbackPluginHooks`, `shutdown`)
**Related bug:** Space Race [1.2.0.9] — `space-race.resources` / `spacerace` / `tramdo`
inline hooks failed to install because MinHook cannot hook an already-hooked target.

---

## 1. Background

GRML hosts Tesmio API v4 / RML v1 plugins. A plugin installs an inline hook by calling the
host callback `installInlineHook(target, detour, &trampoline, expect, stolen, label)`
(`tesmio_bridge.cpp`). The plugin's detour does pre-work, calls `trampoline` to run the
original, then does post-work.

Today `tsmInstallInlineHook` delegates to **MinHook** (`MH_CreateHook` / `MH_EnableHook`).
MinHook is a mature inline-hook engine that **relocates instructions** (fixes up RIP-relative
operands and relative branches in the stolen prologue). That makes it the right tool for
hooking an arbitrary function from just its address.

**MinHook's hard limitation:** it does not support hooking the same target twice. A second
`MH_CreateHook` on the same address returns `MH_ERROR_ALREADY_CREATED`, and MinHook cannot
relocate the `FF 25 00000000 <addr>` absolute jump that the first hook wrote. So when several
plugins legitimately hook the same engine choke point (e.g. `ResourceGet`, `TickAllBuildings`,
`CanUseBuilding`), the 2nd..Nth plugin's hook fails.

### Current shipped fix (the "hybrid")
A narrow manual branch was added: if the target already begins with `FF 25 00000000`, GRML
builds the trampoline by hand (copy the stolen bytes + append `jmp target+stolen`) and writes a
14-byte `FF 25` jump to the new detour. This chains correctly and is low risk, but it is a
second, non-MinHook code path. This document describes the alternative "mostly MinHook"
architecture that avoids a second inline-hook implementation by making GRML the single owner of
each target's hook.

---

## 2. Goals / non-goals

**Goals**
- Use MinHook for the actual inline patch on every target (one MinHook hook per unique target).
- Support N plugins on one target with correct onion ordering (pre/post composition).
- Keep the existing plugin ABI (`installInlineHook` signature and the `trampoline` out-param
  contract) working without plugin changes.
- Correct rollback on plugin failure and on shutdown.
- Handle targets already hooked outside GRML (foreign hook / another loader) safely.

**Non-goals**
- Replacing IAT hooks (they already chain via slot save/restore; leave as is).
- Changing GRML's own core hooks (DX11 Present/ResizeBuffers, DirectInput, CreateFileW, VFS,
  modal guard) — those are single-owner already.
- Relocating arbitrary prologues ourselves (MinHook keeps doing that).

---

## 3. Architecture

### 3.1 Single owner + dispatcher
GRML keeps a registry keyed by **target address**. For each unique target there is exactly one
MinHook hook, whose detour is a **GRML dispatcher**. Plugins are entries in an ordered chain
list attached to that target.

```
game calls target
   -> MinHook trampoline (GRML dispatcher detour)
        -> plugin[last]  detour  (pre) -> per-plugin tramp -> real original (MinHook trampoline)
        -> plugin[last-1] detour (pre) -> per-plugin tramp -> plugin[last] ...
        -> plugin[0] detour ...
```

Each plugin receives, as its `trampoline` out-param, a **GRML-built per-plugin trampoline**
that invokes "the rest of the chain after this plugin" (the next plugin's detour, or the real
original for the last plugin). This reproduces the onion while MinHook is used only once.

### 3.2 Data structures (sketch)

```cpp
struct ChainEntry {
    void*    detour;        // plugin's detour function
    void*    trampoline;    // GRML-built: runs the rest of the chain (or real original)
    std::string pluginId;
};

struct HookTarget {
    void*                   target;
    size_t                  stolen;        // bytes MinHook displaced
    void*                   mhookTramp;    // MinHook's trampoline to the real original
    std::vector<ChainEntry> chain;         // ordered, load order
};

// key: target address -> HookTarget
std::unordered_map<void*, HookTarget> g_hookTargets;
```

The per-plugin trampoline is a small executable stub (VirtualAlloc RWX) that jumps/calls the
"next" pointer. Simplest form: a 14-byte `FF 25 00000000 <next>` where `<next>` is patched to
point at the next plugin's detour, or at `mhookTramp` for the last plugin. (Alternative: a
single shared stub that indexes a per-thread slot — more complex, not needed initially.)

### 3.3 Install flow (`tsmInstallInlineHook`)
1. Validate args (`stolen >= 14`, readable).
2. Look up `target` in `g_hookTargets`.
   - **Not present:** create the `HookTarget`; `MH_CreateHook(target, dispatcher, &mhookTramp)`
     + `MH_EnableHook`. Enforce the `expect` byte check here (pristine prologue) exactly as
     today. If `expect` mismatches and the target is not already a GRML hook → refuse
     ("expected bytes mismatch").
   - **Present:** it's a GRML-owned target; skip MinHook. Do **not** require `expect` to match
     (the bytes are the dispatcher's jump).
3. Build the per-plugin trampoline for the new entry, pointing at the previous chain tail
   (the existing last entry's "next", or `mhookTramp` if the chain was empty).
4. Append the new `ChainEntry` to `chain`. Patch the previous tail's "next" to the new
   detour (if the trampolines are mutable), or build each trampoline to reference a stable
   per-entry slot that GRML updates.
5. Return the per-plugin trampoline via `*trampoline`.

### 3.4 Dispatcher detour
A single generic function. It must call the chain in order with correct pre/post semantics.
Because each plugin's detour already contains "pre → call tramp → post", the dispatcher simply
invokes `chain[0].detour` with `chain[0].trampoline`; the per-plugin trampolines cascade the
rest. The dispatcher itself does not need to know the plugins' signatures beyond the first call
— but note the detour signature must match the target function's signature, which GRML cannot
know generically. **Open issue:** the dispatcher is target-specific by signature. See §6.

### 3.5 Rollback / shutdown
- **Plugin failure / unload:** remove that plugin's `ChainEntry`; rebuild the affected
  per-plugin trampolines so the chain stays contiguous (the removed plugin's neighbours now
  link directly). If the chain becomes empty, `MH_RemoveHook(target)` and erase the `HookTarget`.
- **Shutdown:** `MH_RemoveHook` every target (MinHook restores the original bytes), free the
  per-plugin trampolines and executable stubs.

---

## 4. Why this is "mostly MinHook"
- MinHook performs every actual inline patch and every instruction relocation.
- GRML never hand-writes a jump over a *pristine* prologue; it only builds tiny per-plugin
  trampoline stubs that jump to the next detour.
- The manual `FF 25` copy path from the hybrid is not needed for GRML-owned targets; it is kept
  only as a last-resort fallback for a target already hooked by something GRML did not create.

---

## 5. Comparison with the shipped hybrid

| Aspect | Shipped hybrid (manual chaining) | This design (dispatcher) |
|---|---|---|
| Inline patch mechanism | MinHook for pristine, manual `FF 25` for already-hooked | MinHook for every target (one per target) |
| Code size | ~40 lines, one new branch | Registry + dispatcher + per-plugin trampolines + rebuild logic |
| Plugin ABI change | none | none (trampoline out-param kept) |
| Chaining correctness | correct (onion) | correct (onion) |
| Foreign (non-GRML) hook on target | handled by `FF 25` detection | needs same fallback |
| Risk | low (narrow) | higher (new dispatcher, signature issue) |
| Conceptual model | "extend the chain" | "execute once, fan out in order" |

---

## 6. Open issues to resolve before implementing
1. **Dispatcher signature.** A generic dispatcher cannot know the target function's parameter
   list/return type. Options:
   - Make the dispatcher target-specific: GRML generates/uses a small typed stub per distinct
     signature (the plugin would need to declare it, or GRML infers from the detour — not
     possible generically).
   - Keep the *plugin's* detour as the MinHook detour for the **first** plugin (so the signature
     is the plugin's own), and only use the dispatcher for subsequent plugins — but then the
     first plugin is special-cased and the chain order is fixed.
   - This is the main blocker; the hybrid avoids it entirely because each plugin's own detour is
     the MinHook detour and GRML only supplies a trampoline.
2. **Per-plugin trampoline mutability.** If built as `FF 25 <next>`, updating the chain on
   removal requires either rebuilding stubs or patching the `<next>` pointer. Choose one.
3. **Re-entrancy / thread safety.** The dispatcher runs on game threads; chain mutation happens
   at load/unload. Need the same lock discipline as today (`g_compatMutex`) and a guarantee that
   no mutation happens while a target is executing (acceptable: load/unload is single-threaded
   at startup/shutdown).
4. **Plugin calling `trampoline` more than once, or storing it.** The per-plugin trampoline must
   remain valid for the plugin's lifetime; document this.
5. **Interaction with `expect`.** For GRML-owned targets the expect check is skipped; ensure a
   plugin can't accidentally hook a wrong address that GRML already owns (it can't — GRML owns
   it only after a prior successful validated hook).

---

## 7. Rollout
- Land behind the existing `tsmInstallInlineHook` entry point; no plugin/manifest changes.
- Keep the hybrid's `FF 25` fallback for foreign hooks.
- Verify with the Space Race set + the user's existing Tesmio plugins (camera, daynight,
  resources, tramdo, waittime, etc.) that shared sites chain and roll back correctly.

## 8. Verification checklist
- `space-race.resources` loads, `ResourceGet` chains onto `local.resources`.
- `spacerace` `TickAllBuildings` chains onto `experts`; `5/5 hooks`.
- `tramdo CanUseBuilding` chains onto `spacerace`.
- Force a plugin to fail after hooking → its neighbours relink; no dangling jumps.
- Shutdown restores original bytes (no crash on process exit).