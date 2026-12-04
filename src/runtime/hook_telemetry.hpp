#pragma once
// ============================================================================
// hook_telemetry.hpp — Low-Overhead Invariant-TSC Hook & Mod Telemetry System
// ============================================================================
// Design invariants:
//   1. Zero heap allocations, zero mutexes, zero string lookups on hook hot paths.
//   2. Cache-line aligned (64B) atomic counters prevent false sharing across
//      game simulation, rendering, and file-I/O threads.
//   3. Disabled overhead reduces to a single relaxed atomic boolean load.
//   4. Clean C ABI exports (RegisterTelemetrySlot / BeginTelemetryZone /
//      EndTelemetryZone) allow external mod DLLs (/MT static CRT) to instrument
//      their own hooks without ABI mismatches.
// ============================================================================

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <string_view>

#if defined(_WIN32)
  #ifndef GRML_CALL
    #define GRML_CALL __cdecl
  #endif
  #ifndef GRML_TELEMETRY_EXPORT
    #ifdef GRML_RUNTIME_EXPORTS
      #define GRML_TELEMETRY_EXPORT extern "C" __declspec(dllexport)
    #else
      #define GRML_TELEMETRY_EXPORT extern "C"
    #endif
  #endif
#else
  #define GRML_CALL
  #define GRML_TELEMETRY_EXPORT extern "C"
#endif

#if defined(_MSC_VER)
  #include <intrin.h>
#else
  #include <x86intrin.h>
#endif

namespace grml::telemetry {

inline constexpr uint32_t kInvalidTelemetrySlot = 0xFFFFFFFFu;
inline constexpr uint32_t kMaxTelemetryHooks    = 512u;
inline constexpr uint32_t kMaxTelemetryMods     = 128u;
inline constexpr uint32_t kTelemetryHistoryLen  = 120u;
inline constexpr double   kDefaultEmaAlpha      = 0.1;
inline constexpr double   kDefaultSpikeThresholdMs     = 33.33;
inline constexpr uint32_t kDefaultSpikeTriggerFrames   = 3u;
inline constexpr double   kDefaultAutoCaptureMs        = 3000.0;

// ============================================================================
// 1. Invariant TSC Calibration & Serialized Timestamp Helper
// ============================================================================
class TelemetryClock {
public:
    // Calibrates TSC frequency against QueryPerformanceCounter over `window_ms`.
    // Safe to call at launcher/runtime startup; subsequent calls re-calibrate.
    static bool Calibrate(uint32_t window_ms = 50) noexcept;

    // Fast serialized TSC read using _mm_lfence() + __rdtscp() so out-of-order
    // execution does not skew short hook measurements.
    static inline uint64_t ReadTsc() noexcept
    {
        unsigned int aux = 0;
        _mm_lfence();
        const uint64_t tsc = __rdtscp(&aux);
        _mm_lfence();
        return tsc;
    }

    static inline double CyclesToMs(uint64_t cycles) noexcept
    {
        return static_cast<double>(cycles) * s_cyclesToMs.load(std::memory_order_relaxed);
    }

    static inline double CyclesToUs(uint64_t cycles) noexcept
    {
        return static_cast<double>(cycles) * s_cyclesToUs.load(std::memory_order_relaxed);
    }

    static inline double GetCyclesToMsFactor() noexcept
    {
        return s_cyclesToMs.load(std::memory_order_relaxed);
    }

    static inline double GetTscFrequencyHz() noexcept
    {
        return s_tscFreqHz.load(std::memory_order_relaxed);
    }

    static inline bool HasInvariantTsc() noexcept
    {
        return s_hasInvariantTsc.load(std::memory_order_relaxed);
    }

