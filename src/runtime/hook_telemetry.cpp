#include "runtime/hook_telemetry.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace grml::telemetry {

namespace {

void copyBoundedString(char* dst, size_t cap, const char* src) noexcept
{
    if (!dst || cap == 0) return;
    const char* effective = (src && *src) ? src : "unknown";
    const size_t len = std::min(std::strlen(effective), cap - 1);
    std::memcpy(dst, effective, len);
    dst[len] = '\0';
}

bool detectInvariantTsc() noexcept
{
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    int cpuInfo[4]{};
    __cpuid(cpuInfo, static_cast<int>(0x80000000u));
    const unsigned int maxExtLeaf = static_cast<unsigned int>(cpuInfo[0]);
    if (maxExtLeaf >= 0x80000007u) {
        __cpuid(cpuInfo, static_cast<int>(0x80000007u));
        return (static_cast<unsigned int>(cpuInfo[3]) & (1u << 8)) != 0u;
    }
#endif
    return false;
}

template <typename State>
void updateStatsFromFrame(State& state, uint64_t calls, double frame_ms, double max_call_ms, double ema_alpha) noexcept
{
    state.last_calls         = calls;
    state.total_calls       += calls;
    state.last_frame_ms      = frame_ms;
    state.max_single_call_ms = max_call_ms;
    if (calls > 0) {
        state.last_active_calls = calls;
        state.last_active_ms    = frame_ms;
    }
    if (max_call_ms > state.all_time_max_call_ms) {
        state.all_time_max_call_ms = max_call_ms;
    }

    if (!state.has_ema) {
        state.ema_ms  = frame_ms;
        state.has_ema = true;
    } else {
        state.ema_ms = ema_alpha * frame_ms + (1.0 - ema_alpha) * state.ema_ms;
    }

    state.history_ms[state.history_head] = frame_ms;
    state.history_head = (state.history_head + 1u) % kTelemetryHistoryLen;
    if (state.history_count < kTelemetryHistoryLen) {
        ++state.history_count;
    }

    const uint32_t n = state.history_count;
    if (n == 0) {
        state.peak_ms = 0.0;
        state.p99_ms  = 0.0;
        return;
    }

    double sorted[kTelemetryHistoryLen]{};
    for (uint32_t i = 0; i < n; ++i) {
        sorted[i] = state.history_ms[i];
    }
    std::sort(sorted, sorted + n);

    state.peak_ms = sorted[n - 1];
    const size_t p99_rank = static_cast<size_t>(std::ceil(0.99 * static_cast<double>(n)));
    const size_t p99_idx  = (p99_rank > 0 && p99_rank <= n) ? (p99_rank - 1) : (n - 1);
    state.p99_ms          = sorted[p99_idx];
}

} // namespace

// ============================================================================
// TelemetryClock
// ============================================================================
bool TelemetryClock::Calibrate(uint32_t window_ms) noexcept
{
    s_hasInvariantTsc.store(detectInvariantTsc(), std::memory_order_relaxed);

    LARGE_INTEGER qpcFreq{};
    if (!QueryPerformanceFrequency(&qpcFreq) || qpcFreq.QuadPart <= 0) {
        return false;
    }

    const uint32_t clampedMs = std::clamp(window_ms, 5u, 1000u);

    LARGE_INTEGER qpcStart{};
    LARGE_INTEGER qpcEnd{};

    QueryPerformanceCounter(&qpcStart);
    const uint64_t tscStart = ReadTsc();

    Sleep(clampedMs);

    const uint64_t tscEnd = ReadTsc();
    QueryPerformanceCounter(&qpcEnd);

    const int64_t qpcDelta = qpcEnd.QuadPart - qpcStart.QuadPart;
    if (qpcDelta <= 0 || tscEnd <= tscStart) {
        return false;
    }

    const double elapsedSec = static_cast<double>(qpcDelta) / static_cast<double>(qpcFreq.QuadPart);
    const double freqHz     = static_cast<double>(tscEnd - tscStart) / elapsedSec;
    if (freqHz <= 0.0) {
        return false;
    }

    s_tscFreqHz.store(freqHz, std::memory_order_relaxed);
    s_cyclesToMs.store(1000.0 / freqHz, std::memory_order_relaxed);
    s_cyclesToUs.store(1'000'000.0 / freqHz, std::memory_order_relaxed);
    s_calibrated.store(true, std::memory_order_release);
    return true;
}

// ============================================================================
// HookTelemetryRegistry
// ============================================================================
HookTelemetryRegistry& HookTelemetryRegistry::Get() noexcept
{
    static HookTelemetryRegistry instance;
    return instance;
}

