#pragma once
// ============================================================================
// jump_decode.hpp — Chain onto an inline hook a previous plugin already installed
// ============================================================================
// Shared by the Tesmio compat bridge (tesmio_bridge.cpp) and the GRML-native
// hook manager (hook_manager.cpp) so both chain onto an already-hooked target
// identically. Header-only: each translation unit gets its own inline copy, so
// there is no cross-DLL state and no ABI change.
//
// A "previous hook" at a function entry is an unconditional transfer to the
// previous detour. MinHook writes `E9 rel32` and relocates the prologue bytes it
// replaced into its own trampoline, which ends with a jump back to
// `target + stolen`. Chaining therefore MUST NOT overwrite the target's prologue:
// writing a 14-byte absolute jump over `target` would clobber `target + stolen`
// whenever the previous hook stole fewer than 14 bytes, and the previous
// trampoline would resume execution in the middle of our jump (a crash).
//
// Instead we RETARGET the previous jump in place: only the value that selects the
// destination is rewritten (rel32, rip-relative slot, or imm64), never the
// instruction stream around it. The new plugin's "original" pointer becomes the
// previous detour, so calling it runs the previous plugin and then the real
// function. The patch we made is recorded so rollback can put the previous link
// back exactly as it was.
// ============================================================================
#include <windows.h>

#include <cstdint>
#include <cstring>

namespace grml::jump {

// True if p points at committed, non-guard memory (readable).
inline int readablePtr(const void* p, size_t n)
{
    if (!p) return 0;
    if (n == 0) return 1;
    const auto* cur = static_cast<const unsigned char*>(p);
    const auto* end = cur + n;
    if (end < cur) return 0;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(cur, &mbi, sizeof mbi)) return 0;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
        const auto* next = static_cast<const unsigned char*>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= cur) return 0;
        cur = next;
    }
    return 1;
}

// True if p points at committed executable memory (a valid detour destination).
inline int executablePtr(const void* p)
{
    if (!p) return 0;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                       PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & exec) != 0;
}

// One retarget patch: where we wrote, how many bytes, and what was there before.
// Restoring it puts the previous hook's link back untouched (and frees any
// relay/slot page allocated for the retarget).
struct Patch {
    unsigned char* at{nullptr};
    size_t         size{0};
    unsigned char  saved[8]{};
    void*          ownedAlloc{nullptr};

    bool valid() const { return at != nullptr && size != 0; }
};

