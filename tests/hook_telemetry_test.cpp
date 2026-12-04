#include "runtime/hook_telemetry.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace grml::telemetry;

#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "TEST_CHECK failed: %s (%s:%d)\n",               \
                         #cond, __FILE__, __LINE__);                              \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

namespace {

void testClockCalibration()
{
    const bool ok = TelemetryClock::Calibrate(50);
    TEST_CHECK(ok);
    TEST_CHECK(TelemetryClock::IsCalibrated());

    const double hz = TelemetryClock::GetTscFrequencyHz();
    TEST_CHECK(hz > 100'000'000.0 && hz < 20'000'000'000.0);

    const double factor = TelemetryClock::GetCyclesToMsFactor();
    TEST_CHECK(factor > 0.0);
    TEST_CHECK(std::abs(TelemetryClock::CyclesToMs(1'000'000) - (1'000'000.0 * factor)) < 1e-12);

    const uint64_t t0 = TelemetryClock::ReadTsc();
    const uint64_t t1 = TelemetryClock::ReadTsc();
    TEST_CHECK(t1 >= t0);
}

void testDisabledOverheadAndToggling()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();

    const uint32_t slot = reg.RegisterSlot("TestMod", "HotHook");
    TEST_CHECK(slot != kInvalidTelemetrySlot);
    TEST_CHECK(reg.RegisterSlot("TestMod", "HotHook") == slot); // idempotent

    HookTelemetryRegistry::SetEnabled(false);
    {
        PROFILE_HOOK_SCOPE(slot);
        volatile int x = 0;
        for (int i = 0; i < 100; ++i) x += i;
    }
    const uint64_t z = BeginTelemetryZone(slot);
    TEST_CHECK(z == 0ull);
    EndTelemetryZone(slot, z);

    reg.OnFrameEnd();
    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].calls_per_frame == 0);
    TEST_CHECK(hooks[0].frame_ms == 0.0);
}

void testScopedTimerAndCAbiAggregation()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();
    HookTelemetryRegistry::SetEnabled(true);

    const uint32_t slotA = reg.RegisterSlot("ModAlpha", "HookFast");
    const uint32_t slotB = RegisterTelemetrySlot("ModAlpha", "HookHeavy");
    const uint32_t slotC = RegisterTelemetrySlot("ModBeta", "HookSingle");
    TEST_CHECK(slotA != kInvalidTelemetrySlot);
    TEST_CHECK(slotB != kInvalidTelemetrySlot);
    TEST_CHECK(slotC != kInvalidTelemetrySlot);

    // Record deterministic synthetic samples + real scoped timer
    {
        PROFILE_HOOK_SCOPE(slotA);
    }
    const uint64_t z = BeginTelemetryZone(slotC);
    TEST_CHECK(z != 0ull);
    EndTelemetryZone(slotC, z);

    // Inject known cycle counts so sorting, EMA, and P99 are deterministic
    const uint64_t oneMsCycles = static_cast<uint64_t>(1.0 / TelemetryClock::GetCyclesToMsFactor());
    reg.RecordSample(slotB, oneMsCycles * 2);
    reg.RecordSample(slotB, oneMsCycles * 4);

    reg.OnFrameEnd(0.5);

    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 3);
    // Highest frame_ms must be first (slotB ~6 ms)
    TEST_CHECK(hooks[0].mod_name == "ModAlpha");
    TEST_CHECK(hooks[0].hook_name == "HookHeavy");
    TEST_CHECK(hooks[0].calls_per_frame == 2);
    TEST_CHECK(hooks[0].frame_ms > 5.0 && hooks[0].frame_ms < 7.0);
    TEST_CHECK(hooks[0].max_single_call_ms > 3.5 && hooks[0].max_single_call_ms < 4.5);

    auto mods = reg.GetModSnapshots();
    TEST_CHECK(mods.size() == 2);
    TEST_CHECK(mods[0].mod_name == "ModAlpha");
    TEST_CHECK(mods[0].hook_count == 2);
    TEST_CHECK(mods[0].calls_per_frame == 3);
}

void testRolling120FrameP99AndPeak()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();
    HookTelemetryRegistry::SetEnabled(true);

    const uint32_t slot = reg.RegisterSlot("SpikeMod", "Tick");
    const uint64_t oneMsCycles = static_cast<uint64_t>(1.0 / TelemetryClock::GetCyclesToMsFactor());

    // 118 frames at 1 ms, 1 frame at 5 ms (99th percentile), 1 frame at 10 ms (peak)
    for (int f = 0; f < 120; ++f) {
        if (f == 50) {
            reg.RecordSample(slot, oneMsCycles * 10);
        } else if (f == 90) {
            reg.RecordSample(slot, oneMsCycles * 5);
        } else {
            reg.RecordSample(slot, oneMsCycles * 1);
        }
        reg.OnFrameEnd(0.1);
    }

    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].peak_ms > 9.5 && hooks[0].peak_ms < 10.5);
    TEST_CHECK(hooks[0].p99_ms > 4.5 && hooks[0].p99_ms < 5.5);
}