uint32_t HookTelemetryRegistry::RegisterSlot(const char* mod_name, const char* hook_name) noexcept
{
    char normMod[64]{};
    char normHook[64]{};
    copyBoundedString(normMod, sizeof(normMod), mod_name);
    copyBoundedString(normHook, sizeof(normHook), hook_name);

    std::lock_guard lock(reg_mutex_);

    for (uint32_t i = 0; i < slot_count_; ++i) {
        if (std::strcmp(cold_hooks_[i].mod_name, normMod) == 0 &&
            std::strcmp(cold_hooks_[i].hook_name, normHook) == 0) {
            return i;
        }
    }

    if (slot_count_ >= kMaxTelemetryHooks) {
        return kInvalidTelemetrySlot;
    }

    uint32_t mod_idx = kMaxTelemetryMods;
    for (uint32_t m = 0; m < mod_count_; ++m) {
        if (std::strcmp(cold_mods_[m].mod_name, normMod) == 0) {
            mod_idx = m;
            break;
        }
    }
    if (mod_idx == kMaxTelemetryMods) {
        if (mod_count_ >= kMaxTelemetryMods) {
            return kInvalidTelemetrySlot;
        }
        mod_idx = mod_count_++;
        ColdModState& ms = cold_mods_[mod_idx];
        ms = ColdModState{};
        std::memcpy(ms.mod_name, normMod, sizeof(ms.mod_name));
        ms.active = true;
    }

    const uint32_t slot_id = slot_count_++;
    ColdHookState& hs      = cold_hooks_[slot_id];
    hs                     = ColdHookState{};
    std::memcpy(hs.mod_name, normMod, sizeof(hs.mod_name));
    std::memcpy(hs.hook_name, normHook, sizeof(hs.hook_name));
    hs.mod_index = mod_idx;
    hs.active    = true;

    ++cold_mods_[mod_idx].hook_count;

    hot_slots_[slot_id].call_count.store(0, std::memory_order_relaxed);
    hot_slots_[slot_id].total_cycles.store(0, std::memory_order_relaxed);
    hot_slots_[slot_id].max_single_call_cycles.store(0, std::memory_order_relaxed);

    return slot_id;
}

void HookTelemetryRegistry::RecordExternalMs(const char* mod_name,
                                             const char* hook_name,
                                             uint64_t    calls_delta,
                                             double      elapsed_ms) noexcept
{
    const uint32_t slot_id = RegisterSlot(mod_name, hook_name);
    if (slot_id == kInvalidTelemetrySlot) return;

    const double factor = TelemetryClock::GetCyclesToMsFactor();
    const uint64_t total_cycles = (factor > 0.0 && elapsed_ms > 0.0)
        ? static_cast<uint64_t>(elapsed_ms / factor)
        : 0ull;
    const uint64_t per_call_cycles = (calls_delta > 0) ? (total_cycles / calls_delta) : total_cycles;

    RecordSampleBatch(slot_id, calls_delta, total_cycles, per_call_cycles);
    has_external_samples_.store(true, std::memory_order_relaxed);
}

namespace {

struct TelemetryCallFrame {
    uint64_t orig_ret{0};
    uint64_t start_tsc{0};
    uint32_t slot_id{kInvalidTelemetrySlot};
};

constexpr size_t kMaxTelemetryCallDepth = 64;

struct ThreadTelemetryStack {
    size_t             depth{0};
    TelemetryCallFrame frames[kMaxTelemetryCallDepth]{};
};

DWORD g_telemetryTlsIndex = TLS_OUT_OF_INDEXES;

DWORD getOrAllocTlsIndex() noexcept
{
    DWORD idx = g_telemetryTlsIndex;
    if (idx == TLS_OUT_OF_INDEXES) {
        idx = TlsAlloc();
        g_telemetryTlsIndex = idx;
    }
    return idx;
}

ThreadTelemetryStack* getThreadStack(bool createIfMissing) noexcept
{
    const DWORD idx = g_telemetryTlsIndex;
    if (idx == TLS_OUT_OF_INDEXES) return nullptr;
    auto* stack = static_cast<ThreadTelemetryStack*>(TlsGetValue(idx));
    if (!stack && createIfMissing) {
        stack = static_cast<ThreadTelemetryStack*>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ThreadTelemetryStack)));
        if (stack) {
            TlsSetValue(idx, stack);
        }
    }
    return stack;
}

uint8_t __cdecl grmlTelemetryEnter(uint32_t slot_id, uint64_t orig_ret) noexcept
{
    ThreadTelemetryStack* stack = getThreadStack(true);
    if (!stack || stack->depth >= kMaxTelemetryCallDepth) {
        return 0;
    }
    auto& f     = stack->frames[stack->depth++];
    f.orig_ret  = orig_ret;
    f.slot_id   = slot_id;
    f.start_tsc = TelemetryClock::ReadTsc();
    return 1;
}

