// jump_chain_test.cpp — Regression tests for chaining onto an existing inline hook
//
// The bug these lock down: an earlier chain implementation overwrote the target's
// first 14 bytes with an absolute jump. MinHook's trampoline for the *previous*
// hook resumes execution at `target + stolen`, and `stolen` is frequently shorter
// than 14 (the engine's TickAllBuildings steals 6: 48 8B C4 | 55 | 41 54), so the
// previous trampoline resumed inside the new jump's operand and the game crashed
// at target+6 with 0xC0000005. Chaining must therefore only retarget the existing
// jump's destination and never touch the prologue.
#include "common/jump_decode.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

static int g_passed = 0;
static int g_failed = 0;

// Unbuffered so a crash inside a test still shows which one was running.
struct StdoutUnbuffered {
    StdoutUnbuffered() { std::setvbuf(stdout, nullptr, _IONBF, 0); }
} g_stdoutUnbuffered;

#define TEST(name) \
    static void name(); \
    struct name##_runner { \
        name##_runner() { \
            std::printf("  [ RUN  ] %s\n", #name); \
            name(); \
            std::printf("  [  OK  ] %s\n", #name); \
            ++g_passed; \
        } \
    } name##_instance; \
    static void name()

#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            std::printf("  [ FAIL ] %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_failed; \
        } \
    } while (0)

using Fn = int (*)();

static unsigned char* allocExec(size_t n)
{
    auto* p = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    return p;
}

// A function whose first instruction boundary after 5 bytes lands on 6 — the same
// shape as the engine's TickAllBuildings (48 8B C4 | 55 | 41 54), which is what
// makes a 14-byte overwrite fatal.
//
// Allocated within rel32 reach of this module so a plain `E9 rel32` hook (what
// MinHook writes when the target is reachable) fits without a relay.
static constexpr int kBodyValue = 0x11111111;

static unsigned char* makeTargetFunction()
{
    auto* p = grml::jump::allocNear(reinterpret_cast<void*>(&makeTargetFunction), 64);
    if (!p) p = allocExec(64);
    if (!p) return nullptr;
    const unsigned char code[] = {
        0x48, 0x8B, 0xC4,              // mov rax, rsp          (3)
        0x55,                          // push rbp              (4)
        0x41, 0x54,                    // push r12              (6) <- stolen length
        0xB8, 0x11, 0x11, 0x11, 0x11,  // mov eax, kBodyValue   (11)
        0x41, 0x5C,                    // pop r12               (13)
        0x5D,                          // pop rbp               (14)
        0xC3                           // ret
    };
    std::memcpy(p, code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof code);
    return p;
}

// Reproduces what MinHook does: relocate `stolen` prologue bytes into a
// trampoline that jumps back to `target + stolen`, and put `E9 rel32` at target.
static void* installFakeMinHook(unsigned char* target, void* detour, size_t stolen)
{
    auto* tramp = allocExec(64);
    if (!tramp) return nullptr;
    std::memcpy(tramp, target, stolen);
    unsigned char* j = tramp + stolen;
    j[0] = 0xFF; j[1] = 0x25;
    *reinterpret_cast<DWORD*>(j + 2) = 0;
    *reinterpret_cast<void**>(j + 6) = target + stolen;

    DWORD prot = 0;
    VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &prot);
    target[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(
        reinterpret_cast<intptr_t>(detour) - (reinterpret_cast<intptr_t>(target) + 5));
    std::memcpy(target + 1, &rel, sizeof rel);
    VirtualProtect(target, 5, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), target, 5);
    return tramp;
}

// ── First plugin: MinHook-style hook on the target ───────────────────────────

static int   g_aCalls = 0;
static void* g_aTrampoline = nullptr;

static int detourA()
{
    ++g_aCalls;
    return reinterpret_cast<Fn>(g_aTrampoline)();
}

// ── Second plugin: chains on top of detourA ──────────────────────────────────

static int   g_bCalls = 0;
static void* g_bNext = nullptr;

static int detourB()
{
    ++g_bCalls;
    return reinterpret_cast<Fn>(g_bNext)();
}

// ── Third plugin: chains on top of detourB ───────────────────────────────────