void testMultiThreadHotPath()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();
    HookTelemetryRegistry::SetEnabled(true);

    const uint32_t slot = reg.RegisterSlot("MtMod", "SharedHook");
    constexpr int kThreads = 4;
    constexpr int kIters   = 10'000;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&reg, slot]() {
            for (int i = 0; i < kIters; ++i) {
                reg.RecordSample(slot, 100);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    reg.OnFrameEnd();
    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].calls_per_frame == static_cast<uint64_t>(kThreads * kIters));
}

void testTieredAutoCaptureAndGating()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();

    const uint32_t slot = reg.RegisterSlot("LagMod", "ExpensiveTick");
    reg.ConfigureAutoCapture(/*spike_threshold_ms=*/33.33, /*trigger_frames=*/3, /*capture_duration_ms=*/100.0);

    // 1. Normal frames with overlay closed -> hooks stay disabled
    for (int i = 0; i < 5; ++i) {
        reg.StepFrameWithMs(16.67, /*overlay_open=*/false);
        TEST_CHECK(!HookTelemetryRegistry::IsEnabled());
        TEST_CHECK(!reg.GetFrameSnapshot().auto_capture_active);
    }

    // 2. Three consecutive spike frames > 33.33 ms trigger auto-capture
    for (int i = 0; i < 3; ++i) {
        reg.StepFrameWithMs(40.0, /*overlay_open=*/false);
    }
    TEST_CHECK(HookTelemetryRegistry::IsEnabled());
    TEST_CHECK(reg.GetFrameSnapshot().auto_capture_active);

    // 3. During auto-capture, hook samples are recorded and aggregated
    {
        PROFILE_HOOK_SCOPE(slot);
    }
    reg.StepFrameWithMs(60.0, /*overlay_open=*/false); // 60 ms elapsed, 40 ms remaining
    TEST_CHECK(HookTelemetryRegistry::IsEnabled());
    TEST_CHECK(reg.GetHookSnapshots().size() == 1);
    TEST_CHECK(reg.GetHookSnapshots()[0].calls_per_frame == 1);

    // 4. Final capture frame records a sample, then capture window finishes ->
    //    hooks turn back off, and subsequent idle frames preserve the captured snapshot.
    {
        PROFILE_HOOK_SCOPE(slot);
    }
    reg.StepFrameWithMs(50.0, /*overlay_open=*/false);
    TEST_CHECK(!HookTelemetryRegistry::IsEnabled());
    reg.StepFrameWithMs(16.67, /*overlay_open=*/false); // idle frame must not wipe captured snapshot
    const auto fSnap = reg.GetFrameSnapshot();
    TEST_CHECK(!fSnap.auto_capture_active);
    TEST_CHECK(fSnap.has_auto_capture);
    TEST_CHECK(fSnap.last_capture_peak_ms >= 60.0);
    TEST_CHECK(reg.GetHookSnapshots().size() == 1);
    TEST_CHECK(reg.GetHookSnapshots()[0].calls_per_frame == 1);

    // 5. Force flag keeps hooks enabled even when overlay is closed
    HookTelemetryRegistry::SetForceEnabled(true);
    reg.StepFrameWithMs(16.67, /*overlay_open=*/false);
    TEST_CHECK(HookTelemetryRegistry::IsEnabled());
    TEST_CHECK(reg.GetFrameSnapshot().force_enabled);
}

void testSingleFrameResultsPersistAcrossIdleFrames()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();
    HookTelemetryRegistry::SetEnabled(true);

    const uint32_t slot = reg.RegisterSlot("OneShotMod", "OnSaveLoaded");
    const uint64_t oneMsCycles = static_cast<uint64_t>(1.0 / TelemetryClock::GetCyclesToMsFactor());
    reg.RecordSample(slot, oneMsCycles * 3);
    reg.OnFrameEnd();

    // Run 150 subsequent frames with 0 calls (exceeds 120-frame rolling window)
    for (int f = 0; f < 150; ++f) {
        reg.OnFrameEnd();
    }

    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].calls_per_frame == 0);
    TEST_CHECK(hooks[0].last_active_calls == 1);
    TEST_CHECK(hooks[0].total_calls == 1);
    TEST_CHECK(hooks[0].last_active_ms > 2.5 && hooks[0].last_active_ms < 3.5);
    TEST_CHECK(hooks[0].all_time_max_call_ms > 2.5 && hooks[0].all_time_max_call_ms < 3.5);
}