uint64_t __cdecl grmlTelemetryExit() noexcept
{
    const uint64_t end_tsc = TelemetryClock::ReadTsc();
    ThreadTelemetryStack* stack = getThreadStack(false);
    if (!stack || stack->depth == 0) {
        return 0;
    }
    const auto& f = stack->frames[--stack->depth];
    const uint64_t delta = (end_tsc >= f.start_tsc) ? (end_tsc - f.start_tsc) : 0ull;
    HookTelemetryRegistry::Get().RecordSample(f.slot_id, delta);
    return f.orig_ret;
}

class ThunkAllocator {
public:
    static ThunkAllocator& Get() noexcept
    {
        static ThunkAllocator instance;
        return instance;
    }

    void* getExitStub() noexcept
    {
        std::lock_guard lock(mutex_);
        if (!exit_stub_) {
            exit_stub_ = emitExitStubLocked();
        }
        return exit_stub_;
    }

    void* allocEntryThunk(uint32_t slot_id, void* real_detour, const std::atomic<bool>* enabled_ptr) noexcept
    {
        std::lock_guard lock(mutex_);
        if (!exit_stub_) {
            exit_stub_ = emitExitStubLocked();
            if (!exit_stub_) return nullptr;
        }
        return emitEntryThunkLocked(slot_id, real_detour, enabled_ptr, exit_stub_);
    }

    void* allocCallCountThunk(void*                    real_detour,
                              const std::atomic<bool>* enabled_ptr,
                              std::atomic<uint64_t>*   call_count_ptr) noexcept
    {
        std::lock_guard lock(mutex_);
        uint8_t* base = allocBytesLocked(64);
        if (!base) return nullptr;
        uint8_t* p = base;

        // mov rax, enabled_ptr
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(enabled_ptr));
        // cmp byte ptr [rax], 0
        emitU8(p, 0x80); emitU8(p, 0x38); emitU8(p, 0x00);
        // je +14 (skip mov rax + lock inc)
        emitU8(p, 0x74); emitU8(p, 0x0E);
        // mov rax, call_count_ptr (10 bytes)
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(call_count_ptr));
        // lock inc qword ptr [rax] (4 bytes)
        emitU8(p, 0xF0); emitU8(p, 0x48); emitU8(p, 0xFF); emitU8(p, 0x00);
        // mov rax, real_detour
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(real_detour));
        // jmp rax
        emitU8(p, 0xFF); emitU8(p, 0xE0);

        FlushInstructionCache(GetCurrentProcess(), base, static_cast<SIZE_T>(p - base));
        return base;
    }