static int   g_cCalls = 0;
static void* g_cNext = nullptr;

static int detourC()
{
    ++g_cCalls;
    return reinterpret_cast<Fn>(g_cNext)();
}

TEST(DecodeRecognisesMinHookJump)
{
    auto* fn = makeTargetFunction();
    EXPECT(fn != nullptr);
    if (!fn) return;

    g_aTrampoline = installFakeMinHook(fn, reinterpret_cast<void*>(&detourA), 6);
    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev) == 1);
    EXPECT(prev == reinterpret_cast<void*>(&detourA));
    EXPECT(grml::jump::executablePtr(prev) == 1);

    // Sanity: the fake hook behaves like the real one before we chain.
    g_aCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == kBodyValue);
    EXPECT(g_aCalls == 1);
}

TEST(RetargetLeavesPrologueBytesUntouched)
{
    auto* fn = makeTargetFunction();
    EXPECT(fn != nullptr);
    if (!fn) return;

    unsigned char pristine[16];
    std::memcpy(pristine, fn, sizeof pristine);

    g_aTrampoline = installFakeMinHook(fn, reinterpret_cast<void*>(&detourA), 6);
    EXPECT(g_aTrampoline != nullptr);

    unsigned char hooked[16];
    std::memcpy(hooked, fn, sizeof hooked);   // state the previous hook installed

    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev) == 1);
    EXPECT(prev == reinterpret_cast<void*>(&detourA));

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourB), &patch, 16) == 1);
    EXPECT(patch.valid());

    // The 6 stolen bytes still hold the relocated prologue, so the previous
    // hook's trampoline resumes into valid instructions. Only the rel32 operand
    // (byte 1) may differ. With the old 14-byte overwrite this failed and the
    // process faulted at fn+6.
    EXPECT(std::memcmp(fn + 5, pristine + 5, sizeof pristine - 5) == 0);
    EXPECT(fn[0] == 0xE9);

    // Chained call: B runs first, then A, then the real body.
    g_aCalls = 0;
    g_bCalls = 0;
    g_bNext   = prev;   // "original" handed to the new plugin is the previous detour
    EXPECT(reinterpret_cast<Fn>(fn)() == kBodyValue);
    EXPECT(g_bCalls == 1);
    EXPECT(g_aCalls == 1);

    // Restoring the patch puts the previous hook back on top.
    EXPECT(grml::jump::restorePatch(patch) == 1);
    EXPECT(std::memcmp(fn, hooked, sizeof hooked) == 0);
    g_aCalls = 0;
    g_bCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == kBodyValue);
    EXPECT(g_bCalls == 0);
    EXPECT(g_aCalls == 1);
}

TEST(RetargetChainsThreeDeep)
{
    auto* fn = makeTargetFunction();
    EXPECT(fn != nullptr);
    if (!fn) return;

    g_aTrampoline = installFakeMinHook(fn, reinterpret_cast<void*>(&detourA), 6);

    void* prev1 = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev1) == 1);
    grml::jump::Patch p1;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourB), &p1, 16) == 1);

    void* prev2 = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev2) == 1);
    EXPECT(prev2 == reinterpret_cast<void*>(&detourB));
    grml::jump::Patch p2;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourC), &p2, 16) == 1);

    g_bNext = prev1;
    g_cNext = prev2;

    g_aCalls = 0;
    g_bCalls = 0;
    g_cCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == kBodyValue);
    EXPECT(g_cCalls == 1);
    EXPECT(g_bCalls == 1);
    EXPECT(g_aCalls == 1);

    // Unwind in reverse: C goes away, then B, leaving A on top.
    EXPECT(grml::jump::restorePatch(p2) == 1);
    EXPECT(grml::jump::restorePatch(p1) == 1);
    g_aCalls = 0;
    g_bCalls = 0;
    g_cCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == kBodyValue);
    EXPECT(g_cCalls == 0);
    EXPECT(g_bCalls == 0);
    EXPECT(g_aCalls == 1);
}

// ── FF 25 (absolute, self-contained) previous hook ───────────────────────────

static int g_absCalls = 0;