void testCompatExternalMsReporting()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();
    HookTelemetryRegistry::SetEnabled(false);

    // Legacy ReportHookTiming / RML v1 compat path reports even when TSC gate is idle
    reg.RecordExternalMs("CompatMod", "LegacyReportHook", 5, 2.5);
    reg.StepFrameWithMs(16.67, /*overlay_open=*/false);

    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].mod_name == "CompatMod");
    TEST_CHECK(hooks[0].hook_name == "LegacyReportHook");
    TEST_CHECK(hooks[0].calls_per_frame == 5);
    TEST_CHECK(hooks[0].total_calls == 5);
    TEST_CHECK(hooks[0].frame_ms > 2.4 && hooks[0].frame_ms < 2.6);
    TEST_CHECK(hooks[0].all_time_max_call_ms > 0.45 && hooks[0].all_time_max_call_ms < 0.55);
}

static double __cdecl sampleSixArgDetour(int a, double b, int c, float d, int64_t e, int f)
{
    return static_cast<double>(a + c) + b + static_cast<double>(d) + static_cast<double>(e + f);
}

void testAutoWrapDetourThunk()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();

    using FnType = double(__cdecl*)(int, double, int, float, int64_t, int);
    void* wrappedPtr = reg.WrapDetour("WrappedMod", "SixArgHook", reinterpret_cast<void*>(&sampleSixArgDetour));
    TEST_CHECK(wrappedPtr != nullptr);
    TEST_CHECK(wrappedPtr != reinterpret_cast<void*>(&sampleSixArgDetour));

    auto wrappedFn = reinterpret_cast<FnType>(wrappedPtr);

    // 1. Telemetry disabled -> fast-path tail call, exact return value, 0 recorded calls
    HookTelemetryRegistry::SetEnabled(false);
    const double r1 = wrappedFn(10, 2.5, 20, 1.5f, 100, 7);
    TEST_CHECK(std::abs(r1 - 141.0) < 1e-9);
    reg.OnFrameEnd();
    TEST_CHECK(reg.GetHookSnapshots().size() == 1);
    TEST_CHECK(reg.GetHookSnapshots()[0].calls_per_frame == 0);

    // 2. Telemetry enabled -> preserves all 6 args + float return, records 1 call
    HookTelemetryRegistry::SetEnabled(true);
    const double r2 = wrappedFn(10, 2.5, 20, 1.5f, 100, 7);
    TEST_CHECK(std::abs(r2 - 141.0) < 1e-9);
    reg.OnFrameEnd();
    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].calls_per_frame == 1);
    TEST_CHECK(hooks[0].total_calls == 1);
}

void testAutoWrapCallCountThunk()
{
    auto& reg = HookTelemetryRegistry::Get();
    reg.Reset();

    using FnType = double(__cdecl*)(int, double, int, float, int64_t, int);
    void* wrappedPtr = reg.WrapDetourCallCount("CompatMod", "SixArgCallCount", reinterpret_cast<void*>(&sampleSixArgDetour));
    TEST_CHECK(wrappedPtr != nullptr);
    TEST_CHECK(wrappedPtr != reinterpret_cast<void*>(&sampleSixArgDetour));

    auto wrappedFn = reinterpret_cast<FnType>(wrappedPtr);

    HookTelemetryRegistry::SetEnabled(false);
    const double r1 = wrappedFn(10, 2.5, 20, 1.5f, 100, 7);
    TEST_CHECK(std::abs(r1 - 141.0) < 1e-9);
    reg.OnFrameEnd();
    TEST_CHECK(reg.GetHookSnapshots()[0].calls_per_frame == 0);

    HookTelemetryRegistry::SetEnabled(true);
    const double r2 = wrappedFn(10, 2.5, 20, 1.5f, 100, 7);
    const double r3 = wrappedFn(10, 2.5, 20, 1.5f, 100, 7);
    TEST_CHECK(std::abs(r2 - 141.0) < 1e-9);
    TEST_CHECK(std::abs(r3 - 141.0) < 1e-9);
    reg.OnFrameEnd();
    auto hooks = reg.GetHookSnapshots();
    TEST_CHECK(hooks.size() == 1);
    TEST_CHECK(hooks[0].calls_per_frame == 2);
    TEST_CHECK(hooks[0].total_calls == 2);
}

} // namespace

int main()
{
    testClockCalibration();
    testDisabledOverheadAndToggling();
    testScopedTimerAndCAbiAggregation();
    testRolling120FrameP99AndPeak();
    testMultiThreadHotPath();
    testTieredAutoCaptureAndGating();
    testSingleFrameResultsPersistAcrossIdleFrames();
    testCompatExternalMsReporting();
    testAutoWrapDetourThunk();
    testAutoWrapCallCountThunk();
    std::printf("All hook_telemetry tests passed.\n");
    return 0;
}