private:
    static constexpr size_t kPageSize = 64 * 1024;
    std::mutex mutex_;
    uint8_t*   page_{nullptr};
    size_t     offset_{0};
    void*      exit_stub_{nullptr};

    uint8_t* allocBytesLocked(size_t bytes) noexcept
    {
        const size_t aligned = (bytes + 15u) & ~size_t(15u);
        if (!page_ || offset_ + aligned > kPageSize) {
            auto* mem = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, kPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!mem) return nullptr;
            page_   = mem;
            offset_ = 0;
        }
        uint8_t* ptr = page_ + offset_;
        offset_ += aligned;
        return ptr;
    }

    static void emitU8(uint8_t*& p, uint8_t v) noexcept { *p++ = v; }
    static void emitU32(uint8_t*& p, uint32_t v) noexcept
    {
        std::memcpy(p, &v, sizeof(v));
        p += sizeof(v);
    }
    static void emitU64(uint8_t*& p, uint64_t v) noexcept
    {
        std::memcpy(p, &v, sizeof(v));
        p += sizeof(v);
    }

    void* emitExitStubLocked() noexcept
    {
        uint8_t* base = allocBytesLocked(64);
        if (!base) return nullptr;
        uint8_t* p = base;

        // sub rsp, 0x40 (rsp % 16 == 0)
        emitU8(p, 0x48); emitU8(p, 0x83); emitU8(p, 0xEC); emitU8(p, 0x40);
        // movups [rsp+0x20], xmm0
        emitU8(p, 0x0F); emitU8(p, 0x11); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x20);
        // mov [rsp+0x30], rax
        emitU8(p, 0x48); emitU8(p, 0x89); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x30);
        // mov rax, &grmlTelemetryExit
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(&grmlTelemetryExit));
        // call rax
        emitU8(p, 0xFF); emitU8(p, 0xD0);
        // mov r11, rax (orig_ret)
        emitU8(p, 0x49); emitU8(p, 0x89); emitU8(p, 0xC3);
        // movups xmm0, [rsp+0x20]
        emitU8(p, 0x0F); emitU8(p, 0x10); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x20);
        // mov rax, [rsp+0x30]
        emitU8(p, 0x48); emitU8(p, 0x8B); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x30);
        // add rsp, 0x40
        emitU8(p, 0x48); emitU8(p, 0x83); emitU8(p, 0xC4); emitU8(p, 0x40);
        // jmp r11
        emitU8(p, 0x41); emitU8(p, 0xFF); emitU8(p, 0xE3);

        FlushInstructionCache(GetCurrentProcess(), base, static_cast<SIZE_T>(p - base));

        // Register x64 unwind metadata so SEH / C++ exceptions unwinding through
        // exit_stub know about the `sub rsp, 0x40` stack allocation.
        struct UnwindInfoAlloc64 {
            uint8_t version_flags;
            uint8_t size_of_prolog;
            uint8_t count_of_codes;
            uint8_t frame_reg_offset;
            uint8_t code_offset;
            uint8_t unwind_op_info;
            uint16_t padding;
        };
        auto* uw = reinterpret_cast<UnwindInfoAlloc64*>(allocBytesLocked(sizeof(UnwindInfoAlloc64)));
        auto* rf = reinterpret_cast<RUNTIME_FUNCTION*>(allocBytesLocked(sizeof(RUNTIME_FUNCTION)));
        if (uw && rf) {
            uw->version_flags    = 1;       // Version 1, no flags
            uw->size_of_prolog   = 4;       // sub rsp, 0x40 is 4 bytes
            uw->count_of_codes   = 1;
            uw->frame_reg_offset = 0;
            uw->code_offset      = 4;
            uw->unwind_op_info   = (7u << 4) | 2u; // UWOP_ALLOC_SMALL (2), (7+1)*8 = 64 bytes
            uw->padding          = 0;

            rf->BeginAddress = 0;
            rf->EndAddress   = static_cast<DWORD>(p - base);
            rf->UnwindData   = static_cast<DWORD>(reinterpret_cast<uint8_t*>(uw) - base);
            RtlAddFunctionTable(rf, 1, reinterpret_cast<DWORD64>(base));
        }

        return base;
    }

    void* emitEntryThunkLocked(uint32_t                 slot_id,
                               void*                    real_detour,
                               const std::atomic<bool>* enabled_ptr,
                               void*                    exit_stub) noexcept
    {
        uint8_t* base = allocBytesLocked(192);
        if (!base) return nullptr;
        uint8_t* p = base;

        // mov rax, enabled_ptr
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(enabled_ptr));
        // mov al, byte ptr [rax]
        emitU8(p, 0x8A); emitU8(p, 0x00);
        // test al, al
        emitU8(p, 0x84); emitU8(p, 0xC0);
        // jz fast_skip (rel32)
        emitU8(p, 0x0F); emitU8(p, 0x84);
        uint8_t* jz1Patch = p;
        p += 4;

        // Save rcx, rdx, r8, r9 in caller's home space
        emitU8(p, 0x48); emitU8(p, 0x89); emitU8(p, 0x4C); emitU8(p, 0x24); emitU8(p, 0x08);
        emitU8(p, 0x48); emitU8(p, 0x89); emitU8(p, 0x54); emitU8(p, 0x24); emitU8(p, 0x10);
        emitU8(p, 0x4C); emitU8(p, 0x89); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x18);
        emitU8(p, 0x4C); emitU8(p, 0x89); emitU8(p, 0x4C); emitU8(p, 0x24); emitU8(p, 0x20);

        // sub rsp, 0x68
        emitU8(p, 0x48); emitU8(p, 0x83); emitU8(p, 0xEC); emitU8(p, 0x68);
        // Save xmm0..xmm3
        emitU8(p, 0x0F); emitU8(p, 0x11); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x20);
        emitU8(p, 0x0F); emitU8(p, 0x11); emitU8(p, 0x4C); emitU8(p, 0x24); emitU8(p, 0x30);
        emitU8(p, 0x0F); emitU8(p, 0x11); emitU8(p, 0x54); emitU8(p, 0x24); emitU8(p, 0x40);
        emitU8(p, 0x0F); emitU8(p, 0x11); emitU8(p, 0x5C); emitU8(p, 0x24); emitU8(p, 0x50);

        // mov ecx, slot_id
        emitU8(p, 0xB9); emitU32(p, slot_id);
        // mov rdx, [rsp+0x68] (orig_ret)
        emitU8(p, 0x48); emitU8(p, 0x8B); emitU8(p, 0x54); emitU8(p, 0x24); emitU8(p, 0x68);
        // mov rax, &grmlTelemetryEnter
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(&grmlTelemetryEnter));
        // call rax
        emitU8(p, 0xFF); emitU8(p, 0xD0);

        // Restore xmm0..xmm3
        emitU8(p, 0x0F); emitU8(p, 0x10); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x20);
        emitU8(p, 0x0F); emitU8(p, 0x10); emitU8(p, 0x4C); emitU8(p, 0x24); emitU8(p, 0x30);
        emitU8(p, 0x0F); emitU8(p, 0x10); emitU8(p, 0x54); emitU8(p, 0x24); emitU8(p, 0x40);
        emitU8(p, 0x0F); emitU8(p, 0x10); emitU8(p, 0x5C); emitU8(p, 0x24); emitU8(p, 0x50);
        // add rsp, 0x68
        emitU8(p, 0x48); emitU8(p, 0x83); emitU8(p, 0xC4); emitU8(p, 0x68);

        // Restore rcx, rdx, r8, r9
        emitU8(p, 0x48); emitU8(p, 0x8B); emitU8(p, 0x4C); emitU8(p, 0x24); emitU8(p, 0x08);
        emitU8(p, 0x48); emitU8(p, 0x8B); emitU8(p, 0x54); emitU8(p, 0x24); emitU8(p, 0x10);
        emitU8(p, 0x4C); emitU8(p, 0x8B); emitU8(p, 0x44); emitU8(p, 0x24); emitU8(p, 0x18);
        emitU8(p, 0x4C); emitU8(p, 0x8B); emitU8(p, 0x4C); emitU8(p, 0x24); emitU8(p, 0x20);

        // test al, al
        emitU8(p, 0x84); emitU8(p, 0xC0);
        // jz fast_skip (rel32)
        emitU8(p, 0x0F); emitU8(p, 0x84);
        uint8_t* jz2Patch = p;
        p += 4;

        // mov rax, exit_stub
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(exit_stub));
        // mov [rsp], rax
        emitU8(p, 0x48); emitU8(p, 0x89); emitU8(p, 0x04); emitU8(p, 0x24);

        uint8_t* fastSkip = p;
        const int32_t rel1 = static_cast<int32_t>(fastSkip - (jz1Patch + 4));
        const int32_t rel2 = static_cast<int32_t>(fastSkip - (jz2Patch + 4));
        std::memcpy(jz1Patch, &rel1, sizeof(rel1));
        std::memcpy(jz2Patch, &rel2, sizeof(rel2));

        // mov rax, real_detour
        emitU8(p, 0x48); emitU8(p, 0xB8);
        emitU64(p, reinterpret_cast<uint64_t>(real_detour));
        // jmp rax
        emitU8(p, 0xFF); emitU8(p, 0xE0);

        FlushInstructionCache(GetCurrentProcess(), base, static_cast<SIZE_T>(p - base));

        // Register x64 unwind metadata so SEH / C++ exceptions unwinding through
        // exit_stub know about the `sub rsp, 0x40` stack allocation.
        struct UnwindInfoAlloc64 {
            uint8_t version_flags;
            uint8_t size_of_prolog;
            uint8_t count_of_codes;
            uint8_t frame_reg_offset;
            uint8_t code_offset;
            uint8_t unwind_op_info;
            uint16_t padding;
        };
        auto* uw = reinterpret_cast<UnwindInfoAlloc64*>(allocBytesLocked(sizeof(UnwindInfoAlloc64)));
        auto* rf = reinterpret_cast<RUNTIME_FUNCTION*>(allocBytesLocked(sizeof(RUNTIME_FUNCTION)));
        if (uw && rf) {
            uw->version_flags    = 1;       // Version 1, no flags
            uw->size_of_prolog   = 4;       // sub rsp, 0x40 is 4 bytes
            uw->count_of_codes   = 1;
            uw->frame_reg_offset = 0;
            uw->code_offset      = 4;
            uw->unwind_op_info   = (7u << 4) | 2u; // UWOP_ALLOC_SMALL (2), (7+1)*8 = 64 bytes
            uw->padding          = 0;

            rf->BeginAddress = 0;
            rf->EndAddress   = static_cast<DWORD>(p - base);
            rf->UnwindData   = static_cast<DWORD>(reinterpret_cast<uint8_t*>(uw) - base);
            RtlAddFunctionTable(rf, 1, reinterpret_cast<DWORD64>(base));
        }

        return base;
    }
};

} // namespace

