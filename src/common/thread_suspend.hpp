#pragma once
// ============================================================================
// thread_suspend.hpp — RAII freeze of all other in-process threads
// ============================================================================
// Code that patches live game memory (inline detours, disp32 repoints, IAT
// swaps) must not run while another thread can execute the bytes being
// written, or the CPU can fetch a torn instruction and fault (0xC0000005).
// This guard suspends every other thread in this process for the duration of a
// scope so a patch can be applied atomically.
//
// The suspended region MUST contain only VirtualProtect / memcpy /
// FlushInstructionCache-style work: no allocation, no LoadLibrary, no
// window/device creation, and no logging. Those can take the loader or heap
// lock held by a frozen thread and deadlock. Do all such work before or after
// the guard scope.
#include <windows.h>
#include <tlhelp32.h>

#include <vector>

namespace grml {

class SuspendOtherThreads {
public:
    explicit SuspendOtherThreads(DWORD pid = GetCurrentProcessId())
    {
        const DWORD self = GetCurrentThreadId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        try {
            m_handles.reserve(32);
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            if (Thread32First(snap, &te)) {
                do {
                    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
                    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
                    if (!h) continue;
                    if (SuspendThread(h) != (DWORD)-1) {
                        m_handles.push_back(h);
                    } else {
                        CloseHandle(h);
                    }
                } while (Thread32Next(snap, &te));
            }
        } catch (...) {
            // Never leave threads frozen if bookkeeping throws.
            for (HANDLE h : m_handles) {
                ResumeThread(h);
                CloseHandle(h);
            }
            m_handles.clear();
        }
        CloseHandle(snap);
    }

    ~SuspendOtherThreads()
    {
        for (HANDLE h : m_handles) {
            ResumeThread(h);
            CloseHandle(h);
        }
    }

    SuspendOtherThreads(const SuspendOtherThreads&) = delete;
    SuspendOtherThreads& operator=(const SuspendOtherThreads&) = delete;

private:
    std::vector<HANDLE> m_handles;
};

} // namespace grml