static int detourAbsA() { ++g_absCalls; return 0x22222222; }
static int detourAbsB() { ++g_absCalls; return 0x33333333; }

static unsigned char* makeAbsoluteJumpFunction(void* dest)
{
    auto* p = allocExec(64);
    if (!p) return nullptr;
    p[0] = 0xFF; p[1] = 0x25;
    *reinterpret_cast<DWORD*>(p + 2) = 0;
    *reinterpret_cast<void**>(p + 6) = dest;
    p[14] = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), p, 16);
    return p;
}

TEST(RetargetAbsoluteJumpSlot)
{
    auto* fn = makeAbsoluteJumpFunction(reinterpret_cast<void*>(&detourAbsA));
    EXPECT(fn != nullptr);
    if (!fn) return;

    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev) == 1);
    EXPECT(prev == reinterpret_cast<void*>(&detourAbsA));

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourAbsB), &patch, 16) == 1);
    // The instruction itself is untouched; only the slot it loads from changed.
    EXPECT(fn[0] == 0xFF && fn[1] == 0x25);
    EXPECT(*reinterpret_cast<void**>(fn + 6) == reinterpret_cast<void*>(&detourAbsB));

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x33333333);
    EXPECT(g_absCalls == 1);

    EXPECT(grml::jump::restorePatch(patch) == 1);
    EXPECT(*reinterpret_cast<void**>(fn + 6) == reinterpret_cast<void*>(&detourAbsA));
    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);
}

// ── rel32 out of range: the chain must bounce through a relay ────────────────

TEST(RetargetUsesRelayWhenDetourOutOfRange)
{
    // Force a target far below this module (>2 GB away) so a direct `E9 rel32`
    // to a detour in this module cannot reach. This is the case where MinHook
    // would allocate a relay, and where our chain must do the same.
    auto* fn = grml::jump::allocNear(reinterpret_cast<void*>(0x10000000), 64);
    EXPECT(fn != nullptr);
    if (!fn) return;
    fn[14] = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), fn, 16);

    const int64_t dist = static_cast<int64_t>(reinterpret_cast<uintptr_t>(&detourAbsB)) -
                         (static_cast<int64_t>(reinterpret_cast<uintptr_t>(fn)) + 5);
    const bool needsRelay = dist < INT32_MIN || dist > INT32_MAX;

    // Previous hook: `E9 rel32` to a nearby stub that absolute-jumps to detourAbsA.
    auto* stub = grml::jump::allocNear(fn, 16);
    EXPECT(stub != nullptr);
    if (!stub) return;
    stub[0] = 0xFF; stub[1] = 0x25;
    *reinterpret_cast<DWORD*>(stub + 2) = 0;
    *reinterpret_cast<void**>(stub + 6) = reinterpret_cast<void*>(&detourAbsA);
    FlushInstructionCache(GetCurrentProcess(), stub, 16);

    const int32_t rel = static_cast<int32_t>(
        reinterpret_cast<intptr_t>(stub) - (reinterpret_cast<intptr_t>(fn) + 5));
    fn[0] = 0xE9;
    std::memcpy(fn + 1, &rel, sizeof rel);
    FlushInstructionCache(GetCurrentProcess(), fn, 5);

    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev) == 1);
    EXPECT(prev == reinterpret_cast<void*>(stub));

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourAbsB), &patch, 16) == 1);
    EXPECT(fn[0] == 0xE9);
    std::printf("    relay path %s (distance %lld)\n",
                needsRelay ? "EXERCISED" : "not needed",
                static_cast<long long>(dist));

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x33333333);
    EXPECT(g_absCalls == 1);

    EXPECT(grml::jump::restorePatch(patch) == 1);
    EXPECT(patch.ownedAlloc == nullptr);
    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);
}

