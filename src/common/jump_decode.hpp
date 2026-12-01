#pragma once
// ============================================================================
// jump_decode.hpp — Recognise an inline-hook entry jump left by a previous hook
// ============================================================================
// Shared by the Tesmio compat bridge (tesmio_bridge.cpp) and the GRML-native
// hook manager (hook_manager.cpp) so both chain onto an already-hooked target
// identically. Header-only: each translation unit gets its own inline copy, so
// there is no cross-DLL state and no ABI change.
//
// A "previous hook" at a function entry is an unconditional transfer to the
// previous detour. We only need to recognise the encoding and compute that
// destination; the chain trampoline we build is always a position-independent
// `FF 25 00000000 <prevDetour>`, so one decoder covers every form.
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

// Decodes a hook jump a previous inline hook left at the target entry. Returns 1
// and stores the previous detour in *prevDetour for every realistic x64 form:
//   E9 <rel32>                 5   jmp rel32                 (MinHook)
//   EB <rel8>                  2   jmp rel8                  (short / MinHook patchAbove)
//   FF 25 <disp32> <abs64>     6+  jmp qword ptr [rip+disp32] (disp 0 = Tesmio/manual)
//   48 B8 <imm64> FF E0        12  mov rax, imm64 ; jmp rax
//   49 BB <imm64> 41 FF E3     13  mov r11, imm64 ; jmp r11
//   68 <imm32> C3              6   push imm32 ; ret
//   48 B8 <imm64> 50 C3        13  mov rax, imm64 ; push rax ; ret
inline int decodeHookJump(const unsigned char* t, size_t available, void** prevDetour)
{
    if (!t || available < 5) return 0;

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
    // EB rel8 (short jump; also MinHook's patchAbove entry).
    if (t[0] == 0xEB) {
        const int8_t rel = static_cast<int8_t>(t[1]);
        *prevDetour = const_cast<unsigned char*>(t + 2 + rel);
        return *prevDetour != nullptr;
    }
    // 48 B8 <imm64> FF E0 : mov rax, imm64 ; jmp rax
    if (available >= 12 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0xFF && t[11] == 0xE0) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // 49 BB <imm64> 41 FF E3 : mov r11, imm64 ; jmp r11
    if (available >= 13 && t[0] == 0x49 && t[1] == 0xBB && t[10] == 0x41 && t[11] == 0xFF && t[12] == 0xE3) {
        std::memcpy(prevDetour, t + 3, sizeof(void*));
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
    if (available >= 13 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0x50 && t[11] == 0xC3) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    return 0;
}

// Builds a 14-byte absolute-jump trampoline (FF 25 00000000 <prevDetour>) that
// transfers control to the previous detour. The caller writes a matching jump at
// the target. Returns nullptr on allocation failure.
inline void* buildChainTrampoline(void* prevDetour)
{
    auto* mem = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!mem) return nullptr;
    mem[0] = 0xFF; mem[1] = 0x25;
    *reinterpret_cast<DWORD*>(mem + 2) = 0;
    *reinterpret_cast<void**>(mem + 6) = prevDetour;
    return mem;
}

// Writes a 14-byte absolute jump (FF 25 00000000 <detour>) over `target`.
// `bytes` is how many bytes to protect/restore (>= 14). Returns 1 on success.
inline int writeAbsJump(void* target, void* detour, size_t bytes)
{
    if (bytes < 14) return 0;
    DWORD prot = 0;
    if (!VirtualProtect(target, bytes, PAGE_EXECUTE_READWRITE, &prot)) return 0;
    auto* p = static_cast<unsigned char*>(target);
    p[0] = 0xFF; p[1] = 0x25;
    *reinterpret_cast<DWORD*>(p + 2) = 0;
    *reinterpret_cast<void**>(p + 6) = detour;
    VirtualProtect(target, bytes, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), target, bytes);
    return 1;
}

} // namespace grml::jump