    static inline bool IsCalibrated() noexcept
    {
        return s_calibrated.load(std::memory_order_acquire);
    }

private:
    static inline std::atomic<double> s_cyclesToMs{1.0 / 3'000'000.0};
    static inline std::atomic<double> s_cyclesToUs{1.0 / 3'000.0};
    static inline std::atomic<double> s_tscFreqHz{3'000'000'000.0};
    static inline std::atomic<bool>   s_hasInvariantTsc{false};
    static inline std::atomic<bool>   s_calibrated{false};
};

// ============================================================================
// 2. Read-Only Snapshot Structs (Consumed by UI / Present Thread)
// ============================================================================
struct HookTelemetrySnapshot {
    std::string_view mod_name;
    std::string_view hook_name;
    uint32_t         slot_id{kInvalidTelemetrySlot};
    uint64_t         calls_per_frame{0};
    uint64_t         last_active_calls{0};
    uint64_t         total_calls{0};
    double           frame_ms{0.0};
    double           frame_us{0.0};
    double           last_active_ms{0.0};
    double           ema_ms{0.0};
    double           peak_ms{0.0};
    double           p99_ms{0.0};
    double           max_single_call_ms{0.0};
    double           all_time_max_call_ms{0.0};
};

struct ModTelemetrySnapshot {
    std::string_view mod_name;
    uint32_t         hook_count{0};
    uint64_t         calls_per_frame{0};
    uint64_t         last_active_calls{0};
    uint64_t         total_calls{0};
    double           frame_ms{0.0};
    double           frame_us{0.0};
    double           last_active_ms{0.0};
    double           ema_ms{0.0};
    double           peak_ms{0.0};
    double           p99_ms{0.0};
    double           max_single_call_ms{0.0};
    double           all_time_max_call_ms{0.0};
};

struct FrameTelemetrySnapshot {
    double   frame_ms{0.0};
    double   fps{0.0};
    double   ema_ms{0.0};
    double   peak_ms{0.0};
    double   p99_ms{0.0};
    bool     hooks_active{false};
    bool     force_enabled{false};
    bool     auto_capture_active{false};
    bool     has_auto_capture{false};
    double   last_capture_peak_ms{0.0};
};

// ============================================================================
// 3. Zero-Lock Hot-Path Counter Registry
// ============================================================================
class HookTelemetryRegistry {
public:
    static HookTelemetryRegistry& Get() noexcept;

    // Global runtime toggle: when false, ScopedHookTimer / BeginTelemetryZone
    // perform only a single relaxed atomic load and skip TSC/counter updates.
    static inline bool IsEnabled() noexcept
    {
        return s_enabled.load(std::memory_order_relaxed);
    }

    static inline void SetEnabled(bool enabled) noexcept
    {
        s_enabled.store(enabled, std::memory_order_relaxed);
    }

    // Persistent override (e.g. --profile-hooks launch flag or UI toggle).
    static inline bool IsForceEnabled() noexcept
    {
        return s_forceEnabled.load(std::memory_order_relaxed);
    }

    static inline void SetForceEnabled(bool forced) noexcept
    {
        s_forceEnabled.store(forced, std::memory_order_relaxed);
        if (forced) {
            s_enabled.store(true, std::memory_order_relaxed);
        }
    }

    // Configures optional spike auto-capture thresholds.
    void ConfigureAutoCapture(double   spike_threshold_ms   = kDefaultSpikeThresholdMs,
                              uint32_t trigger_frames       = kDefaultSpikeTriggerFrames,
                              double   capture_duration_ms  = kDefaultAutoCaptureMs) noexcept;

    // Tiered Telemetry: always-on QPC frame timer (1 call per Present).
    // Drives auto-capture on frame spikes and only aggregates/updates per-hook
    // snapshots when hook profiling was active on the completed frame.
    void OnPresentFrame(bool overlay_open, double ema_alpha = kDefaultEmaAlpha) noexcept;

    // Deterministic test/custom-clock entry point for tiered frame stepping.
    void StepFrameWithMs(double frame_ms, bool overlay_open, double ema_alpha = kDefaultEmaAlpha) noexcept;

    FrameTelemetrySnapshot GetFrameSnapshot() const noexcept;

    // Registers (or retrieves existing) slot for `(mod_name, hook_name)`.
    // Call during mod/hook initialization; returns `kInvalidTelemetrySlot` if full.
    uint32_t RegisterSlot(const char* mod_name, const char* hook_name) noexcept;

    // Lock-free hot-path sample recording. Zero allocations, zero mutexes.
    inline void RecordSample(uint32_t slot_id, uint64_t elapsed_cycles) noexcept
    {
        RecordSampleBatch(slot_id, 1, elapsed_cycles, elapsed_cycles);
    }

    inline void RecordSampleBatch(uint32_t slot_id,
                                  uint64_t call_delta,
                                  uint64_t total_cycles,
                                  uint64_t max_single_call_cycles) noexcept
    {
        if (slot_id >= kMaxTelemetryHooks) return;
        HotSlotCounters& c = hot_slots_[slot_id];
        if (call_delta > 0) {
            c.call_count.fetch_add(call_delta, std::memory_order_relaxed);
        }
        if (total_cycles > 0) {
            c.total_cycles.fetch_add(total_cycles, std::memory_order_relaxed);
        }

        uint64_t prev_max = c.max_single_call_cycles.load(std::memory_order_relaxed);
        while (max_single_call_cycles > prev_max &&
               !c.max_single_call_cycles.compare_exchange_weak(
                   prev_max, max_single_call_cycles,
                   std::memory_order_relaxed, std::memory_order_relaxed)) {
        }
    }

    // Compatibility bridge for GrmlUiApi::ReportHookTiming / RML v1 mods.
    void RecordExternalMs(const char* mod_name,
                          const char* hook_name,
                          uint64_t    calls_delta,
                          double      elapsed_ms) noexcept;

    // Auto-wraps an arbitrary x64 __fastcall detour function with a lightweight
    // executable thunk gated by `s_enabled`. When `s_enabled` is false, the thunk
    // performs a single relaxed byte read + jz + tail-call jmp (~1 ns).
    // Returns `detour` unchanged if wrapping fails or `detour == nullptr`.
    void* WrapDetour(const char* mod_name, const char* hook_name, void* detour) noexcept;

    // Crash-free call-count-only entry thunk: increments `call_count` atomically
    // when `s_enabled` is true and tail-calls `detour` without touching `rsp`,
    // `[rsp]`, TLS, or any argument register. Safe for all compat/inline hooks.
    void* WrapDetourCallCount(const char* mod_name, const char* hook_name, void* detour) noexcept;

    // Called once per frame (e.g., inside DX11 Present). Exchanges/resets hot-path
    // atomics, converts cycles to ms/us, updates EMA + 120-frame peak/P99 stats,
    // and publishes sorted read-only snapshots.
    void OnFrameEnd(double ema_alpha = kDefaultEmaAlpha) noexcept;

    // Read-only snapshots sorted descending by frame time cost (with EMA tie-break).
    std::span<const HookTelemetrySnapshot> GetHookSnapshots() const noexcept;
    std::span<const ModTelemetrySnapshot>  GetModSnapshots() const noexcept;

    // Clears all registered slots & stats (intended for unit tests).
    void Reset() noexcept;

private:
    HookTelemetryRegistry() noexcept = default;

    struct alignas(64) HotSlotCounters {
        std::atomic<uint64_t> call_count{0};
        std::atomic<uint64_t> total_cycles{0};
        std::atomic<uint64_t> max_single_call_cycles{0};
        uint8_t               padding[64 - 3 * sizeof(std::atomic<uint64_t>)]{};
    };
    static_assert(sizeof(HotSlotCounters) == 64, "HotSlotCounters must be 64 bytes");
    static_assert(alignof(HotSlotCounters) == 64, "HotSlotCounters must be 64-byte aligned");

    struct ColdHookState {
        char     mod_name[64]{};
        char     hook_name[64]{};
        uint32_t mod_index{0};
        bool     active{false};

        uint64_t last_calls{0};
        uint64_t last_active_calls{0};
        uint64_t total_calls{0};
        double   last_frame_ms{0.0};
        double   last_active_ms{0.0};
        double   ema_ms{0.0};
        double   peak_ms{0.0};
        double   p99_ms{0.0};
        double   max_single_call_ms{0.0};
        double   all_time_max_call_ms{0.0};
        bool     has_ema{false};

        double   history_ms[kTelemetryHistoryLen]{};
        uint32_t history_count{0};
        uint32_t history_head{0};
    };

    struct ColdModState {
        char     mod_name[64]{};
        bool     active{false};
        uint32_t hook_count{0};

        uint64_t last_calls{0};
        uint64_t last_active_calls{0};
        uint64_t total_calls{0};
        double   last_frame_ms{0.0};
        double   last_active_ms{0.0};
        double   ema_ms{0.0};
        double   peak_ms{0.0};
        double   p99_ms{0.0};
        double   max_single_call_ms{0.0};
        double   all_time_max_call_ms{0.0};
        bool     has_ema{false};

        double   history_ms[kTelemetryHistoryLen]{};
        uint32_t history_count{0};
        uint32_t history_head{0};
    };

    struct SnapshotBuffer {
        std::array<HookTelemetrySnapshot, kMaxTelemetryHooks> hooks{};
        std::array<ModTelemetrySnapshot, kMaxTelemetryMods>   mods{};
        uint32_t hook_count{0};
        uint32_t mod_count{0};
    };

    static inline std::atomic<bool> s_enabled{false};
    static inline std::atomic<bool> s_forceEnabled{false};
    std::atomic<bool>               has_external_samples_{false};

    std::array<HotSlotCounters, kMaxTelemetryHooks> hot_slots_{};
    std::array<ColdHookState, kMaxTelemetryHooks>   cold_hooks_{};
    std::array<ColdModState, kMaxTelemetryMods>     cold_mods_{};

    std::mutex reg_mutex_;
    uint32_t   slot_count_{0};
    uint32_t   mod_count_{0};

    // Always-on QPC frame timer & auto-capture state (Present thread only).
    int64_t  qpc_freq_{0};
    int64_t  last_present_qpc_{0};
    double   frame_ema_ms_{0.0};
    double   frame_peak_ms_{0.0};
    double   frame_p99_ms_{0.0};
    bool     frame_has_ema_{false};
    double   frame_history_ms_[kTelemetryHistoryLen]{};
    uint32_t frame_history_count_{0};
    uint32_t frame_history_head_{0};
    double   last_frame_ms_{0.0};

    double   spike_threshold_ms_{kDefaultSpikeThresholdMs};
    uint32_t spike_trigger_frames_{kDefaultSpikeTriggerFrames};
    double   auto_capture_duration_ms_{kDefaultAutoCaptureMs};
    uint32_t consecutive_spikes_{0};
    bool     auto_capture_active_{false};
    double   auto_capture_remaining_ms_{0.0};
    bool     has_auto_capture_{false};
    double   last_capture_peak_ms_{0.0};
    double   current_capture_peak_ms_{0.0};

    // Double-buffered snapshots: OnFrameEnd writes to the back buffer and
    // atomically publishes its index so readers never touch hot-path atomics.
    std::array<SnapshotBuffer, 2> snapshot_buffers_{};
    std::atomic<uint32_t>         published_index_{0};
    std::atomic<uint32_t>         published_frame_index_{0};
    std::array<FrameTelemetrySnapshot, 2> frame_snapshots_{};
};

// ============================================================================
// 4. RAII Scoped Hook Timer & Toggleable Macro
// ============================================================================
class ScopedHookTimer {
public:
    explicit inline ScopedHookTimer(uint32_t slot_id) noexcept
        : slot_id_(slot_id)
        , enabled_(HookTelemetryRegistry::IsEnabled() && slot_id != kInvalidTelemetrySlot)
    {
        if (enabled_) {
            start_tsc_ = TelemetryClock::ReadTsc();
        }
    }

    inline ~ScopedHookTimer() noexcept
    {
        if (enabled_) {
            const uint64_t end_tsc = TelemetryClock::ReadTsc();
            const uint64_t delta   = (end_tsc >= start_tsc_) ? (end_tsc - start_tsc_) : 0;
            HookTelemetryRegistry::Get().RecordSample(slot_id_, delta);
        }
    }

    ScopedHookTimer(const ScopedHookTimer&)            = delete;
    ScopedHookTimer& operator=(const ScopedHookTimer&) = delete;
    ScopedHookTimer(ScopedHookTimer&&)                 = delete;
    ScopedHookTimer& operator=(ScopedHookTimer&&)      = delete;

private:
    uint32_t slot_id_;
    bool     enabled_;
    uint64_t start_tsc_{0};
};

} // namespace grml::telemetry

#define GRML_TELEMETRY_CONCAT_INNER(a, b) a##b
#define GRML_TELEMETRY_CONCAT(a, b)       GRML_TELEMETRY_CONCAT_INNER(a, b)
#define PROFILE_HOOK_SCOPE(slot_id) \
    ::grml::telemetry::ScopedHookTimer GRML_TELEMETRY_CONCAT(_grml_telemetry_scope_, __LINE__)(slot_id)

// ============================================================================
// 5. Clean C ABI Exports for External Mod DLLs
// ============================================================================
GRML_TELEMETRY_EXPORT uint32_t GRML_CALL RegisterTelemetrySlot(const char* mod_name, const char* hook_name);
GRML_TELEMETRY_EXPORT uint64_t GRML_CALL BeginTelemetryZone(uint32_t slot_id);
GRML_TELEMETRY_EXPORT void     GRML_CALL EndTelemetryZone(uint32_t slot_id, uint64_t start_tsc);