void* HookTelemetryRegistry::WrapDetour(const char* mod_name, const char* hook_name, void* detour) noexcept
{
    if (!detour) return nullptr;
    if (getOrAllocTlsIndex() == TLS_OUT_OF_INDEXES) return detour;
    const uint32_t slot_id = RegisterSlot(mod_name, hook_name);
    if (slot_id == kInvalidTelemetrySlot) return detour;

    void* thunk = ThunkAllocator::Get().allocEntryThunk(slot_id, detour, &s_enabled);
    return thunk ? thunk : detour;
}

void* HookTelemetryRegistry::WrapDetourCallCount(const char* mod_name, const char* hook_name, void* detour) noexcept
{
    if (!detour) return nullptr;
    const uint32_t slot_id = RegisterSlot(mod_name, hook_name);
    if (slot_id == kInvalidTelemetrySlot) return detour;

    void* thunk = ThunkAllocator::Get().allocCallCountThunk(
        detour, &s_enabled, &hot_slots_[slot_id].call_count);
    return thunk ? thunk : detour;
}

void HookTelemetryRegistry::OnFrameEnd(double ema_alpha) noexcept
{
    uint32_t activeSlots = 0;
    uint32_t activeMods  = 0;
    {
        std::lock_guard lock(reg_mutex_);
        activeSlots = slot_count_;
        activeMods  = mod_count_;
    }

    const double cyclesToMs = TelemetryClock::GetCyclesToMsFactor();
    const double alpha      = std::clamp(ema_alpha, 0.001, 1.0);

    std::array<uint64_t, kMaxTelemetryMods> modCalls{};
    std::array<double, kMaxTelemetryMods>   modFrameMs{};
    std::array<double, kMaxTelemetryMods>   modMaxCallMs{};

    const uint32_t writeIdx = 1u - published_index_.load(std::memory_order_relaxed);
    SnapshotBuffer& out     = snapshot_buffers_[writeIdx];
    out.hook_count          = activeSlots;
    out.mod_count           = activeMods;

    for (uint32_t i = 0; i < activeSlots; ++i) {
        HotSlotCounters& hot  = hot_slots_[i];
        ColdHookState&   cold = cold_hooks_[i];

        const uint64_t calls    = hot.call_count.exchange(0, std::memory_order_relaxed);
        const uint64_t cycles   = hot.total_cycles.exchange(0, std::memory_order_relaxed);
        const uint64_t maxCycle = hot.max_single_call_cycles.exchange(0, std::memory_order_relaxed);

        const double frameMs   = static_cast<double>(cycles) * cyclesToMs;
        const double maxCallMs = static_cast<double>(maxCycle) * cyclesToMs;

        updateStatsFromFrame(cold, calls, frameMs, maxCallMs, alpha);

        const uint32_t m = cold.mod_index;
        if (m < activeMods) {
            modCalls[m] += calls;
            modFrameMs[m] += frameMs;
            if (maxCallMs > modMaxCallMs[m]) {
                modMaxCallMs[m] = maxCallMs;
            }
        }

        out.hooks[i] = HookTelemetrySnapshot{
            std::string_view(cold.mod_name),
            std::string_view(cold.hook_name),
            i,
            cold.last_calls,
            cold.last_active_calls,
            cold.total_calls,
            cold.last_frame_ms,
            cold.last_frame_ms * 1000.0,
            cold.last_active_ms,
            cold.ema_ms,
            cold.peak_ms,
            cold.p99_ms,
            cold.max_single_call_ms,
            cold.all_time_max_call_ms,
        };
    }

    for (uint32_t m = 0; m < activeMods; ++m) {
        ColdModState& ms = cold_mods_[m];
        updateStatsFromFrame(ms, modCalls[m], modFrameMs[m], modMaxCallMs[m], alpha);

        out.mods[m] = ModTelemetrySnapshot{
            std::string_view(ms.mod_name),
            ms.hook_count,
            ms.last_calls,
            ms.last_active_calls,
            ms.total_calls,
            ms.last_frame_ms,
            ms.last_frame_ms * 1000.0,
            ms.last_active_ms,
            ms.ema_ms,
            ms.peak_ms,
            ms.p99_ms,
            ms.max_single_call_ms,
            ms.all_time_max_call_ms,
        };
    }

    std::sort(out.hooks.begin(), out.hooks.begin() + out.hook_count,
              [](const HookTelemetrySnapshot& a, const HookTelemetrySnapshot& b) {
                  if (a.frame_ms != b.frame_ms) return a.frame_ms > b.frame_ms;
                  if (a.ema_ms != b.ema_ms) return a.ema_ms > b.ema_ms;
                  if (a.peak_ms != b.peak_ms) return a.peak_ms > b.peak_ms;
                  if (a.all_time_max_call_ms != b.all_time_max_call_ms) {
                      return a.all_time_max_call_ms > b.all_time_max_call_ms;
                  }
                  return a.total_calls > b.total_calls;
              });

    std::sort(out.mods.begin(), out.mods.begin() + out.mod_count,
              [](const ModTelemetrySnapshot& a, const ModTelemetrySnapshot& b) {
                  if (a.frame_ms != b.frame_ms) return a.frame_ms > b.frame_ms;
                  if (a.ema_ms != b.ema_ms) return a.ema_ms > b.ema_ms;
                  if (a.peak_ms != b.peak_ms) return a.peak_ms > b.peak_ms;
                  if (a.all_time_max_call_ms != b.all_time_max_call_ms) {
                      return a.all_time_max_call_ms > b.all_time_max_call_ms;
                  }
                  return a.total_calls > b.total_calls;
              });

    published_index_.store(writeIdx, std::memory_order_release);
}