// Decodes the hook jump a previous inline hook left at the target entry. Returns
// 1 and stores the previous detour in *prevDetour for every realistic x64 form:
//   E9 <rel32>                 5   jmp rel32                 (MinHook)
//   EB <rel8>                  2   jmp rel8                  (short / MinHook patchAbove)
//   FF 25 <disp32> <abs64>     6+  jmp qword ptr [rip+disp32]
//   48 B8 <imm64> FF E0        12  mov rax, imm64 ; jmp rax
//   49 BB <imm64> 41 FF E3     13  mov r11, imm64 ; jmp r11
//   68 <imm32> C3              6   push imm32 ; ret
//   48 B8 <imm64> 50 C3        13  mov rax, imm64 ; push rax ; ret
inline int decodeHookJump(const unsigned char* t, size_t available, void** prevDetour)
{
    if (!t || !prevDetour || available < 5) return 0;

    // FF 25: jmp qword ptr [rip+disp32]; the 8-byte target is at +6+disp32.
    if (t[0] == 0xFF && t[1] == 0x25 && available >= 6) {
        int32_t disp = 0;
        std::memcpy(&disp, t + 2, sizeof disp);
        const unsigned char* slot = t + 6 + disp;
        if (!readablePtr(slot, sizeof(void*))) return 0;
        std::memcpy(prevDetour, slot, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // E9 rel32.
    if (t[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, t + 1, sizeof rel);
        *prevDetour = const_cast<unsigned char*>(t + 5 + rel);
        return *prevDetour != nullptr;
    }
    // EB rel8 (short jump). MinHook's patchAbove writes `EB rel8` at the target
    // pointing back onto an `E9 rel32` placed 5 bytes earlier; follow it so the
    // reported detour is the real one, not the intermediate instruction.
    if (t[0] == 0xEB && available >= 2) {
        const int8_t rel = static_cast<int8_t>(t[1]);
        const unsigned char* dest = t + 2 + rel;
        if (readablePtr(dest, 5) && dest[0] == 0xE9) {
            int32_t rel32 = 0;
            std::memcpy(&rel32, dest + 1, sizeof rel32);
            *prevDetour = const_cast<unsigned char*>(dest + 5 + rel32);
        } else {
            *prevDetour = const_cast<unsigned char*>(dest);
        }
        return *prevDetour != nullptr;
    }
    // 48 B8 <imm64> FF E0 : mov rax, imm64 ; jmp rax
    if (available >= 12 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0xFF && t[11] == 0xE0) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // 49 BB <imm64> 41 FF E3 : mov r11, imm64 ; jmp r11
    if (available >= 13 && t[0] == 0x49 && t[1] == 0xBB && t[10] == 0x41 && t[11] == 0xFF && t[12] == 0xE3) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // 68 <imm32> C3 : push imm32 ; ret
    if (available >= 6 && t[0] == 0x68 && t[5] == 0xC3) {
        uint32_t addr = 0;
        std::memcpy(&addr, t + 1, sizeof addr);
        *prevDetour = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
        return *prevDetour != nullptr;
    }
    // 48 B8 <imm64> 50 C3 : mov rax, imm64 ; push rax ; ret
    if (available >= 12 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0x50 && t[11] == 0xC3) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    return 0;
}

// Writes n bytes at `at` (making it writable first) and records the previous
// contents in *patch so the write can be undone. Returns 1 on success.
inline int writePatch(unsigned char* at, const void* src, size_t n, Patch* patch)
{
    if (!at || !src || n == 0 || n > sizeof(Patch::saved)) return 0;
    if (!readablePtr(at, n)) return 0;
    DWORD prot = 0;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &prot)) return 0;
    if (patch) {
        patch->at   = at;
        patch->size = n;
        std::memcpy(patch->saved, at, n);
    }
    std::memcpy(at, src, n);
    VirtualProtect(at, n, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return 1;
}

// Undoes a retarget patch, putting the previous hook's link back and freeing
// any relay/slot allocation owned by this patch.
inline int restorePatch(Patch& patch)
{
    if (!patch.valid()) return 0;
    DWORD prot = 0;
    if (!VirtualProtect(patch.at, patch.size, PAGE_EXECUTE_READWRITE, &prot)) return 0;
    std::memcpy(patch.at, patch.saved, patch.size);
    VirtualProtect(patch.at, patch.size, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), patch.at, patch.size);
    if (patch.ownedAlloc) {
        VirtualFree(patch.ownedAlloc, 0, MEM_RELEASE);
        patch.ownedAlloc = nullptr;
    }
    patch.at   = nullptr;
    patch.size = 0;
    return 1;
}

// Allocates `size` bytes of executable memory within rel32 reach of `anchor`.
inline unsigned char* allocNear(void* anchor, size_t size)
{
    if (!anchor || !size) return nullptr;
    const uintptr_t a     = reinterpret_cast<uintptr_t>(anchor);
    const uintptr_t gran  = 0x10000ull;          // VirtualAlloc granularity
    const uintptr_t reach = 0x7FFF0000ull;       // inside rel32 range

    auto fits = [a](const void* p) {
        const int64_t d = static_cast<int64_t>(reinterpret_cast<uintptr_t>(p)) -
                          static_cast<int64_t>(a);
        return d >= INT32_MIN && d <= INT32_MAX;
    };

    // A plain allocation usually lands inside rel32 reach on x64; try it first.
    if (void* got = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
        if (fits(got)) return static_cast<unsigned char*>(got);
        VirtualFree(got, 0, MEM_RELEASE);
    }

    uintptr_t low  = (a > reach) ? (a - reach) : gran;
    uintptr_t high = (a + reach > a) ? (a + reach) : ~uintptr_t(0);
    low = (low + gran - 1) & ~(gran - 1);
    for (uintptr_t p = low; p < high;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof mbi)) break;
        const uintptr_t region = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next   = region + mbi.RegionSize;
        if (next <= p) break;
        if (mbi.State == MEM_FREE) {
            const uintptr_t cand = (p + gran - 1) & ~(gran - 1);
            if (cand >= low && cand + size > cand && cand + size <= next && cand + size <= high) {
                if (void* got = VirtualAlloc(reinterpret_cast<void*>(cand), size,
                                             MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                    return static_cast<unsigned char*>(got);
            }
        }
        const uintptr_t alignedNext = (next + gran - 1) & ~(gran - 1);
        if (alignedNext <= p) break;
        p = alignedNext;
    }
    return nullptr;
}