// ── 49 BB <imm64> 41 FF E3 (mov r11, imm64 ; jmp r11) ───────────────────────
TEST(RetargetMovR11Jump)
{
    auto* fn = allocExec(64);
    EXPECT(fn != nullptr);
    if (!fn) return;

    void* destA = reinterpret_cast<void*>(&detourAbsA);
    fn[0] = 0x49; fn[1] = 0xBB;
    std::memcpy(fn + 2, &destA, sizeof(void*));
    fn[10] = 0x41; fn[11] = 0xFF; fn[12] = 0xE3;
    fn[13] = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), fn, 16);

    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 13, &prev) == 1);
    EXPECT(prev == destA);

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourAbsB), &patch, 13) == 1);
    EXPECT(fn[0] == 0x49 && fn[1] == 0xBB);
    EXPECT(fn[10] == 0x41 && fn[11] == 0xFF && fn[12] == 0xE3);

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x33333333);
    EXPECT(g_absCalls == 1);

    EXPECT(grml::jump::restorePatch(patch) == 1);
    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);
}

// ── 48 B8 <imm64> 50 C3 (12 bytes: mov rax, imm64 ; push rax ; ret) ─────────
TEST(RetargetMovRaxPushRet12Bytes)
{
    auto* fn = allocExec(64);
    EXPECT(fn != nullptr);
    if (!fn) return;

    void* destA = reinterpret_cast<void*>(&detourAbsA);
    fn[0] = 0x48; fn[1] = 0xB8;
    std::memcpy(fn + 2, &destA, sizeof(void*));
    fn[10] = 0x50; fn[11] = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), fn, 16);

    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 12, &prev) == 1);
    EXPECT(prev == destA);

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourAbsB), &patch, 12) == 1);

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x33333333);
    EXPECT(g_absCalls == 1);

    EXPECT(grml::jump::restorePatch(patch) == 1);
    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == 0x22222222);
    EXPECT(g_absCalls == 1);
}

// ── MinHook patchAbove layout: EB rel8 -> E9 rel32 five bytes earlier ────────
TEST(RetargetPatchAboveShortJump)
{
    auto* buf = grml::jump::allocNear(reinterpret_cast<void*>(&detourAbsA), 64);
    EXPECT(buf != nullptr);
    if (!buf) return;

    // [0]  E9 rel32 -> detourAbsA
    // [5]  EB F9    -> back to [0]   (MinHook's patchAbove entry)
    buf[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(
        reinterpret_cast<intptr_t>(&detourAbsA) - (reinterpret_cast<intptr_t>(buf) + 5));
    std::memcpy(buf + 1, &rel, sizeof rel);
    buf[5] = 0xEB;
    buf[6] = 0xF9;
    buf[16] = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), buf, 32);

    unsigned char* target = buf + 5;
    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(target, 16, &prev) == 1);
    EXPECT(prev == reinterpret_cast<void*>(&detourAbsA));   // followed through the EB

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(target)() == 0x22222222);
    EXPECT(g_absCalls == 1);

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(target, reinterpret_cast<void*>(&detourAbsB), &patch, 16) == 1);
    // The EB entry stays as it is; the E9 before it is what got retargeted.
    EXPECT(target[0] == 0xEB && target[1] == 0xF9);

    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(target)() == 0x33333333);
    EXPECT(g_absCalls == 1);

    EXPECT(grml::jump::restorePatch(patch) == 1);
    g_absCalls = 0;
    EXPECT(reinterpret_cast<Fn>(target)() == 0x22222222);
    EXPECT(g_absCalls == 1);
}

TEST(RetargetRefusesUnhookedFunction)
{
    auto* fn = makeTargetFunction();
    EXPECT(fn != nullptr);
    if (!fn) return;

    void* prev = nullptr;
    EXPECT(grml::jump::decodeHookJump(fn, 16, &prev) == 0);

    grml::jump::Patch patch;
    EXPECT(grml::jump::retargetHookJump(fn, reinterpret_cast<void*>(&detourA), &patch, 16) == 0);
    EXPECT(!patch.valid());

    // Still the untouched body.
    g_aCalls = 0;
    EXPECT(reinterpret_cast<Fn>(fn)() == kBodyValue);
    EXPECT(g_aCalls == 0);
}

int main()
{
    std::printf("grml_jump_tests\n");
    std::printf("  Passed: %d\n  Failed: %d\n", g_passed, g_failed);
    if (g_failed == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("TESTS FAILED\n");
    return 1;
}