void HookTelemetryRegistry::ConfigureAutoCapture(double   spike_threshold_ms,
                                                 uint32_t trigger_frames,
                                                 double   capture_duration_ms) noexcept
{
    spike_threshold_ms_       = std::max(1.0, spike_threshold_ms);
    spike_trigger_frames_     = std::max(1u, trigger_frames);
    auto_capture_duration_ms_ = std::max(100.0, capture_duration_ms);
}

void HookTelemetryRegistry::OnPresentFrame(bool overlay_open, double ema_alpha) noexcept
{
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);

    if (qpc_freq_ == 0) {
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            qpc_freq_ = freq.QuadPart;
        }
    }

    double frame_ms = 0.0;
    if (last_present_qpc_ != 0 && qpc_freq_ > 0 && now.QuadPart > last_present_qpc_) {
        frame_ms = static_cast<double>(now.QuadPart - last_present_qpc_) * 1000.0 /
                   static_cast<double>(qpc_freq_);
    }
    last_present_qpc_ = now.QuadPart;

    StepFrameWithMs(frame_ms, overlay_open, ema_alpha);
}

void HookTelemetryRegistry::StepFrameWithMs(double frame_ms, bool overlay_open, double ema_alpha) noexcept
{
    const double alpha = std::clamp(ema_alpha, 0.001, 1.0);
    last_frame_ms_     = frame_ms;

    if (frame_ms > 0.0) {
        if (!frame_has_ema_) {
            frame_ema_ms_  = frame_ms;
            frame_has_ema_ = true;
        } else {
            frame_ema_ms_ = alpha * frame_ms + (1.0 - alpha) * frame_ema_ms_;
        }

        frame_history_ms_[frame_history_head_] = frame_ms;
        frame_history_head_ = (frame_history_head_ + 1u) % kTelemetryHistoryLen;
        if (frame_history_count_ < kTelemetryHistoryLen) {
            ++frame_history_count_;
        }

        double sorted[kTelemetryHistoryLen]{};
        for (uint32_t i = 0; i < frame_history_count_; ++i) {
            sorted[i] = frame_history_ms_[i];
        }
        std::sort(sorted, sorted + frame_history_count_);
        frame_peak_ms_ = sorted[frame_history_count_ - 1];
        const size_t p99_rank = static_cast<size_t>(std::ceil(0.99 * static_cast<double>(frame_history_count_)));
        const size_t p99_idx  = (p99_rank > 0 && p99_rank <= frame_history_count_)
                                    ? (p99_rank - 1)
                                    : (frame_history_count_ - 1);
        frame_p99_ms_ = sorted[p99_idx];
    }

    // If hook profiling was active during the frame that just finished (or a
    // compat mod pushed via ReportHookTiming), drain & aggregate the counters.
    const bool was_enabled  = s_enabled.load(std::memory_order_relaxed);
    const bool had_external = has_external_samples_.exchange(false, std::memory_order_relaxed);
    if (was_enabled || had_external) {
        OnFrameEnd(alpha);
    }

    // Auto-capture state machine on frame spikes
    if (auto_capture_active_) {
        if (frame_ms > current_capture_peak_ms_) {
            current_capture_peak_ms_ = frame_ms;
        }
        auto_capture_remaining_ms_ -= std::max(0.0, frame_ms);
        if (auto_capture_remaining_ms_ <= 0.0) {
            auto_capture_active_       = false;
            auto_capture_remaining_ms_ = 0.0;
            has_auto_capture_          = true;
            last_capture_peak_ms_      = current_capture_peak_ms_;
            consecutive_spikes_        = 0;
        }
    } else if (frame_ms > spike_threshold_ms_) {
        ++consecutive_spikes_;
        if (consecutive_spikes_ >= spike_trigger_frames_) {
            auto_capture_active_       = true;
            auto_capture_remaining_ms_ = auto_capture_duration_ms_;
            current_capture_peak_ms_   = frame_ms;
            consecutive_spikes_        = 0;
        }
    } else {
        consecutive_spikes_ = 0;
    }

    const bool forced       = s_forceEnabled.load(std::memory_order_relaxed);
    const bool next_enabled = forced || overlay_open || auto_capture_active_;
    s_enabled.store(next_enabled, std::memory_order_relaxed);

    const uint32_t fWriteIdx = 1u - published_frame_index_.load(std::memory_order_relaxed);
    frame_snapshots_[fWriteIdx] = FrameTelemetrySnapshot{
        last_frame_ms_,
        (last_frame_ms_ > 0.001) ? (1000.0 / last_frame_ms_) : 0.0,
        frame_ema_ms_,
        frame_peak_ms_,
        frame_p99_ms_,
        next_enabled,
        forced,
        auto_capture_active_,
        has_auto_capture_,
        last_capture_peak_ms_,
    };
    published_frame_index_.store(fWriteIdx, std::memory_order_release);
}