// Redirects the jump a previous hook installed at `target` so it reaches
// `newDetour` instead, WITHOUT touching the target's prologue (which the previous
// hook's trampoline still resumes into). Only the destination operand is
// rewritten. Records the change in *patch for restorePatch().
//
// Returns 1 on success, 0 if the entry is not a recognised/retargetable jump.
inline int retargetHookJump(void* target, void* newDetour, Patch* patch, size_t available = 16)
{
    if (!target || !newDetour || !patch) return 0;
    if (available < 6) available = 6;
    if (available > 16) available = 16;
    *patch = Patch{};

    auto* t = static_cast<unsigned char*>(target);
    if (!readablePtr(t, available)) return 0;

    // FF 25 <disp32> : jmp qword ptr [rip+disp32]
    if (t[0] == 0xFF && t[1] == 0x25) {
        int32_t disp = 0;
        std::memcpy(&disp, t + 2, sizeof disp);
        if (disp == 0) {
            // Self-contained absolute jump (e.g. a previous chain): the pointer
            // sits inside the patched function itself, safe to rewrite in place.
            unsigned char* slot = t + 6;
            if (!readablePtr(slot, sizeof(void*))) return 0;
            return writePatch(slot, &newDetour, sizeof(void*), patch);
        }
        // Import-style thunk: never touch the shared slot it points at (that is
        // typically an IAT entry). Point the displacement at a slot we own.
        unsigned char* slot = allocNear(t, sizeof(void*));
        if (!slot) return 0;
        std::memcpy(slot, &newDetour, sizeof(void*));
        const int64_t nd = static_cast<int64_t>(reinterpret_cast<uintptr_t>(slot)) -
                           static_cast<int64_t>(reinterpret_cast<uintptr_t>(t) + 6);
        if (nd < INT32_MIN || nd > INT32_MAX) {
            VirtualFree(slot, 0, MEM_RELEASE);
            return 0;
        }
        const int32_t nd32 = static_cast<int32_t>(nd);
        if (!writePatch(t + 2, &nd32, sizeof nd32, patch)) {
            VirtualFree(slot, 0, MEM_RELEASE);
            return 0;
        }
        patch->ownedAlloc = slot;
        return 1;
    }

    // E9 rel32 : jmp rel32 (MinHook's encoding)
    if (t[0] == 0xE9) {
        const int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(newDetour)) -
                            static_cast<int64_t>(reinterpret_cast<uintptr_t>(t) + 5);
        if (rel >= INT32_MIN && rel <= INT32_MAX) {
            const int32_t r32 = static_cast<int32_t>(rel);
            return writePatch(t + 1, &r32, sizeof r32, patch);
        }
        // Too far for rel32: bounce through a relay next to the target.
        unsigned char* relay = allocNear(t, 16);
        if (!relay) return 0;
        relay[0] = 0xFF; relay[1] = 0x25;
        *reinterpret_cast<DWORD*>(relay + 2) = 0;
        *reinterpret_cast<void**>(relay + 6) = newDetour;
        const int64_t r2 = static_cast<int64_t>(reinterpret_cast<uintptr_t>(relay)) -
                           static_cast<int64_t>(reinterpret_cast<uintptr_t>(t) + 5);
        if (r2 < INT32_MIN || r2 > INT32_MAX) {
            VirtualFree(relay, 0, MEM_RELEASE);
            return 0;
        }
        const int32_t r32 = static_cast<int32_t>(r2);
        if (!writePatch(t + 1, &r32, sizeof r32, patch)) {
            VirtualFree(relay, 0, MEM_RELEASE);
            return 0;
        }
        patch->ownedAlloc = relay;
        return 1;
    }

    // EB rel8 : MinHook's patchAbove puts `EB rel8` here pointing back at an
    // `E9 rel32` five bytes before the target; retarget that E9 instead.
    if (t[0] == 0xEB && available >= 2) {
        const int8_t rel = static_cast<int8_t>(t[1]);
        unsigned char* dest = t + 2 + rel;
        if (dest < t && readablePtr(dest, 5) && dest[0] == 0xE9)
            return retargetHookJump(dest, newDetour, patch, 5);
        return 0;
    }

    // 48 B8 <imm64> FF E0 : mov rax, imm64 ; jmp rax
    if (available >= 12 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0xFF && t[11] == 0xE0)
        return writePatch(t + 2, &newDetour, sizeof(void*), patch);

    // 49 BB <imm64> 41 FF E3 : mov r11, imm64 ; jmp r11
    if (available >= 13 && t[0] == 0x49 && t[1] == 0xBB && t[10] == 0x41 &&
        t[11] == 0xFF && t[12] == 0xE3)
        return writePatch(t + 2, &newDetour, sizeof(void*), patch);

    // 48 B8 <imm64> 50 C3 : mov rax, imm64 ; push rax ; ret
    if (available >= 12 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0x50 && t[11] == 0xC3)
        return writePatch(t + 2, &newDetour, sizeof(void*), patch);

    // `68 <imm32> C3` cannot carry a 64-bit address: not retargetable.
    return 0;
}

} // namespace grml::jump