FrameTelemetrySnapshot HookTelemetryRegistry::GetFrameSnapshot() const noexcept
{
    const uint32_t idx = published_frame_index_.load(std::memory_order_acquire);
    return frame_snapshots_[idx];
}

std::span<const HookTelemetrySnapshot> HookTelemetryRegistry::GetHookSnapshots() const noexcept
{
    const uint32_t idx = published_index_.load(std::memory_order_acquire);
    const auto& buf    = snapshot_buffers_[idx];
    return std::span<const HookTelemetrySnapshot>(buf.hooks.data(), buf.hook_count);
}

std::span<const ModTelemetrySnapshot> HookTelemetryRegistry::GetModSnapshots() const noexcept
{
    const uint32_t idx = published_index_.load(std::memory_order_acquire);
    const auto& buf    = snapshot_buffers_[idx];
    return std::span<const ModTelemetrySnapshot>(buf.mods.data(), buf.mod_count);
}

void HookTelemetryRegistry::Reset() noexcept
{
    std::lock_guard lock(reg_mutex_);
    for (uint32_t i = 0; i < slot_count_; ++i) {
        hot_slots_[i].call_count.store(0, std::memory_order_relaxed);
        hot_slots_[i].total_cycles.store(0, std::memory_order_relaxed);
        hot_slots_[i].max_single_call_cycles.store(0, std::memory_order_relaxed);
        cold_hooks_[i] = ColdHookState{};
    }
    for (uint32_t m = 0; m < mod_count_; ++m) {
        cold_mods_[m] = ColdModState{};
    }
    slot_count_ = 0;
    mod_count_  = 0;
    snapshot_buffers_[0].hook_count = 0;
    snapshot_buffers_[0].mod_count  = 0;
    snapshot_buffers_[1].hook_count = 0;
    snapshot_buffers_[1].mod_count  = 0;
    published_index_.store(0, std::memory_order_release);

    qpc_freq_                  = 0;
    last_present_qpc_          = 0;
    frame_ema_ms_              = 0.0;
    frame_peak_ms_             = 0.0;
    frame_p99_ms_              = 0.0;
    frame_has_ema_             = false;
    frame_history_count_       = 0;
    frame_history_head_        = 0;
    last_frame_ms_             = 0.0;
    consecutive_spikes_        = 0;
    auto_capture_active_       = false;
    auto_capture_remaining_ms_ = 0.0;
    has_auto_capture_          = false;
    last_capture_peak_ms_      = 0.0;
    current_capture_peak_ms_   = 0.0;
    frame_snapshots_[0]        = FrameTelemetrySnapshot{};
    frame_snapshots_[1]        = FrameTelemetrySnapshot{};
    published_frame_index_.store(0, std::memory_order_release);
    s_forceEnabled.store(false, std::memory_order_relaxed);
    s_enabled.store(false, std::memory_order_relaxed);
    has_external_samples_.store(false, std::memory_order_relaxed);
}

} // namespace grml::telemetry

// ============================================================================
// C ABI Exports
// ============================================================================
GRML_TELEMETRY_EXPORT uint32_t GRML_CALL RegisterTelemetrySlot(const char* mod_name, const char* hook_name)
{
    return grml::telemetry::HookTelemetryRegistry::Get().RegisterSlot(mod_name, hook_name);
}

GRML_TELEMETRY_EXPORT uint64_t GRML_CALL BeginTelemetryZone(uint32_t slot_id)
{
    if (!grml::telemetry::HookTelemetryRegistry::IsEnabled() ||
        slot_id == grml::telemetry::kInvalidTelemetrySlot) {
        return 0ull;
    }
    return grml::telemetry::TelemetryClock::ReadTsc() | 1ull;
}

GRML_TELEMETRY_EXPORT void GRML_CALL EndTelemetryZone(uint32_t slot_id, uint64_t start_tsc)
{
    if (start_tsc == 0ull) return;
    const uint64_t end_tsc = grml::telemetry::TelemetryClock::ReadTsc();
    const uint64_t delta   = (end_tsc >= start_tsc) ? (end_tsc - start_tsc) : 0ull;
    grml::telemetry::HookTelemetryRegistry::Get().RecordSample(slot_id, delta);
}
