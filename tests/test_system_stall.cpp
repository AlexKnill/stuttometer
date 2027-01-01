#include "test_common.hpp"
#include "stuttometer/internal/etw_kernel_opcodes.hpp"
#include "stuttometer/internal/system_stall_monitor.hpp"
#include "stuttometer/system_stall.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include "test_alloc_guard.hpp"
#include "stuttometer/cli_parser.hpp"
#include "stuttometer/correlator.hpp"
#include "stuttometer/flight_recorder.hpp"
#include "stuttometer/gui_config.hpp"
#include "stuttometer/internal/async_report_writer.hpp"
#include "stuttometer/internal/display_strings.hpp"
#include "stuttometer/internal/keep_awake.hpp"
#include "stuttometer/internal/redaction_utils.hpp"
#include "stuttometer/internal/session_helpers.hpp"
#include "stuttometer/internal/utc_time.hpp"
#include "stuttometer/json_reporter.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/session_benchmark.hpp"
#include "stuttometer/session_bundle.hpp"
#include "stuttometer/trigger_engine.hpp"

using namespace stuttometer;

static void test_system_stall_labels_and_severity() {
    std::cout << "[TEST] System stall trigger labels and severity...\n";
    STUTTO_ASSERT(trigger_source_to_string(TriggerSource::SYSTEM_STALL) == "SYSTEM_STALL");
    STUTTO_ASSERT(display::trigger_source_display("SYSTEM_STALL") == "System stall");
    STUTTO_ASSERT(trigger_reason_to_string(TriggerReason::SYSTEM_STALL) == "SYSTEM_STALL");
    STUTTO_ASSERT(display::trigger_reason_display("SYSTEM_STALL") == "Response gap");
    STUTTO_ASSERT(display::hypothesis_display("system_wide_execution_blackout") == "All CPU cores stopped");
    STUTTO_ASSERT(display::hypothesis_display("system_stall_unexplained") == "System stall details");

    TriggerInfo t{};
    t.source = TriggerSource::SYSTEM_STALL;
    t.duration_ms = 50.0;
    STUTTO_ASSERT(classify_severity(t, 16.67) == MetricSeverity::DANGER);
    STUTTO_ASSERT(classify_severity(t, 100.0) == MetricSeverity::DANGER);
}

static void test_system_stall_not_counted_as_stutter() {
    std::cout << "[TEST] System stall is not counted by the session benchmark...\n";
    SessionBenchmark benchmark(get_qpc_frequency());

    DiagnosticReport report;
    report.trigger.source = TriggerSource::SYSTEM_STALL;
    report.trigger.duration_ms = 188.0;
    report.trigger.target_pid = 0;
    benchmark.ingest_report(report);

    const auto summary = benchmark.get_summary();
    STUTTO_ASSERT(summary.stutters_detected == 0);
    STUTTO_ASSERT(summary.minor_stutters == 0);
    STUTTO_ASSERT(summary.audio_glitches_detected == 0);
    STUTTO_ASSERT(summary.culprits.empty());

    // Control: the same report from a frame source is counted.
    report.trigger.source = TriggerSource::DXGI_PRESENT_STUTTER;
    benchmark.ingest_report(report);
    STUTTO_ASSERT(benchmark.get_summary().stutters_detected == 1);
}

static uint64_t ticks(double ms) {
    return ms_to_qpc_delta(ms, get_qpc_frequency());
}

static SystemStall stall_ending_now(double gap_ms) {
    const uint64_t end = get_current_qpc();
    return {end - ticks(gap_ms), end};
}

// Waits out the post-window on paper and returns the report, which must be ready.
struct Polled {
    TriggerInfo trigger;
    uint64_t from_qpc{0};
    uint64_t to_qpc{0};
};
static Polled poll_report(TriggerEngine& engine) {
    Polled p;
    STUTTO_ASSERT(engine.poll_state(get_current_qpc() + ticks(1001.0), p.trigger, p.from_qpc, p.to_qpc));
    return p;
}

static bool within_a_tick(uint64_t a, uint64_t b) {
    return (a > b ? a - b : b - a) <= 1;
}

static void test_engine_reports_stall() {
    std::cout << "[TEST] The trigger engine reports a stall...\n";
    for (const auto& [gap_ms, pre_ms] : {std::pair{188.0, 1188.0}, std::pair{5000.0, 6000.0}}) {
        TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
        const SystemStall s = stall_ending_now(gap_ms);
        STUTTO_ASSERT(engine.on_system_stall(s));

        // The engine waits for the whole second after the stall, not just the configured 30 ms.
        Polled early;
        STUTTO_ASSERT(!engine.poll_state(s.end_qpc + ticks(900.0), early.trigger, early.from_qpc, early.to_qpc));

        const Polled p = poll_report(engine);
        STUTTO_ASSERT(p.trigger.source == TriggerSource::SYSTEM_STALL);
        STUTTO_ASSERT(p.trigger.reason == TriggerReason::SYSTEM_STALL);
        STUTTO_ASSERT(std::abs(p.trigger.duration_ms - gap_ms) < 0.001);
        STUTTO_ASSERT(p.trigger.trigger_timestamp_qpc == s.end_qpc);
        STUTTO_ASSERT(p.trigger.target_pid == 0);
        STUTTO_ASSERT(p.trigger._pad1 == 0);
        STUTTO_ASSERT(within_a_tick(p.from_qpc, s.end_qpc - ticks(pre_ms)));
        STUTTO_ASSERT(p.to_qpc == s.end_qpc + ticks(1000.0));
    }

    // A longer configured post-window is kept.
    TriggerConfig config;
    config.window_post_ms = 2000.0;
    TriggerEngine engine(config, get_qpc_frequency());
    const SystemStall s = stall_ending_now(188.0);
    STUTTO_ASSERT(engine.on_system_stall(s));
    Polled p;
    STUTTO_ASSERT(engine.poll_state(get_current_qpc() + ticks(2001.0), p.trigger, p.from_qpc, p.to_qpc));
    STUTTO_ASSERT(p.to_qpc == s.end_qpc + ticks(2000.0));
}

static void test_engine_rejects_empty_stall() {
    std::cout << "[TEST] A stall that does not end after it starts is not taken...\n";
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    const uint64_t now = get_current_qpc();
    STUTTO_ASSERT(!engine.on_system_stall({now, now}));
    STUTTO_ASSERT(!engine.on_system_stall({now, now - 1}));
    STUTTO_ASSERT(engine.current_state() == TriggerState::ARMED);
}

static void test_engine_stall_ignores_target_and_severity() {
    std::cout << "[TEST] A stall is taken with a target process and any minimum severity...\n";
    TriggerConfig config;
    config.target_pid = 4321;
    config.min_report_severity = ReportSeverity::DANGER;
    TriggerEngine attached(config, get_qpc_frequency());
    STUTTO_ASSERT(attached.on_system_stall(stall_ending_now(50.0)));
    STUTTO_ASSERT(poll_report(attached).trigger.target_pid == 0);

    // The target is not running yet.
    config.target_pid = 0;
    config.target_process_name = "game.exe";
    TriggerEngine waiting(config, get_qpc_frequency());
    STUTTO_ASSERT(waiting.is_target_waiting());
    STUTTO_ASSERT(waiting.on_system_stall(stall_ending_now(50.0)));
}

static void test_engine_stall_waits_for_audio_report() {
    std::cout << "[TEST] A stall waits while an audio glitch from the same freeze is reported...\n";
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    const SystemStall s = stall_ending_now(188.0);
    STUTTO_ASSERT(engine.on_audio_glitch(0, 0, 1, s.end_qpc));
    STUTTO_ASSERT(!engine.on_system_stall(s));

    STUTTO_ASSERT(poll_report(engine).trigger.source == TriggerSource::AUDIO_GLITCH);
    STUTTO_ASSERT(!engine.on_system_stall(s));

    const uint64_t done = get_current_qpc();
    engine.on_report_completed(done);
    STUTTO_ASSERT(engine.current_state() == TriggerState::COOLDOWN);
    STUTTO_ASSERT(!engine.on_system_stall(s));
    STUTTO_ASSERT(engine.suppressed_trigger_count() == 0);

    Polled none;
    STUTTO_ASSERT(!engine.poll_state(done + ticks(1001.0), none.trigger, none.from_qpc, none.to_qpc));
    STUTTO_ASSERT(engine.on_system_stall(s));
    STUTTO_ASSERT(poll_report(engine).trigger.trigger_timestamp_qpc == s.end_qpc);
}

static void test_engine_stall_losing_its_claim_is_not_suppressed() {
    std::cout << "[TEST] A stall that loses the engine after the state check is not counted...\n";
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    engine.set_pause_only_generation_for_test(UINT64_MAX);
    engine.set_pause_after_claim_for_test(true);
    std::atomic<bool> taken{true};
    std::thread caller([&] { taken = engine.on_system_stall(stall_ending_now(188.0)); });
    while (!engine.claim_phase_entered_for_test()) std::this_thread::yield();

    // The watchdog takes the claim back while the caller is held up.
    Polled none;
    STUTTO_ASSERT(!engine.poll_state(get_current_qpc() + ticks(6000.0), none.trigger, none.from_qpc, none.to_qpc));
    engine.reset_test_seams();
    caller.join();
    STUTTO_ASSERT(!taken);
    STUTTO_ASSERT(engine.suppressed_trigger_count() == 0);
}

constexpr uint32_t kGamePid = 4321;

// 12 smooth frames and then one of 100 ms, as DXGI presents or as kernel frames.
static bool slow_frame(TriggerEngine& engine, bool dxgi) {
    uint64_t qpc = get_current_qpc();
    const auto frame = [&](double ms) {
        qpc += ticks(ms);
        return dxgi ? engine.on_dxgi_present(kGamePid, 1, ms, qpc) : engine.on_kernel_frame_stall(kGamePid, 1, ms, qpc);
    };
    for (int i = 0; i < 12; ++i) STUTTO_ASSERT(!frame(8.0));
    return frame(100.0);
}

static void add_open_judder_episode(TriggerEngine& engine) {
    RollingFrameStats stats{};
    reset_frame_stats(stats, 1000);
    for (uint64_t i = 0; i < 16; ++i) push_clean_frame(stats, 16666, 10'000'000 + i * 166'660, 0.35);
    stats.judder_episode_active = 1;
    stats.judder_episode_alternations = 8;
    stats.judder_episode_max_swing_q100 = 120;
    stats.judder_episode_start_qpc = 20'000'000;
    stats.judder_episode_last_alt_qpc = 25'000'000;
    engine.inject_pacing_stats_for_test((uint64_t{kGamePid} << 32) | 1, stats);
}

// Every kind of trigger except a stall. Each returns whether the engine took or produced it.
struct OtherTrigger {
    const char* name;
    bool (*fire)(TriggerEngine&);
};
constexpr OtherTrigger kOtherTriggers[] = {
    {"DXGI present", [](TriggerEngine& e) { return slow_frame(e, true); }},
    {"kernel frame", [](TriggerEngine& e) { return slow_frame(e, false); }},
    {"audio glitch", [](TriggerEngine& e) { return e.on_audio_glitch(0, 0, 1, get_current_qpc()); }},
    {"DWM glitch", [](TriggerEngine& e) { return e.on_dwm_glitch(0, 0, 3, 50.0, get_current_qpc()); }},
    {"judder flush", [](TriggerEngine& e) {
        add_open_judder_episode(e);
        return e.flush_pending_judder_episodes(26'000'000) > 0;
    }},
    {"judder flush to a list", [](TriggerEngine& e) {
        add_open_judder_episode(e);
        std::vector<TriggerEngine::FlushedTrigger> flushed;
        const size_t count = e.flush_pending_judder_episodes(26'000'000, flushed);
        STUTTO_ASSERT(flushed.size() == count);
        return count > 0;
    }},
};

static TriggerConfig only_stalls_config(bool only_system_stalls) {
    TriggerConfig config;
    config.target_pid = kGamePid;
    config.only_system_stalls = only_system_stalls;
    return config;
}

static bool counted_nothing(TriggerEngine& engine) {
    FilteredEvent event;
    return engine.suppressed_trigger_count() == 0 && engine.filtered_reports() == 0 &&
           engine.filtered_stall_ms() == 0 && !engine.pop_filtered_event(event);
}

static void test_engine_only_system_stalls() {
    std::cout << "[TEST] With only stalls wanted, nothing else is reported or counted...\n";
    STUTTO_ASSERT(!TriggerConfig{}.only_system_stalls);
    for (const OtherTrigger& other : kOtherTriggers) {
        std::cout << "  " << other.name << "\n";
        TriggerEngine normal(only_stalls_config(false), get_qpc_frequency());
        STUTTO_ASSERT(other.fire(normal));

        TriggerEngine engine(only_stalls_config(true), get_qpc_frequency());
        STUTTO_ASSERT(!other.fire(engine));
        STUTTO_ASSERT(engine.current_state() == TriggerState::ARMED);
        STUTTO_ASSERT(counted_nothing(engine));

        // The stall is taken, and the other trigger still counts for nothing while the engine is busy with it.
        const SystemStall s = stall_ending_now(188.0);
        STUTTO_ASSERT(engine.on_system_stall(s));
        STUTTO_ASSERT(!other.fire(engine));
        STUTTO_ASSERT(counted_nothing(engine));
        STUTTO_ASSERT(poll_report(engine).trigger.trigger_timestamp_qpc == s.end_qpc);
    }
}

static void test_engine_only_system_stalls_can_be_switched_off() {
    std::cout << "[TEST] Everything is reported again once the engine no longer wants only stalls...\n";
    for (const OtherTrigger& other : kOtherTriggers) {
        TriggerEngine engine(only_stalls_config(true), get_qpc_frequency());
        engine.set_only_system_stalls(false);
        STUTTO_ASSERT(other.fire(engine));
    }
}

static void test_engine_only_system_stalls_filters_nothing() {
    std::cout << "[TEST] With only stalls wanted, small glitches are not counted as filtered...\n";
    for (const bool only : {false, true}) {
        TriggerConfig config = only_stalls_config(only);
        config.kernel_frame_stall_min_missed_vblanks = 50;
        config.dwm_min_missed_vblanks = 50;
        TriggerEngine engine(config, get_qpc_frequency());
        STUTTO_ASSERT(!slow_frame(engine, false));
        STUTTO_ASSERT(!engine.on_dwm_glitch(0, 0, 3, 50.0, get_current_qpc()));
        STUTTO_ASSERT(engine.filtered_reports() == (only ? 0u : 2u));
    }
}

static void test_engine_only_system_stalls_keeps_the_benchmark() {
    std::cout << "[TEST] With only stalls wanted, frames still reach the session benchmark...\n";
    for (const bool dxgi : {true, false}) {
        uint64_t frames[2]{};
        for (const bool only : {false, true}) {
            SessionBenchmark benchmark(get_qpc_frequency());
            benchmark.retarget(kGamePid);
            TriggerEngine engine(only_stalls_config(only), get_qpc_frequency());
            engine.set_benchmark_sink(&benchmark);
            // Kernel frames count from one second after the target was attached.
            uint64_t qpc = get_current_qpc() + ticks(2000.0);
            for (int i = 0; i < 20; ++i) {
                qpc += ticks(8.0);
                if (dxgi) engine.on_dxgi_present(kGamePid, 1, 8.0, qpc);
                else engine.on_kernel_frame_stall(kGamePid, 1, 8.0, qpc);
            }
            frames[only] = benchmark.get_summary().total_frames;
        }
        STUTTO_ASSERT(frames[0] > 0);
        STUTTO_ASSERT(frames[0] == frames[1]);
    }
}

static void test_only_system_stalls_needs_detection() {
    std::cout << "[TEST] Reporting only stalls has no effect without stall detection...\n";
    using session_helpers::reports_only_system_stalls;
    STUTTO_ASSERT(reports_only_system_stalls(true, true));
    STUTTO_ASSERT(!reports_only_system_stalls(true, false));
    STUTTO_ASSERT(!reports_only_system_stalls(false, false));
    STUTTO_ASSERT(!reports_only_system_stalls(false, true));

    TriggerEngine engine(only_stalls_config(reports_only_system_stalls(false, true)), get_qpc_frequency());
    STUTTO_ASSERT(slow_frame(engine, true));
}

static const std::string kBlackoutSummary =
    "All CPU cores stopped at once. A firmware interrupt (SMI) or hypervisor stall is likely.";
static const std::string kInterruptsSummary =
    "Programs were held up on every core, but Windows was still handling interrupts. "
    "This points to software or a driver, not a firmware freeze.";

static const std::string kInconclusiveSummary =
    "The PC stalled, but there was not enough evidence to say which cores stopped.";

// Windows kept recording during the stall, except where every core stopped. The cores were busy: 188 samples are
// exactly half of 1 per ms on each of the 2 cores.
static SystemStallAnalysis analysis_with(StallVerdict verdict) {
    SystemStallAnalysis a;
    a.stall = stall_ending_now(188.0);
    a.gap_ms = 188.0;
    a.verdict = verdict;
    a.samples_working = true;
    a.beat_silence_ms = 180.0;
    a.event_silence_ms = verdict == StallVerdict::ALL_CORES_SILENT ? 170.0 : 8.0;
    a.baseline_event_silence_ms = 6.0;
    a.cores.resize(2);
    a.cores[1] = {true, true, 3, 188, 181.0};
    return a;
}

static EtwEventRecord dpc_before(uint64_t end_qpc, double ms_before_end, uint32_t duration_us) {
    EtwEventRecord r{};
    r.category = static_cast<uint16_t>(EventCategory::DPC);
    r.qpc_timestamp = end_qpc - ticks(ms_before_end);
    r.duration_us = duration_us;
    return r;
}

static DiagnosticReport correlate_stall(uint64_t end_qpc, const SystemStallAnalysis* analysis,
                                        const std::vector<EtwEventRecord>& events = {}) {
    TriggerInfo t{};
    t.source = TriggerSource::SYSTEM_STALL;
    t.reason = TriggerReason::SYSTEM_STALL;
    t.duration_ms = 188.0;
    t.trigger_timestamp_qpc = end_qpc;
    CorrelateOptions options;
    options.system_stall = analysis;
    const DriverSymbolResolver resolver;
    return CorrelationEngine(resolver).correlate(events, t, get_qpc_frequency(), options);
}

static DiagnosticReport correlate_stall(const SystemStallAnalysis& a, const std::vector<EtwEventRecord>& events = {}) {
    return correlate_stall(a.stall.end_qpc, &a, events);
}

static Diagnosis find_diagnosis(const DiagnosticReport& r, const std::string& hypothesis) {
    const auto it = std::find_if(r.diagnoses.begin(), r.diagnoses.end(),
                                 [&](const Diagnosis& d) { return d.hypothesis == hypothesis; });
    STUTTO_ASSERT(it != r.diagnoses.end());
    return *it;
}

static void test_diagnosis_all_cores_silent() {
    std::cout << "[TEST] Diagnosis when every core stopped...\n";
    const SystemStallAnalysis a = analysis_with(StallVerdict::ALL_CORES_SILENT);
    const uint64_t end = a.stall.end_qpc;

    DiagnosticReport r = correlate_stall(a);
    STUTTO_ASSERT(r.diagnoses.size() == 1);
    STUTTO_ASSERT(r.diagnoses[0].hypothesis == "system_wide_execution_blackout");
    STUTTO_ASSERT(r.diagnoses[0].summary == kBlackoutSummary);
    STUTTO_ASSERT(r.diagnoses[0].confidence == 0.95);
    STUTTO_ASSERT(r.attribution == AttributionTag::EXTERNAL_CONTENTION);
    STUTTO_ASSERT(r.system_stall && r.system_stall->verdict == StallVerdict::ALL_CORES_SILENT);

    r = correlate_stall(a, {dpc_before(end, 100.0, 4500)});
    STUTTO_ASSERT(r.diagnoses.size() == 2);
    STUTTO_ASSERT(r.diagnoses[0].hypothesis == "system_wide_execution_blackout");
    STUTTO_ASSERT(r.diagnoses[0].rank == 1);
    STUTTO_ASSERT(r.diagnoses[1].hypothesis == "dpc_isr_spike");

    // The highest score another finding can reach is a tie, and the blackout still comes first.
    EtwEventRecord allocation = dpc_before(end, 0.0, 10'000);
    allocation.category = static_cast<uint16_t>(EventCategory::MEM_PHYSICAL_ALLOC);
    allocation.auxiliary_data = 32ULL * 1024 * 1024;
    r = correlate_stall(a, {allocation});
    STUTTO_ASSERT(r.diagnoses.size() == 2);
    STUTTO_ASSERT(r.diagnoses[1].hypothesis == "physical_memory_allocation_latency");
    STUTTO_ASSERT(r.diagnoses[1].confidence == 0.95);
    STUTTO_ASSERT(r.diagnoses[0].hypothesis == "system_wide_execution_blackout");
}

static void check_no_blackout_claim(const SystemStallAnalysis& a, bool pass_analysis, const std::string& summary) {
    const SystemStallAnalysis* analysis = pass_analysis ? &a : nullptr;
    const uint64_t end = a.stall.end_qpc;

    const DiagnosticReport alone = correlate_stall(end, analysis);
    STUTTO_ASSERT(alone.diagnoses.size() == 1);
    STUTTO_ASSERT(alone.diagnoses[0].hypothesis == "system_stall_unexplained");
    STUTTO_ASSERT(alone.diagnoses[0].confidence == 0.30);
    STUTTO_ASSERT(alone.diagnoses[0].summary == summary);
    STUTTO_ASSERT(alone.attribution == AttributionTag::UNKNOWN);
    STUTTO_ASSERT(alone.system_stall.has_value() == pass_analysis);

    const DiagnosticReport with_dpc = correlate_stall(end, analysis, {dpc_before(end, 100.0, 4500)});
    STUTTO_ASSERT(with_dpc.diagnoses.size() == 2);
    STUTTO_ASSERT(with_dpc.diagnoses[0].hypothesis == "system_stall_unexplained");
    STUTTO_ASSERT(with_dpc.diagnoses[0].rank == 1);
    STUTTO_ASSERT(with_dpc.diagnoses[0].confidence == 0.30);
    STUTTO_ASSERT(with_dpc.diagnoses[0].summary == summary);
    STUTTO_ASSERT(with_dpc.diagnoses[1].hypothesis == "dpc_isr_spike");
    STUTTO_ASSERT(with_dpc.diagnoses[1].rank == 2);
    STUTTO_ASSERT(with_dpc.attribution == AttributionTag::UNKNOWN);
    for (const Diagnosis& d : with_dpc.diagnoses) {
        STUTTO_ASSERT(d.hypothesis != "system_wide_execution_blackout");
        STUTTO_ASSERT(d.hypothesis != "unprofiled_hardware_or_smi_stall");
    }
}

static void test_diagnosis_other_verdicts() {
    std::cout << "[TEST] No other verdict claims that every core stopped...\n";
    check_no_blackout_claim(analysis_with(StallVerdict::INTERRUPTS_RUNNING), true, kInterruptsSummary);
    check_no_blackout_claim(analysis_with(StallVerdict::SOME_CORES_SILENT), true,
                            "Some CPU cores stopped responding while others kept running.");
    check_no_blackout_claim(analysis_with(StallVerdict::CORES_ACTIVE), true,
                            "Stuttometer was held up, but every CPU core kept running.");
    check_no_blackout_claim(analysis_with(StallVerdict::INCONCLUSIVE), true, kInconclusiveSummary);
    // Without an analysis nothing is known.
    check_no_blackout_claim(analysis_with(StallVerdict::ALL_CORES_SILENT), false, kInconclusiveSummary);
}

// The report's text about a 188 ms stall with these measurements.
static std::string stall_text(StallVerdict verdict, bool heartbeat_on, double event_silence_ms, double baseline_ms) {
    SystemStallAnalysis a = analysis_with(verdict);
    a.heartbeat_on = heartbeat_on;
    a.event_silence_ms = event_silence_ms;
    a.baseline_event_silence_ms = baseline_ms;
    return correlate_stall(a).diagnoses[0].summary;
}

static void test_held_up_text() {
    std::cout << "[TEST] The text when interrupts kept running...\n";
    const auto text = [](bool heartbeat_on, double event_silence_ms, double baseline_ms) {
        return stall_text(StallVerdict::INTERRUPTS_RUNNING, heartbeat_on, event_silence_ms, baseline_ms);
    };
    for (const double baseline_ms : {0.0, 6.0, 450.0}) {  // changes nothing here
        // Exactly half the stall is not yet a long silence.
        for (const double silence_ms : {8.0, 94.0}) {
            STUTTO_ASSERT(text(true, silence_ms, baseline_ms) ==
                "Programs were held up on every core, but Windows was still handling interrupts. "
                "This points to software or a driver, not a firmware freeze.");
            STUTTO_ASSERT(text(false, silence_ms, baseline_ms) ==
                "Stuttometer was held up, but Windows was still handling interrupts. "
                "The core heartbeat was off, so it is not known whether other programs were held up.");
        }
        STUTTO_ASSERT(text(true, 94.1, baseline_ms) ==
            "Programs were held up on every core. Windows recorded nothing for 94 ms of that time, "
            "so a firmware freeze cannot be ruled out.");
        STUTTO_ASSERT(text(true, 166.6, baseline_ms) ==
            "Programs were held up on every core. Windows recorded nothing for 167 ms of that time, "
            "so a firmware freeze cannot be ruled out.");
        STUTTO_ASSERT(text(false, 166.6, baseline_ms) ==
            "Stuttometer was held up, and Windows recorded nothing for 167 ms of that time, "
            "so a firmware freeze cannot be ruled out. "
            "The core heartbeat was off, so it is not known whether other programs were held up.");
    }
}

static void test_blackout_text() {
    std::cout << "[TEST] The text when every core stopped...\n";
    const auto text = [](bool heartbeat_on, double baseline_ms) {
        return stall_text(StallVerdict::ALL_CORES_SILENT, heartbeat_on, 188.0, baseline_ms);
    };
    // Exactly half the stall is not yet quiet, and 0 means that it was not measured.
    for (const double baseline_ms : {0.0, 6.0, 94.0}) {
        STUTTO_ASSERT(text(true, baseline_ms) == kBlackoutSummary);
        STUTTO_ASSERT(text(false, baseline_ms) ==
                      kBlackoutSummary + " The core heartbeat was off, so this is less certain.");
    }
    for (const double baseline_ms : {94.1, 450.0}) {
        STUTTO_ASSERT(text(true, baseline_ms) ==
                      kBlackoutSummary + " Windows was also quiet before the stall, so this is less certain.");
        STUTTO_ASSERT(text(false, baseline_ms) ==
                      kBlackoutSummary + " The core heartbeat was off, and Windows was also quiet before the stall, "
                                         "so this is less certain.");
    }
}

static void test_partly_silent_text() {
    std::cout << "[TEST] The text when some or all cores missed the limit for stopped...\n";
    for (const auto& [verdict, usual] : {
             std::pair{StallVerdict::SOME_CORES_SILENT, "Some CPU cores stopped responding while others kept running."},
             std::pair{StallVerdict::CORES_ACTIVE, "Stuttometer was held up, but every CPU core kept running."}}) {
        const auto text = [v = verdict](double beat_silence_ms, double event_silence_ms,
                                        const std::vector<double>& core_gaps_ms = {170.0, 181.0}) {
            SystemStallAnalysis a = analysis_with(v);
            a.cores.resize(core_gaps_ms.size());
            for (size_t i = 0; i < core_gaps_ms.size(); ++i) a.cores[i].longest_gap_ms = core_gaps_ms[i];
            a.beat_silence_ms = beat_silence_ms;
            a.event_silence_ms = event_silence_ms;
            return correlate_stall(a).diagnoses[0].summary;
        };
        // For these texts, the shared silence of the beats and the longest gap of every core, judged or not, must be
        // longer than half of the 188 ms stall.
        for (const double event_silence_ms : {8.0, 166.6}) {
            STUTTO_ASSERT(text(8.0, event_silence_ms) == usual);
            STUTTO_ASSERT(text(94.0, event_silence_ms) == usual);
            STUTTO_ASSERT(text(170.0, event_silence_ms, {94.0, 181.0}) == usual);
            STUTTO_ASSERT(text(170.0, event_silence_ms, {}) == usual);
        }
        // Exactly half the stall is not yet a long silence of the events.
        for (const double event_silence_ms : {8.0, 94.0}) {
            STUTTO_ASSERT(text(94.1, event_silence_ms, {94.1, 181.0}) ==
                "Programs were held up on every core for at least part of the stall, "
                "but Windows was still handling interrupts.");
        }
        STUTTO_ASSERT(text(94.1, 94.1, {94.1, 181.0}) ==
            "Every CPU core stopped responding for at least part of the stall. Windows recorded nothing for 94 ms of that "
            "time, so a firmware freeze cannot be ruled out.");
        STUTTO_ASSERT(text(170.0, 166.6) ==
            "Every CPU core stopped responding for at least part of the stall. Windows recorded nothing for 167 ms of that "
            "time, so a firmware freeze cannot be ruled out.");
    }
}

static void test_text_when_the_cores_were_idle() {
    std::cout << "[TEST] The text when the cores had little to do during the stall...\n";
    const std::string idle =
        "Stuttometer could not run, but the CPU seems to have been mostly idle and Windows was still handling interrupts. "
        "Either Stuttometer itself was paused, or Windows woke programs late. This does not look like a firmware freeze.";
    const std::string idle_partly =
        "Stuttometer could not run for at least part of the stall, but the CPU seems to have been mostly idle and "
        "Windows was still handling interrupts.";
    const std::string busy_partly =
        "Programs were held up on every core for at least part of the stall, but Windows was still handling interrupts.";
    const std::string busiest = " Most active program: System (60% of CPU samples).";

    // A stall of 5 s on 12 cores that share the samples evenly. The busiest program is below the limit for one core.
    const auto stall = [](StallVerdict verdict, uint32_t samples) {
        SystemStallAnalysis a = analysis_with(verdict);
        a.gap_ms = 5000.0;
        a.beat_silence_ms = 4990.0;
        a.cores.assign(12, {true, true, 0, 0, 4990.0});
        for (uint32_t i = 0; i < 12; ++i) a.cores[i].samples = samples / 12 + (i < samples % 12 ? 1 : 0);
        a.busiest.resize(1);
        a.busiest[0].pid = 4;
        a.busiest[0].samples = std::min(samples * 6 / 10, 2499u);
        a.busiest[0].share = 0.60;
        return a;
    };
    const auto text = [](const SystemStallAnalysis& a) { return correlate_stall(a).diagnoses[0].summary; };

    // Events were silent for 8 ms, so the full rate is 4992 * 12 = 59,904 samples. Half of it is not idle, and then the
    // busiest program is named.
    for (const uint32_t samples : {0u, 3000u, 29'951u}) {
        STUTTO_ASSERT(text(stall(StallVerdict::INTERRUPTS_RUNNING, samples)) == idle);
        STUTTO_ASSERT(text(stall(StallVerdict::SOME_CORES_SILENT, samples)) == idle_partly);
        STUTTO_ASSERT(text(stall(StallVerdict::CORES_ACTIVE, samples)) == idle_partly);
    }
    for (const uint32_t samples : {29'952u, 29'953u, 59'904u}) {
        STUTTO_ASSERT(text(stall(StallVerdict::INTERRUPTS_RUNNING, samples)) == kInterruptsSummary + busiest);
        STUTTO_ASSERT(text(stall(StallVerdict::SOME_CORES_SILENT, samples)) == busy_partly);
        STUTTO_ASSERT(text(stall(StallVerdict::CORES_ACTIVE, samples)) == busy_partly);
    }

    // One core that was busy for half of the stall is enough for the usual text, whatever the others did.
    for (const auto& [verdict, usual, idle_text] : {
             std::tuple{StallVerdict::INTERRUPTS_RUNNING, kInterruptsSummary + busiest, idle},
             std::tuple{StallVerdict::SOME_CORES_SILENT, busy_partly, idle_partly},
             std::tuple{StallVerdict::CORES_ACTIVE, busy_partly, idle_partly}}) {
        SystemStallAnalysis a = stall(verdict, 0);
        a.cores[3].samples = 2499;
        STUTTO_ASSERT(text(a) == idle_text);
        a.cores[3].samples = 2500;
        STUTTO_ASSERT(text(a) == usual);
        for (size_t i = 0; i < 5; ++i) a.cores[i].samples = 5000;
        STUTTO_ASSERT(text(a) == usual);
    }

    // So is one program that ran for that long on several cores in turn.
    SystemStallAnalysis moving = stall(StallVerdict::INTERRUPTS_RUNNING, 3000);
    moving.busiest[0].samples = 2499;
    STUTTO_ASSERT(text(moving) == idle);
    moving.busiest[0].samples = 2500;
    STUTTO_ASSERT(text(moving) == kInterruptsSummary + busiest);

    // No samples can arrive while Windows records nothing. Here every core was 90% busy for the other 97 ms.
    SystemStallAnalysis part_silent = stall(StallVerdict::CORES_ACTIVE, 12 * 87);
    part_silent.gap_ms = 188.0;
    part_silent.event_silence_ms = 91.0;
    part_silent.beat_silence_ms = 180.0;
    STUTTO_ASSERT(text(part_silent) == busy_partly);
    part_silent.verdict = StallVerdict::INTERRUPTS_RUNNING;
    part_silent.busiest.clear();
    STUTTO_ASSERT(text(part_silent) == kInterruptsSummary);

    // Measured on a real PC while only Stuttometer was suspended.
    SystemStallAnalysis measured = stall(StallVerdict::INTERRUPTS_RUNNING, 0);
    measured.gap_ms = 4962.457;
    measured.event_silence_ms = 5.8187;
    const uint32_t core_samples[] = {240, 111, 84, 59, 525, 627, 449, 565, 67, 57, 240, 202};
    for (size_t i = 0; i < 12; ++i) measured.cores[i].samples = core_samples[i];
    measured.busiest.resize(2);
    measured.busiest[0].samples = 488;
    measured.busiest[0].share = 488.0 / 3226.0;
    measured.busiest[1].pid = 8;
    measured.busiest[1].samples = 403;
    measured.busiest[1].share = 403.0 / 3226.0;
    STUTTO_ASSERT(text(measured) == idle);

    // Without working samples or the heartbeat, nobody knows whether the cores were idle.
    for (const auto& [verdict, usual] : {std::pair{StallVerdict::INTERRUPTS_RUNNING, kInterruptsSummary + busiest},
                                         std::pair{StallVerdict::CORES_ACTIVE, busy_partly}}) {
        SystemStallAnalysis a = stall(verdict, 3000);
        a.samples_working = false;
        STUTTO_ASSERT(text(a) == usual);
    }
    SystemStallAnalysis no_heartbeat = stall(StallVerdict::INTERRUPTS_RUNNING, 3000);
    no_heartbeat.heartbeat_on = false;
    STUTTO_ASSERT(text(no_heartbeat) ==
        "Stuttometer was held up, but Windows was still handling interrupts. "
        "The core heartbeat was off, so it is not known whether other programs were held up." + busiest);

    // Few samples are expected when Windows recorded nothing for most of the stall.
    const std::string silence =
        " Windows recorded nothing for 4000 ms of that time, so a firmware freeze cannot be ruled out.";
    SystemStallAnalysis silent = stall(StallVerdict::INTERRUPTS_RUNNING, 3000);
    silent.event_silence_ms = 4000.0;
    STUTTO_ASSERT(text(silent) == "Programs were held up on every core." + silence);
    silent.verdict = StallVerdict::SOME_CORES_SILENT;
    STUTTO_ASSERT(text(silent) == "Every CPU core stopped responding for at least part of the stall." + silence);

    // Only the text depends on it.
    const DiagnosticReport r = correlate_stall(stall(StallVerdict::INTERRUPTS_RUNNING, 3000));
    STUTTO_ASSERT(r.diagnoses[0].hypothesis == "system_stall_unexplained" && r.diagnoses[0].confidence == 0.30);
    STUTTO_ASSERT(r.system_stall->verdict == StallVerdict::INTERRUPTS_RUNNING);
}

static std::string summary_with_busiest(uint32_t pid, double share, double event_silence_ms = 8.0) {
    SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    a.event_silence_ms = event_silence_ms;
    a.busiest.resize(1);
    a.busiest[0].pid = pid;
    a.busiest[0].share = share;
    return correlate_stall(a).diagnoses[0].summary;
}

static void test_diagnosis_names_busiest_program() {
    std::cout << "[TEST] The summary names the most active program...\n";
    STUTTO_ASSERT(summary_with_busiest(4, 0.60) ==
                  kInterruptsSummary + " Most active program: System (60% of CPU samples).");
    STUTTO_ASSERT(summary_with_busiest(4, 0.25) ==
                  kInterruptsSummary + " Most active program: System (25% of CPU samples).");
    STUTTO_ASSERT(summary_with_busiest(4, 0.24) == kInterruptsSummary);
    // Rounds to 25%, but is below it.
    STUTTO_ASSERT(summary_with_busiest(4, 0.249) == kInterruptsSummary);

    // After a long silence, too few samples are left to name a program. Exactly half the stall is not yet long.
    STUTTO_ASSERT(summary_with_busiest(4, 1.0, 94.0) ==
                  kInterruptsSummary + " Most active program: System (100% of CPU samples).");
    STUTTO_ASSERT(summary_with_busiest(4, 1.0, 166.6) ==
                  "Programs were held up on every core. Windows recorded nothing for 167 ms of that time, "
                  "so a firmware freeze cannot be ruled out.");

    // Another finding does not hide the program.
    SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    a.busiest.resize(1);
    a.busiest[0].pid = 4;
    a.busiest[0].share = 0.60;
    const uint64_t end = a.stall.end_qpc;
    const DiagnosticReport r = correlate_stall(a, {dpc_before(end, 100.0, 4500)});
    STUTTO_ASSERT(r.diagnoses.size() == 2);
    STUTTO_ASSERT(r.diagnoses[1].hypothesis == "dpc_isr_spike");
    STUTTO_ASSERT(r.diagnoses[0].summary ==
                  kInterruptsSummary + " Most active program: System (60% of CPU samples).");
}

static EtwEventRecord on_core(EtwEventRecord r, uint8_t core, EventCategory category) {
    r.cpu_index = core;
    r.category = static_cast<uint16_t>(category);
    return r;
}

static bool order_is(const DiagnosticReport& r, const std::vector<std::string>& hypotheses) {
    if (r.diagnoses.size() != hypotheses.size()) return false;
    for (size_t i = 0; i < hypotheses.size(); ++i) {
        if (r.diagnoses[i].hypothesis != hypotheses[i] || r.diagnoses[i].rank != i + 1) return false;
    }
    return true;
}

static void test_stall_details_come_first() {
    std::cout << "[TEST] The stall details come before findings that may be effects of the stall...\n";
    const SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    const uint64_t end = a.stall.end_qpc;
    const auto check = [&](const SystemStallAnalysis* analysis, const EtwEventRecord& event, const char* finding) {
        const DiagnosticReport r = correlate_stall(end, analysis, {event});
        STUTTO_ASSERT(order_is(r, {"system_stall_unexplained", finding}));
        STUTTO_ASSERT(r.diagnoses[1].confidence > r.diagnoses[0].confidence);
        STUTTO_ASSERT(r.attribution == AttributionTag::UNKNOWN);
        STUTTO_ASSERT(r.attribution_process == "Unknown" && r.attribution_pid == 0);
    };

    // A disk read in progress takes as long as the stall does.
    EtwEventRecord disk_read = dpc_before(end + ticks(1.0), 0.0, 190'000);
    disk_read.category = static_cast<uint16_t>(EventCategory::DISK);
    check(&a, disk_read, "disk_io_stall");

    // A long driver call that ended before the stall.
    check(&a, dpc_before(end, 200.0, 180'000), "dpc_isr_spike");

    // A long driver call inside the stall, but Windows recorded nothing for most of it, or that is not known.
    const EtwEventRecord long_call = dpc_before(end, 2.0, 180'000);
    SystemStallAnalysis silent = a;
    silent.event_silence_ms = 170.0;
    check(&silent, long_call, "dpc_isr_spike");
    check(nullptr, long_call, "dpc_isr_spike");

    // The findings after the details keep their order.
    EtwEventRecord allocation = dpc_before(end, 0.0, 10'000);
    allocation.category = static_cast<uint16_t>(EventCategory::MEM_PHYSICAL_ALLOC);
    allocation.auxiliary_data = 32ULL * 1024 * 1024;
    const EtwEventRecord short_call = dpc_before(end, 100.0, 1500);
    STUTTO_ASSERT(order_is(correlate_stall(a, {short_call, allocation}),
        {"system_stall_unexplained", "physical_memory_allocation_latency", "dpc_isr_spike"}));
    STUTTO_ASSERT(order_is(correlate_stall(a, {long_call, allocation}),
        {"dpc_isr_spike", "system_stall_unexplained", "physical_memory_allocation_latency"}));
}

static void test_driver_call_ranking_limits() {
    std::cout << "[TEST] A driver call comes first from half of the stall...\n";
    SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    const uint64_t end = a.stall.end_qpc;
    const auto call_is_first = [&](double ms_before_end, uint32_t duration_us) {
        const DiagnosticReport r = correlate_stall(a, {dpc_before(end + ticks(6.0), 6.0 + ms_before_end, duration_us)});
        STUTTO_ASSERT(r.diagnoses.size() == 2);
        const bool first = r.diagnoses[0].hypothesis == "dpc_isr_spike";
        STUTTO_ASSERT(r.attribution == (first ? AttributionTag::EXTERNAL_CONTENTION : AttributionTag::UNKNOWN));
        return first;
    };
    STUTTO_ASSERT(call_is_first(2.0, 94'000));
    STUTTO_ASSERT(!call_is_first(2.0, 93'999));
    // Only the time inside the stall counts, at either end of it.
    STUTTO_ASSERT(call_is_first(-6.0, 100'000));
    STUTTO_ASSERT(!call_is_first(-6.0, 99'999));
    STUTTO_ASSERT(call_is_first(94.0, 180'000));
    STUTTO_ASSERT(!call_is_first(95.0, 180'000));

    // Windows may be silent for half of the stall.
    a.event_silence_ms = 94.0;
    STUTTO_ASSERT(call_is_first(2.0, 180'000));
    a.event_silence_ms = 94.1;
    STUTTO_ASSERT(!call_is_first(2.0, 180'000));

    // Nothing comes before a blackout.
    a = analysis_with(StallVerdict::ALL_CORES_SILENT);
    a.stall.end_qpc = end;
    STUTTO_ASSERT(order_is(correlate_stall(a, {dpc_before(end, 2.0, 180'000)}),
                           {"system_wide_execution_blackout", "dpc_isr_spike"}));
}

static void test_longest_driver_call_comes_first() {
    std::cout << "[TEST] The driver call that covers most of the stall comes first, on any core...\n";
    const SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    const uint64_t end = a.stall.end_qpc;
    for (const EventCategory category : {EventCategory::DPC, EventCategory::ISR}) {
        const EtwEventRecord long_call = on_core(dpc_before(end, 2.0, 180'000), 5, category);
        for (const uint32_t short_us : {3000u, 5000u}) {
            const EtwEventRecord short_call = on_core(dpc_before(end, 0.1, short_us), 0, category);
            for (const auto& events : {std::vector{long_call, short_call}, std::vector{short_call, long_call}}) {
                const Diagnosis top = correlate_stall(a, events).diagnoses[0];
                STUTTO_ASSERT(top.hypothesis == "dpc_isr_spike");
                STUTTO_ASSERT(top.evidence.size() == 2);
                STUTTO_ASSERT(top.evidence[0].cpu_core == 5);
                STUTTO_ASSERT(top.evidence[0].duration_us == 180'000);
                STUTTO_ASSERT(top.summary.find("180.00ms on Core 5") != std::string::npos);
                STUTTO_ASSERT(top.factors.core_affinity_match == 0.5);
            }
        }
    }

    // A long call that ended before the stall does not come before a short one inside it.
    const EtwEventRecord earlier = on_core(dpc_before(end, 500.0, 180'000), 5, EventCategory::DPC);
    const EtwEventRecord inside = on_core(dpc_before(end, 100.0, 3000), 3, EventCategory::DPC);
    STUTTO_ASSERT(find_diagnosis(correlate_stall(a, {earlier, inside}), "dpc_isr_spike").evidence[0].cpu_core == 3);
}

static void test_stall_diagnosis_has_no_core() {
    std::cout << "[TEST] A stall favors no core...\n";
    const SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    const uint64_t end = a.stall.end_qpc;

    const auto dpc_on = [&](uint8_t core) {
        const EtwEventRecord call = on_core(dpc_before(end, 50.0, 4500), core, EventCategory::DPC);
        return find_diagnosis(correlate_stall(a, {call}), "dpc_isr_spike");
    };
    STUTTO_ASSERT(dpc_on(0).confidence == dpc_on(5).confidence);
    STUTTO_ASSERT(dpc_on(0).factors.core_affinity_match == 0.5);

    // Two preemptions that score the same: the longer one comes first, not the one on core 0.
    const EtwEventRecord shorter = on_core(dpc_before(end, 10.0, 20'000), 0, EventCategory::CSWITCH);
    const EtwEventRecord longer = on_core(dpc_before(end, 10.0, 100'000), 5, EventCategory::CSWITCH);
    for (const auto& events : {std::vector{shorter, longer}, std::vector{longer, shorter}}) {
        const Diagnosis preemption = find_diagnosis(correlate_stall(a, events), "context_switch_interference");
        STUTTO_ASSERT(preemption.evidence[0].cpu_core == 5);
        STUTTO_ASSERT(preemption.factors.core_affinity_match == 0.4);
    }
}

static void test_stall_json() {
    std::cout << "[TEST] The system_stall section of the JSON report...\n";
    const JsonReporter reporter;
    SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    a.event_silence_ms = 170.0;
    nlohmann::json j = reporter.to_json(correlate_stall(a), false);
    STUTTO_ASSERT(j["schema_version"] == "1.7");
    STUTTO_ASSERT(j["trigger"]["source"] == "SYSTEM_STALL");
    STUTTO_ASSERT(j["trigger"]["reason"] == "SYSTEM_STALL");
    STUTTO_ASSERT(j["trigger"]["duration_ms"] == 188.0);

    const nlohmann::json expected = {
        {"gap_ms", 188.0},
        {"start_qpc", a.stall.start_qpc},
        {"end_qpc", a.stall.end_qpc},
        {"verdict", "interrupts_running"},
        {"reason", "none"},
        {"heartbeat_on", true},
        {"samples_working", true},
        {"beat_silence_ms", 180.0},
        {"event_silence_ms", 170.0},
        {"baseline_event_silence_ms", 6.0},
        {"cores", {
            {{"core", 0}, {"judged", false}, {"stopped", false}, {"beats", 0}, {"samples", 0}, {"longest_gap_ms", 0.0}},
            {{"core", 1}, {"judged", true}, {"stopped", true}, {"beats", 3}, {"samples", 188}, {"longest_gap_ms", 181.0}}
        }},
        {"busiest", nlohmann::json::array()}
    };
    STUTTO_ASSERT(j["system_stall"] == expected);

    // Silences that were not measured are null, not zero.
    a.heartbeat_on = false;
    j = reporter.to_json(correlate_stall(a), false)["system_stall"];
    STUTTO_ASSERT(j["beat_silence_ms"].is_null() && j["event_silence_ms"] == 170.0);
    a.heartbeat_on = true;
    a.cores[1].judged = false;
    j = reporter.to_json(correlate_stall(a), false)["system_stall"];
    STUTTO_ASSERT(j["beat_silence_ms"].is_null());

    a = analysis_with(StallVerdict::INCONCLUSIVE);
    for (const StallReason reason : {StallReason::KERNEL_TRACE_OFF, StallReason::EVENTS_LATE, StallReason::EVENTS_LOST}) {
        a.reason = reason;
        j = reporter.to_json(correlate_stall(a), false)["system_stall"];
        const bool unmeasured = reason != StallReason::EVENTS_LOST;
        STUTTO_ASSERT(j["reason"] == std::string(to_string(reason)));
        STUTTO_ASSERT(j["event_silence_ms"].is_null() == unmeasured);
        STUTTO_ASSERT(j["baseline_event_silence_ms"].is_null() == unmeasured);
        STUTTO_ASSERT(j["beat_silence_ms"] == 180.0);
    }

    // Other triggers have no such section, even when handed an analysis.
    TriggerInfo audio{};
    audio.source = TriggerSource::AUDIO_GLITCH;
    audio.trigger_timestamp_qpc = a.stall.end_qpc;
    CorrelateOptions options;
    options.system_stall = &a;
    const DriverSymbolResolver resolver;
    const DiagnosticReport r = CorrelationEngine(resolver).correlate({}, audio, get_qpc_frequency(), options);
    STUTTO_ASSERT(!reporter.to_json(r, false).contains("system_stall"));
}

static bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

static void test_stall_redaction() {
    std::cout << "[TEST] Busiest programs and redaction...\n";
    const uint32_t own_pid = GetCurrentProcessId();
    const std::string own_name = get_process_name_by_pid(own_pid);
    STUTTO_ASSERT(contains(own_name, ".exe"));
    const uint32_t gone_pid = 0x7FFFFFF0;  // no such process
    const std::string gone_name = "PID_" + std::to_string(gone_pid);

    SystemStallAnalysis a = analysis_with(StallVerdict::INTERRUPTS_RUNNING);
    a.busiest.resize(2);
    a.busiest[0].pid = own_pid;
    a.busiest[0].samples = 60;
    a.busiest[0].share = 0.60;
    a.busiest[1].pid = gone_pid;
    a.busiest[1].samples = 25;
    a.busiest[1].share = 0.25;
    const DiagnosticReport r = correlate_stall(a);
    STUTTO_ASSERT(contains(r.diagnoses[0].summary, "Most active program: " + own_name + " (60% of CPU samples)."));

    const JsonReporter reporter;
    nlohmann::json busiest = reporter.to_json(r, false)["system_stall"]["busiest"];
    STUTTO_ASSERT(busiest.size() == 2);
    STUTTO_ASSERT(busiest[0]["pid"] == own_pid);
    STUTTO_ASSERT(busiest[0]["process"] == own_name);
    STUTTO_ASSERT(busiest[0]["samples"] == 60);
    STUTTO_ASSERT(std::abs(busiest[0]["share_pct"].get<double>() - 60.0) < 1e-9);
    STUTTO_ASSERT(busiest[1]["process"] == gone_name);

    // JSON keeps program names, as it does in the evidence list, and remaps every pid.
    IdRemapper remapper;
    busiest = reporter.to_json(r, true, &remapper)["system_stall"]["busiest"];
    STUTTO_ASSERT(busiest[0]["pid"] == remapper.map_id(own_pid));
    STUTTO_ASSERT(busiest[0]["process"] == own_name);
    STUTTO_ASSERT(busiest[1]["pid"] == remapper.map_id(gone_pid));
    STUTTO_ASSERT(busiest[1]["pid"] != gone_pid);
    STUTTO_ASSERT(busiest[1]["process"] == "PID_" + std::to_string(remapper.map_id(gone_pid)));

    // The console and the GUI hide the name too.
    const std::string redacted = redact_diagnosis_summary(r, r.diagnoses[0], collect_report_ids(r));
    STUTTO_ASSERT(redacted == kInterruptsSummary + " Most active program: Process_REDACTED (60% of CPU samples).");
    std::ostringstream console;
    reporter.print_console_summary(r, console, true);
    STUTTO_ASSERT(!contains(console.str(), own_name));
    STUTTO_ASSERT(contains(console.str(), "Process_REDACTED (60% of CPU samples)"));
}

static void test_monitor_with_heartbeat() {
    std::cout << "[TEST] Stall monitor with the heartbeat on...\n";
    const uint64_t before = get_current_qpc();
    SystemStallMonitor monitor(get_qpc_frequency(), true);
    STUTTO_ASSERT(monitor.heartbeat_on());
    STUTTO_ASSERT(monitor.start_qpc() == 0);
    monitor.start();
    const uint64_t start = monitor.start_qpc();
    STUTTO_ASSERT(start >= before && start <= get_current_qpc());
    Sleep(1500);

    // Read while the threads run.
    const std::vector<CoreBeats> cores = monitor.beats_since(0);
    const uint64_t after = get_current_qpc();
    STUTTO_ASSERT(cores.size() == GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    for (const CoreBeats& core : cores) {
        STUTTO_ASSERT(core.pinned);
        STUTTO_ASSERT(core.beats.size() >= 32);
        STUTTO_ASSERT(std::is_sorted(core.beats.begin(), core.beats.end()));
        STUTTO_ASSERT(core.beats.front() >= start && core.beats.back() <= after);
    }

    // The beats stay readable after stop(), and the start time is respected.
    monitor.stop();
    const uint64_t from = cores[0].beats[16];
    const std::vector<CoreBeats> later = monitor.beats_since(from);
    STUTTO_ASSERT(later.size() == cores.size());
    STUTTO_ASSERT(later[0].beats.front() == from);
    for (const CoreBeats& core : later) {
        STUTTO_ASSERT(!core.beats.empty() && core.beats.front() >= from);
    }
}

static void test_monitor_without_heartbeat() {
    std::cout << "[TEST] Stall monitor with the heartbeat off...\n";
    SystemStallMonitor monitor(get_qpc_frequency(), false);
    STUTTO_ASSERT(!monitor.heartbeat_on());
    monitor.start();
    STUTTO_ASSERT(monitor.start_qpc() != 0);
    Sleep(100);
    STUTTO_ASSERT(monitor.beats_since(0).empty());
}

static void test_monitor_stop_is_always_safe() {
    std::cout << "[TEST] Stopping the stall monitor twice, or without a start...\n";
    { SystemStallMonitor never_started(get_qpc_frequency(), true); }

    SystemStallMonitor stopped_first(get_qpc_frequency(), true);
    stopped_first.stop();
    stopped_first.stop();
    STUTTO_ASSERT(stopped_first.beats_since(0).empty());

    SystemStallMonitor monitor(get_qpc_frequency(), true);
    monitor.start();
    monitor.stop();
    monitor.stop();
}

static void test_offer_next_stall() {
    std::cout << "[TEST] Queued stalls are offered one at a time...\n";
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    SystemStallQueue queue;
    STUTTO_ASSERT(!session_helpers::offer_next_stall(queue, engine));  // empty: nothing to take
    STUTTO_ASSERT(engine.current_state() == TriggerState::ARMED);

    const SystemStall first = stall_ending_now(188.0);
    const SystemStall second{first.end_qpc + ticks(10.0), first.end_qpc + ticks(70.0)};
    STUTTO_ASSERT(queue.push(first) && queue.push(second));

    // One call takes only the first, and the second waits while the engine is busy.
    STUTTO_ASSERT(session_helpers::offer_next_stall(queue, engine));
    STUTTO_ASSERT(queue.peek()->end_qpc == second.end_qpc);
    STUTTO_ASSERT(!session_helpers::offer_next_stall(queue, engine));
    STUTTO_ASSERT(queue.peek()->end_qpc == second.end_qpc);
    STUTTO_ASSERT(poll_report(engine).trigger.trigger_timestamp_qpc == first.end_qpc);

    engine.on_report_completed(get_current_qpc(), /*skip_cooldown=*/true);
    session_helpers::offer_next_stall(queue, engine);
    STUTTO_ASSERT(!queue.peek());
    STUTTO_ASSERT(poll_report(engine).trigger.trigger_timestamp_qpc == second.end_qpc);

    // The engine never takes an empty stall, so it must not block the one behind it.
    engine.on_report_completed(get_current_qpc(), /*skip_cooldown=*/true);
    STUTTO_ASSERT(queue.push({first.end_qpc, first.end_qpc}) && queue.push(first));
    STUTTO_ASSERT(!session_helpers::offer_next_stall(queue, engine));
    STUTTO_ASSERT(session_helpers::offer_next_stall(queue, engine));
    STUTTO_ASSERT(!queue.peek());
    STUTTO_ASSERT(engine.current_state() == TriggerState::COLLECTING_POST);
}

static void test_stall_detector_warning() {
    std::cout << "[TEST] The warning when the detector could not start...\n";
    const std::string usual =
        "[STALL] Warning: The system stall detector could not start. System stalls will not be reported.";
    STUTTO_ASSERT(session_helpers::stall_detector_warning(false) == usual + "\n");
    STUTTO_ASSERT(session_helpers::stall_detector_warning(true) ==
                  usual + " All other reports are back on, although only system stalls were asked for.\n");
}

static void test_stall_watch_poll() {
    std::cout << "[TEST] A waiting stall is taken as soon as the cooldown ends...\n";
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    EtwSessionManager mgr;
    session_helpers::StallWatch watch(mgr, get_qpc_frequency(), false);
    STUTTO_ASSERT(watch.started());
    watch.stop();
    const auto poll = [&](uint64_t now_qpc) {
        Polled p;
        return std::pair{watch.poll(engine, now_qpc, p.trigger, p.from_qpc, p.to_qpc), p};
    };

    // An audio glitch wins the engine, and two stalls wait.
    const SystemStall first = stall_ending_now(188.0);
    const SystemStall second{first.end_qpc + ticks(10.0), first.end_qpc + ticks(70.0)};
    STUTTO_ASSERT(engine.on_audio_glitch(0, 0, 1, first.end_qpc));
    watch.queue_stall_for_test(first);
    watch.queue_stall_for_test(second);
    STUTTO_ASSERT(!poll(get_current_qpc()).first);
    auto [ready, report] = poll(get_current_qpc() + ticks(1001.0));
    STUTTO_ASSERT(ready && report.trigger.source == TriggerSource::AUDIO_GLITCH);

    // The poll that ends the cooldown also hands over the first stall, so nothing else can come between them.
    const uint64_t done = get_current_qpc();
    engine.on_report_completed(done);
    STUTTO_ASSERT(!poll(done).first);
    STUTTO_ASSERT(engine.current_state() == TriggerState::COOLDOWN);
    STUTTO_ASSERT(!poll(done + ticks(1001.0)).first);
    STUTTO_ASSERT(engine.current_state() == TriggerState::COLLECTING_POST);

    // Each stall is reported once.
    for (const SystemStall& expected : {first, second}) {
        std::tie(ready, report) = poll(get_current_qpc() + ticks(1001.0));
        STUTTO_ASSERT(ready && report.trigger.trigger_timestamp_qpc == expected.end_qpc);
        const uint64_t now = get_current_qpc();
        engine.on_report_completed(now);
        STUTTO_ASSERT(!poll(now + ticks(1001.0)).first);
    }
    STUTTO_ASSERT(engine.current_state() == TriggerState::ARMED);
    STUTTO_ASSERT(!poll(get_current_qpc()).first);
}

static void test_stall_settings_in_session_file() {
    std::cout << "[TEST] A session file says whether stalls and the heartbeat were on...\n";
    const auto settings = [](const char* tier, bool stall, bool heartbeat, bool only_stalls) {
        nlohmann::json snapshot = {{"provider_tier", tier}};
        session_helpers::add_stall_settings(snapshot, tier, stall, heartbeat, only_stalls);
        return snapshot;
    };
    const auto expected = [](const char* tier, bool stall, bool heartbeat, bool only_stalls) {
        return nlohmann::json{{"provider_tier", tier},
                              {"enable_system_stall", stall},
                              {"enable_core_heartbeat", heartbeat},
                              {"only_system_stalls", only_stalls}};
    };
    STUTTO_ASSERT(settings("standard", true, true, false) == expected("standard", true, true, false));
    STUTTO_ASSERT(settings("full", true, true, true) == expected("full", true, true, true));
    STUTTO_ASSERT(settings("standard", true, false, true) == expected("standard", true, false, true));
    // The other two do nothing without stall detection, and the heartbeat nothing without CPU samples.
    STUTTO_ASSERT(settings("standard", false, true, true) == expected("standard", false, false, false));
    STUTTO_ASSERT(settings("minimal", true, true, true) == expected("minimal", true, false, true));
    STUTTO_ASSERT(settings("minimal", false, false, false) == expected("minimal", false, false, false));
}

static void test_ignored_pause_is_noted() {
    std::cout << "[TEST] A pause over 5 seconds is logged and noted in the session file...\n";
    const std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("stutto_ignored_pause_" + std::to_string(get_current_qpc()) + ".jsonl");
    EtwSessionManager mgr;
    session_helpers::StallWatch watch(mgr, get_qpc_frequency(), false);
    watch.stop();
    SessionBundleWriter bundle;
    std::atomic<bool> write_failed{false};
    std::ostringstream log;
    std::streambuf* const old_log = std::cerr.rdbuf(log.rdbuf());

    // Without a session file there is only the log line.
    const uint64_t length = ticks(8000.0);
    const auto before = std::chrono::system_clock::now();
    const uint64_t end = get_current_qpc();
    watch.queue_ignored_pause_for_test({end - length, end});
    {
        session_helpers::AsyncReportWriter writer;
        session_helpers::note_ignored_pauses(watch, bundle, writer, write_failed);
    }
    const std::string first_log = log.str();
    log.str("");

    // With one, every waiting pause is written, each once.
    const bool opened = bundle.open(path, nlohmann::json::object(), /*redact=*/true);
    watch.queue_ignored_pause_for_test({end - length, end});
    watch.queue_ignored_pause_for_test({end - 2 * length, end});
    {
        session_helpers::AsyncReportWriter writer;
        session_helpers::note_ignored_pauses(watch, bundle, writer, write_failed);
        session_helpers::note_ignored_pauses(watch, bundle, writer, write_failed);
    }
    const std::string second_log = log.str();
    std::cerr.rdbuf(old_log);
    const auto after = std::chrono::system_clock::now();

    std::vector<nlohmann::json> lines;  // read before the file is closed
    {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) lines.push_back(nlohmann::json::parse(line));
    }
    bundle.close();
    std::error_code ec;
    std::filesystem::remove(path, ec);

    STUTTO_ASSERT(opened && !write_failed);
    STUTTO_ASSERT(first_log.starts_with("[STALL] ") && std::count(first_log.begin(), first_log.end(), '\n') == 1);
    STUTTO_ASSERT(first_log.find("8000.0 ms") != std::string::npos);
    STUTTO_ASSERT(std::count(second_log.begin(), second_log.end(), '\n') == 2);
    STUTTO_ASSERT(lines.size() == 3);
    STUTTO_ASSERT(lines[0]["type"] == "header");
    for (const int n : {1, 2}) {
        const nlohmann::json& line = lines[static_cast<size_t>(n)];
        STUTTO_ASSERT(line["type"] == "ignored_pause");
        STUTTO_ASSERT(std::abs(line["duration_ms"].get<double>() - n * 8000.0) < 0.01);
        // The pause began n * 8 s before it was queued. The margin covers the steps of the system clock.
        const auto start = before - std::chrono::seconds(8 * n);
        const auto margin = std::chrono::milliseconds(100);
        const std::string time = line["time_utc"];
        STUTTO_ASSERT(time >= format_utc_ms(start - margin));
        STUTTO_ASSERT(time <= format_utc_ms(start + (after - before) + margin));
    }
}

static TriggerInfo stall_trigger(uint64_t end_qpc, double duration_ms) {
    TriggerInfo t{};
    t.source = TriggerSource::SYSTEM_STALL;
    t.reason = TriggerReason::SYSTEM_STALL;
    t.duration_ms = duration_ms;
    t.trigger_timestamp_qpc = end_qpc;
    return t;
}

static void test_analyze_captured_stall() {
    std::cout << "[TEST] A captured stall is rebuilt from its trigger...\n";
    const uint64_t freq = get_qpc_frequency();
    const uint64_t end = get_current_qpc();
    const SystemStallMonitor idle(freq, true);
    const std::vector<EtwEventRecord> events{dpc_before(end - ticks(5.0), 0.0, 10), dpc_before(end + ticks(5.0), 0.0, 10)};

    for (const double gap_ms : {50.0, 188.0437, 5000.0}) {
        const uint64_t start = end - ticks(gap_ms);
        const double exact_ms = qpc_delta_to_ms(end - start, freq);
        const SystemStallAnalysis a = session_helpers::analyze_captured_stall(
            stall_trigger(end, exact_ms), start - ticks(1000.0), freq, idle, true, true, {}, 0, events);
        STUTTO_ASSERT(a.stall.end_qpc == end);
        STUTTO_ASSERT(std::abs(static_cast<int64_t>(a.stall.start_qpc - start)) <= static_cast<int64_t>(freq / 1'000'000));
        STUTTO_ASSERT(a.heartbeat_on);
        STUTTO_ASSERT(a.reason == StallReason::TOO_FEW_CORES);  // the evidence is complete, but no core has a beat
    }

    // Each kind of missing evidence is passed on.
    const TriggerInfo t = stall_trigger(end, 188.0);
    const uint64_t from = end - ticks(1188.0);
    const auto reason = [&](const SystemStallMonitor& monitor, bool kernel_on, bool complete, LossCounts lost, uint64_t drops) {
        return session_helpers::analyze_captured_stall(t, from, freq, monitor, kernel_on, complete, lost, drops, events).reason;
    };
    STUTTO_ASSERT(reason(idle, true, true, {1, 0}, 0) == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(reason(idle, true, true, {0, 1}, 0) == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(reason(idle, true, true, {}, 1) == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(reason(idle, false, true, {}, 0) == StallReason::KERNEL_TRACE_OFF);
    STUTTO_ASSERT(reason(idle, true, false, {}, 0) == StallReason::EVENTS_LATE);

    // A monitor that started during the second before the stall has no full baseline.
    SystemStallMonitor late(freq, false);
    late.start();
    STUTTO_ASSERT(reason(late, true, true, {}, 0) == StallReason::WINDOW_CUT_SHORT);
}

static void test_sampled_profile_event() {
    std::cout << "[TEST] A CPU sample belongs to the sampled thread...\n";
    FlightRecorder recorder(1024);
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    EtwSessionManager mgr(recorder, engine);
    mgr.set_running_for_test(true);

    constexpr uint8_t SAMPLED_PROFILE = 46;
    uint64_t qpc = 1000;
    const auto send = [&](const GUID& provider, uint8_t opcode, const void* data, size_t size) {
        EVENT_RECORD ev{};
        ev.EventHeader.ProviderId = provider;
        ev.EventHeader.EventDescriptor.Opcode = opcode;
        ev.EventHeader.TimeStamp.QuadPart = static_cast<LONGLONG>(++qpc);
        ev.EventHeader.ProcessId = 4;
        ev.EventHeader.ThreadId = 99;
        ev.UserData = const_cast<void*>(data);
        ev.UserDataLength = static_cast<USHORT>(size);
        ev.UserContext = &mgr;
        EtwSessionManager::on_event_record(&ev);
    };
    struct Sample { uint64_t address; uint32_t tid; uint32_t count; };
    const Sample known{0x1111, 8484, 1};
    const Sample idle{0x2222, 0, 1};
    const Sample unknown{0x3333, 7777, 1};
    const uint32_t thread_start[2] = {4242, 8484};
    const uint64_t dpc[2] = {900, 0x4444};

    send(THREAD_GUID, KERNEL_OPCODE_THREAD_START, thread_start, sizeof(thread_start));
    {
        const test::ScopedNoAllocGuard guard;
        send(PERFINFO_MOF_GUID, SAMPLED_PROFILE, &known, sizeof(known));
        send(PERFINFO_MOF_GUID, SAMPLED_PROFILE, &idle, sizeof(idle));
        send(PERFINFO_MOF_GUID, SAMPLED_PROFILE, &unknown, sizeof(unknown));
        STUTTO_ASSERT(!guard.detected());
    }
    send(PERFINFO_MOF_GUID, SAMPLED_PROFILE, &known, 7);  // too short: dropped
    send(PERFINFO_MOF_GUID, KERNEL_OPCODE_DPC, dpc, sizeof(dpc));

    const std::vector<EtwEventRecord> records = recorder.snapshot(1, qpc);
    STUTTO_ASSERT(records.size() == 4);
    const auto is = [&](size_t i, EventCategory category, uint32_t pid, uint32_t tid, uint64_t address) {
        const EtwEventRecord& r = records[i];
        return r.category == static_cast<uint16_t>(category) && r.pid == pid && r.tid == tid &&
               r.payload.routine_addr == address && r.auxiliary_data == address;
    };
    STUTTO_ASSERT(is(0, EventCategory::PROFILE, 4242, 8484, 0x1111));
    STUTTO_ASSERT(is(1, EventCategory::PROFILE, 0, 0, 0x2222));
    STUTTO_ASSERT(is(2, EventCategory::PROFILE, 0, 7777, 0x3333));
    STUTTO_ASSERT(is(3, EventCategory::DPC, 4, 99, 0x4444));  // other events keep the ids of their header
    mgr.set_running_for_test(false);
}

static void test_samples_follow_the_heartbeat() {
    std::cout << "[TEST] CPU samples are on with the heartbeat, except in the minimal tier...\n";
    using session_helpers::make_etw_config;
    STUTTO_ASSERT(make_etw_config("standard", true, true).enable_kernel_profile);
    STUTTO_ASSERT(make_etw_config("full", true, true).enable_kernel_profile);
    STUTTO_ASSERT(!make_etw_config("minimal", true, true).enable_kernel_profile);
    STUTTO_ASSERT(!make_etw_config("full", true, false).enable_kernel_profile);
}

static void test_snapshot_waits_for_kernel_events() {
    std::cout << "[TEST] A snapshot says whether the kernel events were all in...\n";
    FlightRecorder recorder(1024);
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    EtwSessionManager mgr;
    mgr.bind_capture_for_test(&recorder, &engine, /*capturing=*/false, true, true);  // false: nothing to flush
    const auto processed = [&](uint64_t user_qpc, uint64_t kernel_qpc) {
        mgr.set_session_handles_for_test(0x101, 0x202, user_qpc, kernel_qpc);
    };
    std::vector<EtwEventRecord> events;
    uint64_t drops = 0;
    const auto complete = [&](auto... limit) {
        return session_helpers::capture_trigger_snapshot(mgr, recorder, 1, 5000, events, drops, limit...);
    };

    processed(5000, 5000);
    STUTTO_ASSERT(complete());
    processed(4999, 5000);  // only the kernel events count
    STUTTO_ASSERT(complete());
    processed(5000, 4999);
    STUTTO_ASSERT(!complete());

    // Events that arrive during a longer wait.
    std::thread consumer([&] {
        Sleep(200);
        processed(5000, 5000);
    });
    STUTTO_ASSERT(complete(5000u));
    consumer.join();

    mgr.set_session_handles_for_test(0, 0, 0, 0);
    mgr.bind_capture_for_test(nullptr, nullptr, false);
}

static void test_stall_watch_loss_figures() {
    std::cout << "[TEST] A stall report counts only the losses around the stall...\n";
    EtwSessionManager mgr;
    session_helpers::StallWatch watch(mgr, get_qpc_frequency(), true);
    watch.stop();
    const uint64_t end = get_current_qpc();
    const auto analyze = [&](ProviderContext& ctx) {
        return watch.analyze(stall_trigger(end, 188.0), end - ticks(1188.0), {true, false}, {}, ctx);
    };

    // Lost since the watch began: part of the stall, whatever the previous report said.
    ProviderContext ctx;
    ctx.etw_events_lost = 5;
    ctx.etw_buffers_lost = 2;
    STUTTO_ASSERT(analyze(ctx).reason == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(ctx.etw_events_lost_delta == 5 && ctx.etw_buffers_lost_delta == 2);

    // Nothing lost since then, though the previous report is from before an earlier loss.
    ctx = {};
    ctx.etw_events_lost_delta = 7;
    ctx.etw_buffers_lost_delta = 7;
    STUTTO_ASSERT(analyze(ctx).reason != StallReason::EVENTS_LOST);
    STUTTO_ASSERT(ctx.etw_events_lost_delta == 0 && ctx.etw_buffers_lost_delta == 0);

    // Buffers that never reached us count for the stall, but not in the total that every report shows.
    EVENT_TRACE_PROPERTIES props{};
    props.RealTimeBuffersLost = 3;
    mgr.count_losses_for_test(props, /*kernel=*/true);
    ctx = {};
    STUTTO_ASSERT(analyze(ctx).reason == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(ctx.etw_buffers_lost_delta == 3 && ctx.etw_buffers_lost == 0);
}

static void test_stall_analyzed_late() {
    std::cout << "[TEST] A stall analyzed late is judged only if its losses are still known...\n";
    const auto reason = [](double late_ms, uint32_t lost_in_stall) {
        EtwSessionManager mgr;
        session_helpers::StallWatch watch(mgr, get_qpc_frequency(), true);
        watch.stop();
        // A 2 s stall in a capture that samples its losses every 2 s. One sample falls on the window start.
        const uint64_t from = get_current_qpc() + ticks(500'000.0);
        const uint64_t end = from + ticks(3000.0);
        for (uint64_t qpc = from - ticks(300'000.0); qpc <= end + ticks(late_ms); qpc += ticks(2000.0)) {
            watch.record_loss_for_test(qpc, {qpc >= end ? lost_in_stall : 0, 0});
        }
        ProviderContext ctx;
        ctx.etw_events_lost = lost_in_stall;
        return watch.analyze(stall_trigger(end, 2000.0), from, {true, false}, {}, ctx).reason;
    };
    STUTTO_ASSERT(reason(252'000.0, 0) != StallReason::EVENTS_LOST);
    STUTTO_ASSERT(reason(252'000.0, 500) == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(reason(264'000.0, 0) == StallReason::EVENTS_LOST);
    STUTTO_ASSERT(reason(264'000.0, 500) == StallReason::EVENTS_LOST);
}

static void test_stall_capture_notices_missing_events() {
    std::cout << "[TEST] Events missing from the snapshot make a stall inconclusive...\n";
    EtwSessionManager mgr;
    session_helpers::StallWatch watch(mgr, get_qpc_frequency(), true);
    watch.stop();
    const uint64_t end = get_current_qpc();
    const uint64_t from = end - ticks(3500.0);  // a stall of 2.5 s and the second before it
    const uint64_t to = end + ticks(1000.0);

    // Fills a ring of 1,024 slots with `count` events. The oldest one it keeps is at `oldest_kept`.
    const auto events_lost = [&](uint64_t oldest_kept, size_t count) {
        FlightRecorder recorder(1024);
        for (size_t i = 0; i < count; ++i) {
            EtwEventRecord rec{};
            rec.qpc_timestamp = oldest_kept + 1024 + i - std::max<size_t>(count, 1024);
            recorder.push(rec);
        }
        mgr.bind_capture_for_test(&recorder, nullptr, /*capturing=*/false);
        mgr.set_session_handles_for_test(0x7FFF, 0, to, to);  // every event is in, so there is no wait
        std::vector<EtwEventRecord> events;
        uint64_t drops = 0;
        const session_helpers::StallEvidence evidence = watch.capture(recorder, from, to, events, drops);
        STUTTO_ASSERT(drops == 0);  // the snapshot alone does not notice
        ProviderContext ctx;
        const StallReason reason = watch.analyze(stall_trigger(end, 2500.0), from, evidence, events, ctx).reason;
        STUTTO_ASSERT((reason == StallReason::EVENTS_LOST) == evidence.events_lost);
        return evidence.events_lost;
    };
    STUTTO_ASSERT(events_lost(end + ticks(1.0), 3000));
    STUTTO_ASSERT(events_lost(from + 1, 3000));
    STUTTO_ASSERT(!events_lost(from, 3000));
    STUTTO_ASSERT(!events_lost(from + ticks(500.0), 1024));  // full, never wrapped

    // A failed loss query: the counts may be out of date.
    FlightRecorder recorder(1024);
    TriggerEngine engine(TriggerConfig{}, get_qpc_frequency());
    std::vector<EtwEventRecord> events;
    uint64_t drops = 0;
    mgr.bind_capture_for_test(&recorder, &engine, /*capturing=*/true, /*user_prov_active=*/false, /*kernel_prov_active=*/true);
    mgr.set_session_handles_for_test(0, 0x7FFF, to, to);  // Windows knows no such session
    STUTTO_ASSERT(watch.capture(recorder, from, to, events, drops).events_lost);
    mgr.set_session_handles_for_test(0, 0, 0, 0);
    mgr.bind_capture_for_test(nullptr, nullptr, false);
}
// Loads a settings file the way the GUI does.
static GuiConfig load_gui_settings(const nlohmann::json& j) {
    GuiConfig out;
    uint32_t vk = 0, mods = 0;
    bool sound = false;
    std::string process;
    deserialize_gui_settings_from_json(j, out, vk, mods, sound, process);
    return out;
}

// Parses the CLI arguments, after --config if file_content is not empty.
static CliConfig parse_cli(const std::string& file_content, std::vector<const char*> flags) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("stutto_stall_config_" + std::to_string(get_current_qpc()) + ".json");
    const std::string file = path.string();
    std::vector<const char*> argv{"stuttometer.exe"};
    if (!file_content.empty()) {
        std::ofstream(path) << file_content;
        argv.insert(argv.end(), {"-c", file.c_str()});
    }
    argv.insert(argv.end(), flags.begin(), flags.end());
    CliConfig config;
    std::ostringstream out, err;
    const CliParseResult result =
        parse_cli_args(static_cast<int>(argv.size()), argv.data(), config, out, err);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    STUTTO_ASSERT(result == CliParseResult::OK);
    return config;
}

static void test_stall_switches_in_gui_settings() {
    std::cout << "[TEST] The stall switches have the right defaults and are saved in the settings file...\n";
    STUTTO_ASSERT(GuiConfig{}.enable_system_stall && GuiConfig{}.enable_core_heartbeat);
    STUTTO_ASSERT(!GuiConfig{}.only_system_stalls);
    const GuiConfig without_keys = load_gui_settings(nlohmann::json::object());
    STUTTO_ASSERT(without_keys.enable_system_stall && without_keys.enable_core_heartbeat);
    STUTTO_ASSERT(!without_keys.only_system_stalls);
    STUTTO_ASSERT(!load_gui_settings(nlohmann::json::parse(R"({"only_system_stalls": 1})")).only_system_stalls);  // not a boolean

    for (const bool stall : {false, true}) {
        GuiConfig config;
        config.enable_system_stall = stall;
        config.enable_core_heartbeat = !stall;
        config.only_system_stalls = !stall;  // kept as chosen, though it has no effect without detection
        const nlohmann::json j = serialize_gui_settings_to_json(config, 0x70, 0, true);
        STUTTO_ASSERT(j["enable_system_stall"] == stall);
        STUTTO_ASSERT(j["enable_core_heartbeat"] == !stall);
        STUTTO_ASSERT(j["only_system_stalls"] == !stall);
        const GuiConfig loaded = load_gui_settings(j);
        STUTTO_ASSERT(loaded.enable_system_stall == stall);
        STUTTO_ASSERT(loaded.enable_core_heartbeat == !stall);
        STUTTO_ASSERT(loaded.only_system_stalls == !stall);
    }
}

static void test_stall_switches_on_the_command_line() {
    std::cout << "[TEST] The stall switches work as flags and file settings, and a flag wins...\n";
    const auto is = [](const CliConfig& c, bool stall, bool heartbeat) {
        return c.enable_system_stall == stall && c.enable_core_heartbeat == heartbeat;
    };
    STUTTO_ASSERT(is(CliConfig{}, true, true));
    STUTTO_ASSERT(is(parse_cli("", {}), true, true));
    STUTTO_ASSERT(is(parse_cli("{}", {}), true, true));
    STUTTO_ASSERT(is(parse_cli("", {"--no-system-stall"}), false, true));
    STUTTO_ASSERT(is(parse_cli("", {"--no-core-heartbeat"}), true, false));

    const std::string off = R"({"enable_system_stall": false, "enable_core_heartbeat": false})";
    const std::string on = R"({"enable_system_stall": true, "enable_core_heartbeat": true})";
    STUTTO_ASSERT(is(parse_cli(off, {}), false, false));
    STUTTO_ASSERT(is(parse_cli(off, {"--system-stall"}), true, false));
    STUTTO_ASSERT(is(parse_cli(off, {"--core-heartbeat"}), false, true));
    STUTTO_ASSERT(is(parse_cli(on, {"--no-system-stall"}), false, true));
    STUTTO_ASSERT(is(parse_cli(on, {"--no-core-heartbeat"}), true, false));
}

static void test_only_system_stalls_on_the_command_line() {
    std::cout << "[TEST] Reporting only stalls works as a flag and a file setting, and the flag wins...\n";
    const std::string off = R"({"only_system_stalls": false})";
    const std::string on = R"({"only_system_stalls": true})";
    STUTTO_ASSERT(!CliConfig{}.only_system_stalls);
    STUTTO_ASSERT(!parse_cli("", {}).only_system_stalls);
    STUTTO_ASSERT(!parse_cli("{}", {}).only_system_stalls);
    STUTTO_ASSERT(parse_cli("", {"--only-system-stalls"}).only_system_stalls);
    STUTTO_ASSERT(!parse_cli("", {"--no-only-system-stalls"}).only_system_stalls);
    STUTTO_ASSERT(parse_cli(on, {}).only_system_stalls);
    STUTTO_ASSERT(!parse_cli(off, {}).only_system_stalls);
    STUTTO_ASSERT(parse_cli(off, {"--only-system-stalls"}).only_system_stalls);
    STUTTO_ASSERT(!parse_cli(on, {"--no-only-system-stalls"}).only_system_stalls);
}

static void test_first_run_reports_dir() {
    std::cout << "[TEST] First run reports folder...\n";
    const std::wstring fallback = L"C:\\Fallback\\Reports";
    STUTTO_ASSERT(first_run_reports_dir(L"C:\\Home\\Desktop", fallback) == L"C:\\Home\\Desktop\\Stuttometer Reports");
    STUTTO_ASSERT(first_run_reports_dir(L"D:\\", fallback) == L"D:\\Stuttometer Reports");
    STUTTO_ASSERT(first_run_reports_dir(L"", fallback) == fallback);
}

static void test_first_run_defaults() {
    std::cout << "[TEST] First run defaults...\n";
    const auto serialize = [](const GuiConfig& config) {
        return serialize_gui_settings_to_json(config, VK_F11, MOD_CONTROL, true, false, "", "");
    };
    const std::wstring dir = L"C:\\Home\\Desktop\\Stuttometer Reports";
    GuiConfig config;
    apply_first_run_defaults(config, dir);
    STUTTO_ASSERT(config.output_dir == dir);
    STUTTO_ASSERT(config.auto_save_mode == AutoSaveMode::SESSION_BUNDLE);
    STUTTO_ASSERT(config.only_system_stalls);

    nlohmann::json changed = serialize(config);
    nlohmann::json untouched = serialize(GuiConfig{});
    for (const char* key : {"auto_save_dir", "auto_save_mode", "only_system_stalls"}) {
        changed.erase(key);
        untouched.erase(key);
    }
    STUTTO_ASSERT(changed == untouched);

    // They survive the app's save and load.
    GuiConfig loaded;
    uint32_t vk = 0;
    uint32_t mods = 0;
    bool sound = false;
    std::string target;
    deserialize_gui_settings_from_json(serialize(config), loaded, vk, mods, sound, target);
    STUTTO_ASSERT(loaded.output_dir == dir);
    STUTTO_ASSERT(loaded.auto_save_mode == AutoSaveMode::SESSION_BUNDLE);
    STUTTO_ASSERT(loaded.only_system_stalls);

    // Without a folder, only the switch changes.
    GuiConfig no_folder;
    apply_first_run_defaults(no_folder, L"");
    GuiConfig only_the_switch;
    only_the_switch.only_system_stalls = true;
    STUTTO_ASSERT(no_folder == only_the_switch);
}

// An empty folder under the temp folder, removed afterwards.
struct ScratchDir {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        (L"stutto_first_run_" + std::to_wstring(GetCurrentProcessId()));
    ScratchDir() {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~ScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

static void test_writable_reports_dir() {
    std::cout << "[TEST] Reports folder must be writable...\n";
    const ScratchDir scratch;
    const std::wstring fallback = (scratch.path / L"fallback").wstring();

    const std::filesystem::path preferred = scratch.path / L"Desktop" / L"Stuttometer Reports";
    STUTTO_ASSERT(writable_reports_dir(preferred.wstring(), fallback) == preferred.wstring());
    STUTTO_ASSERT(std::filesystem::is_directory(preferred));
    STUTTO_ASSERT(std::filesystem::is_empty(preferred));
    STUTTO_ASSERT(writable_reports_dir(preferred.wstring(), fallback) == preferred.wstring());

    // Nothing can be created inside a regular file.
    const std::filesystem::path file = scratch.path / L"file";
    std::ofstream(file) << "x";
    STUTTO_ASSERT(writable_reports_dir((file / L"Stuttometer Reports").wstring(), fallback) == fallback);
    STUTTO_ASSERT(writable_reports_dir(file.wstring(), fallback) == fallback);

    STUTTO_ASSERT(writable_reports_dir(L"", fallback) == fallback);
}

static void test_is_first_run() {
    std::cout << "[TEST] First run means no settings file...\n";
    const ScratchDir scratch;
    const std::filesystem::path settings = scratch.path / L"settings.json";
    STUTTO_ASSERT(is_first_run(settings));
    std::ofstream(settings) << "not json";
    STUTTO_ASSERT(!is_first_run(settings));
    std::filesystem::remove(settings);
    std::filesystem::create_directory(settings);
    STUTTO_ASSERT(!is_first_run(settings));
}

static void test_keep_awake() {
    std::cout << "[TEST] Keep awake while capturing...\n";
    // The request belongs to the thread, so use a fresh one. Asking for the previous state also clears it.
    std::thread([] {
        {
            const KeepAwake keep_awake;
            STUTTO_ASSERT(keep_awake.active());
            const EXECUTION_STATE held = SetThreadExecutionState(ES_CONTINUOUS);
            STUTTO_ASSERT((held & ES_SYSTEM_REQUIRED) != 0);
            STUTTO_ASSERT((held & ES_DISPLAY_REQUIRED) == 0);
        }
        { const KeepAwake released; }
        STUTTO_ASSERT((SetThreadExecutionState(ES_CONTINUOUS) & ES_SYSTEM_REQUIRED) == 0);
    }).join();
}

#endif

static void test_unpack_sampled_profile() {
    std::cout << "[TEST] Sampled profile payload...\n";
    using stuttometer::unpack_sampled_profile;
    struct Payload { uint64_t address; uint32_t tid; uint32_t count; };
    const Payload payload{0xFFFFF80012345678ULL, 4321, 1};
    static_assert(sizeof(payload) == 16);

    uint64_t address = 0;
    uint32_t tid = 0;
    STUTTO_ASSERT(unpack_sampled_profile(&payload, 16, address, tid));
    STUTTO_ASSERT(address == payload.address && tid == 4321);

    address = 0;
    STUTTO_ASSERT(unpack_sampled_profile(&payload, 8, address, tid));
    STUTTO_ASSERT(address == payload.address && tid == 0);

    STUTTO_ASSERT(!unpack_sampled_profile(&payload, 7, address, tid));
    STUTTO_ASSERT(!unpack_sampled_profile(nullptr, 16, address, tid));
}

// The pure logic tests below also build and run outside Windows.
namespace {

constexpr uint64_t kFreq = 10'000'000;  // ticks per second
constexpr uint64_t kMs = kFreq / 1000;

// True when a fresh gate reports a gap of this many ticks, with the exact bounds.
bool gap_is_reported(uint64_t freq, uint64_t gap) {
    stuttometer::StallGate gate(freq);
    STUTTO_ASSERT(!gate.on_wake(1000));
    const auto stall = gate.on_wake(1000 + gap);
    if (stall) {
        STUTTO_ASSERT(stall->start_qpc == 1000);
        STUTTO_ASSERT(stall->end_qpc == 1000 + gap);
    }
    return stall.has_value();
}

}  // namespace

static void test_stall_gap_limits() {
    std::cout << "[TEST] Stall gap limits...\n";
    STUTTO_ASSERT(!gap_is_reported(kFreq, 499'000));      // 49.9 ms
    STUTTO_ASSERT(gap_is_reported(kFreq, 50 * kMs));
    STUTTO_ASSERT(gap_is_reported(kFreq, 5000 * kMs));
    STUTTO_ASSERT(!gap_is_reported(kFreq, 50'001'000));   // 5,000.1 ms

    // A frequency that does not divide evenly: 50 ms is 178,977.25 ticks.
    constexpr uint64_t odd = 3'579'545;
    STUTTO_ASSERT(!gap_is_reported(odd, 178'977));
    STUTTO_ASSERT(gap_is_reported(odd, 178'978));
    STUTTO_ASSERT(gap_is_reported(odd, 5 * odd));
    STUTTO_ASSERT(!gap_is_reported(odd, 5 * odd + 1));

    // Only gaps that are too long are counted.
    stuttometer::StallGate gate(kFreq);
    STUTTO_ASSERT(!gate.on_wake(0));
    STUTTO_ASSERT(!gate.on_wake(499'000));
    STUTTO_ASSERT(gate.on_wake(499'000 + 50 * kMs));
    STUTTO_ASSERT(gate.on_wake(499'000 + 5050 * kMs));
    STUTTO_ASSERT(gate.too_long_count() == 0);
    STUTTO_ASSERT(!gate.on_wake(499'000 + 5050 * kMs + 50'001'000));
    STUTTO_ASSERT(gate.too_long_count() == 1);
}

static void test_stall_too_long_is_kept_once() {
    std::cout << "[TEST] A gap over 5 seconds can be taken once...\n";
    stuttometer::StallGate gate(kFreq);
    STUTTO_ASSERT(!gate.take_too_long());
    STUTTO_ASSERT(!gate.on_wake(1000));
    STUTTO_ASSERT(!gate.take_too_long());
    STUTTO_ASSERT(!gate.on_wake(1000 + 50'001'000));  // 5,000.1 ms
    const auto pause = gate.take_too_long();
    STUTTO_ASSERT(pause);
    STUTTO_ASSERT(pause->start_qpc == 1000);
    STUTTO_ASSERT(pause->end_qpc == 1000 + 50'001'000);
    STUTTO_ASSERT(!gate.take_too_long());
    STUTTO_ASSERT(gate.too_long_count() == 1);

    // Exactly 5,000 ms is a stall, not an ignored pause.
    stuttometer::StallGate limit(kFreq);
    STUTTO_ASSERT(!limit.on_wake(1000));
    STUTTO_ASSERT(limit.on_wake(1000 + 5000 * kMs));
    STUTTO_ASSERT(!limit.take_too_long());

    // Only the last wake counts.
    stuttometer::StallGate late(kFreq);
    STUTTO_ASSERT(!late.on_wake(1000));
    STUTTO_ASSERT(!late.on_wake(1000 + 6000 * kMs));
    STUTTO_ASSERT(!late.on_wake(1000 + 6001 * kMs));
    STUTTO_ASSERT(!late.take_too_long());
}

static void test_stall_first_wake() {
    std::cout << "[TEST] The first wake never reports a stall...\n";
    stuttometer::StallGate gate(kFreq);
    STUTTO_ASSERT(!gate.on_wake(100 * kMs));
    STUTTO_ASSERT(gate.too_long_count() == 0);

    stuttometer::StallGate late(kFreq);
    STUTTO_ASSERT(!late.on_wake(3600 * kFreq));
    STUTTO_ASSERT(late.too_long_count() == 0);
}

static void test_stall_suspend_and_resume() {
    std::cout << "[TEST] Gaps around suspend and resume are ignored...\n";
    stuttometer::StallGate gate(kFreq);
    STUTTO_ASSERT(!gate.on_wake(1000 * kMs));
    gate.on_suspend();
    // The detector can wake before Windows says it resumed.
    STUTTO_ASSERT(!gate.on_wake(4000 * kMs));
    STUTTO_ASSERT(!gate.on_wake(4100 * kMs));
    gate.on_resume(4200 * kMs);
    STUTTO_ASSERT(!gate.on_wake(4300 * kMs));
    STUTTO_ASSERT(!gate.on_wake(6100 * kMs));
    STUTTO_ASSERT(!gate.on_wake(6200 * kMs));  // ends exactly 2,000 ms after resume

    // Starts after the grace period.
    STUTTO_ASSERT(!gate.on_wake(6201 * kMs));
    const auto stall = gate.on_wake(6301 * kMs);
    STUTTO_ASSERT(stall);
    STUTTO_ASSERT(stall->start_qpc == 6201 * kMs);
    STUTTO_ASSERT(stall->end_qpc == 6301 * kMs);
    STUTTO_ASSERT(gate.too_long_count() == 0);
}

static void test_stall_grace_goes_by_gap_end() {
    std::cout << "[TEST] The resume grace period goes by when a gap ends...\n";
    stuttometer::StallGate gate(kFreq);
    gate.on_suspend();
    gate.on_resume(1000 * kMs);
    STUTTO_ASSERT(!gate.on_wake(2950 * kMs));
    const auto stall = gate.on_wake(3000 * kMs + 1);  // one tick past the grace period
    STUTTO_ASSERT(stall);
    STUTTO_ASSERT(stall->start_qpc == 2950 * kMs);
}

static void test_stall_suspend_between_wakes() {
    std::cout << "[TEST] A gap spanning a whole suspend is ignored...\n";
    stuttometer::StallGate gate(kFreq);
    STUTTO_ASSERT(!gate.on_wake(1000 * kMs));
    gate.on_suspend();
    gate.on_resume(1100 * kMs);
    // Ends after the grace period, but the PC was suspended inside it.
    STUTTO_ASSERT(!gate.on_wake(4000 * kMs));
    STUTTO_ASSERT(gate.on_wake(4100 * kMs));

    // Same for a resume notice without a suspend notice.
    gate.on_resume(4200 * kMs);
    STUTTO_ASSERT(!gate.on_wake(7000 * kMs));
    STUTTO_ASSERT(gate.on_wake(7100 * kMs));

    // A long sleep is not counted as a too long gap.
    gate.on_suspend();
    STUTTO_ASSERT(!gate.on_wake(60'000 * kMs));
    STUTTO_ASSERT(gate.too_long_count() == 0);
    STUTTO_ASSERT(!gate.take_too_long());

    // Nor is a whole sleep and its resume between two wakes.
    gate.on_resume(61'000 * kMs);
    STUTTO_ASSERT(!gate.on_wake(70'000 * kMs));
    STUTTO_ASSERT(gate.too_long_count() == 0);
    STUTTO_ASSERT(!gate.take_too_long());
}

static void test_stall_queue() {
    std::cout << "[TEST] System stall queue...\n";
    stuttometer::SystemStallQueue queue;
    STUTTO_ASSERT(!queue.peek());
    queue.pop();  // popping an empty queue does nothing
    STUTTO_ASSERT(!queue.peek());
    STUTTO_ASSERT(queue.waiting_count() == 0);

    for (uint64_t i = 0; i < 16; ++i) {
        STUTTO_ASSERT(queue.push({i, i + 100}));
    }
    STUTTO_ASSERT(queue.waiting_count() == 16);
    STUTTO_ASSERT(queue.overflow_count() == 0);
    STUTTO_ASSERT(!queue.push({99, 199}));
    STUTTO_ASSERT(queue.overflow_count() == 1);
    STUTTO_ASSERT(queue.waiting_count() == 16);

    for (uint64_t i = 0; i < 16; ++i) {
        const auto first = queue.peek();
        const auto again = queue.peek();
        STUTTO_ASSERT(first && again);
        STUTTO_ASSERT(first->start_qpc == i && first->end_qpc == i + 100);
        STUTTO_ASSERT(again->start_qpc == i);
        queue.pop();
        STUTTO_ASSERT(queue.waiting_count() == 15 - i);
    }
    STUTTO_ASSERT(!queue.peek());

    // The slots are reused.
    for (uint64_t i = 0; i < 40; ++i) {
        STUTTO_ASSERT(queue.push({i, i + 1}));
        STUTTO_ASSERT(queue.peek()->start_qpc == i);
        queue.pop();
    }
    STUTTO_ASSERT(queue.overflow_count() == 1);
}

static void test_loss_history() {
    std::cout << "[TEST] Loss history...\n";
    stuttometer::LossHistory history;
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {9, 2}).events == 9);
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {9, 2}).buffers == 2);

    STUTTO_ASSERT(history.covers(0));

    history.record(0, {5, 1});
    history.record(2 * kFreq, {5, 1});
    history.record(4 * kFreq, {9, 1});
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {9, 3}).events == 4);
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {9, 3}).buffers == 2);
    STUTTO_ASSERT(history.lost_since(5 * kFreq, {9, 1}).events == 0);
    STUTTO_ASSERT(history.lost_since(4 * kFreq, {10, 1}).events == 1);  // sample at from_qpc

    // Either count going down means the counters restarted.
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {3, 4}).events == 3);
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {3, 4}).buffers == 4);
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {7, 0}).events == 7);
    STUTTO_ASSERT(history.lost_since(3 * kFreq, {7, 0}).buffers == 0);

    // Until a sample is discarded, the history goes back to the start of the capture.
    stuttometer::LossHistory full;
    for (uint32_t i = 1; i <= 127; ++i) {
        full.record(i * kFreq, {i, 0});
    }
    STUTTO_ASSERT(full.covers(0));

    // With no sample old enough, the oldest one kept is used.
    for (uint32_t i = 128; i <= 132; ++i) {
        full.record(i * kFreq, {i, 0});
    }
    // Samples 5 to 132 remain.
    STUTTO_ASSERT(full.covers(5 * kFreq) && full.covers(132 * kFreq));
    STUTTO_ASSERT(!full.covers(5 * kFreq - 1));
    STUTTO_ASSERT(full.lost_since(1 * kFreq, {140, 0}).events == 135);
    STUTTO_ASSERT(full.lost_since(5 * kFreq, {140, 0}).events == 135);
    STUTTO_ASSERT(full.lost_since(131 * kFreq, {140, 0}).events == 9);
}

static void test_enough_cores() {
    std::cout << "[TEST] A verdict needs 75% of the cores...\n";
    using stuttometer::enough_cores;
    STUTTO_ASSERT(enough_cores(12, 12) && enough_cores(9, 12) && enough_cores(1, 1));
    STUTTO_ASSERT(!enough_cores(8, 12) && !enough_cores(0, 12) && !enough_cores(0, 0));
}

// Verdict tests. A scene is 12 cores beating every 15.6 ms, a DPC every 6 ms and 300 samples a second,
// from 1 second before a 188 ms stall to 1 second after it.
namespace {

using stuttometer::CoreBeats;
using stuttometer::EtwEventRecord;
using stuttometer::EventCategory;
using stuttometer::StallReason;
using stuttometer::StallVerdict;
using stuttometer::SystemStallAnalysis;

constexpr uint64_t kStart = 10 * kFreq;
constexpr uint64_t kEnd = kStart + 188 * kMs;
constexpr uint64_t kSecond = kFreq;

struct Scene {
    stuttometer::StallInput in;
    std::vector<CoreBeats> cores;
    std::vector<EtwEventRecord> events;
};

EtwEventRecord record(EventCategory category, uint64_t qpc, uint32_t pid = 4, uint32_t duration_us = 20,
                      uint8_t cpu = 0) {
    EtwEventRecord r{};
    r.category = static_cast<uint16_t>(category);
    r.qpc_timestamp = qpc;
    r.pid = pid;
    r.duration_us = duration_us;
    r.cpu_index = cpu;
    return r;
}

Scene make_scene() {
    Scene s;
    s.in.stall = {kStart, kEnd};
    s.in.qpc_freq = kFreq;
    s.in.window_from_qpc = kStart - kSecond;
    s.in.capture_start_qpc = kSecond;

    s.cores.resize(12);
    for (uint64_t core = 0; core < 12; ++core) {
        s.cores[core].pinned = true;
        for (uint64_t t = kStart - kSecond + 1000 + core * 100; t < kEnd + kSecond; t += 156'000) {
            s.cores[core].beats.push_back(t);
        }
    }
    for (uint64_t t = kStart - kSecond + 5000; t < kEnd + kSecond; t += 6 * kMs) {
        s.events.push_back(record(EventCategory::DPC, t));
    }
    uint8_t cpu = 0;
    for (uint64_t t = kStart - kSecond + 7000; t < kEnd + kSecond; t += kFreq / 300) {
        s.events.push_back(record(EventCategory::PROFILE, t, 4, 0, cpu));
        cpu = static_cast<uint8_t>((cpu + 1) % 12);
    }
    return s;
}

void stop_beats(CoreBeats& core, uint64_t from, uint64_t to) {
    std::erase_if(core.beats, [&](uint64_t t) { return t >= from && t <= to; });
}

void stop_all_beats(Scene& s, uint64_t from = kStart, uint64_t to = kEnd) {
    for (CoreBeats& core : s.cores) stop_beats(core, from, to);
}

// Removes DPCs and samples alike.
void stop_events(Scene& s, uint64_t from = kStart, uint64_t to = kEnd) {
    std::erase_if(s.events, [&](const EtwEventRecord& r) { return r.qpc_timestamp >= from && r.qpc_timestamp <= to; });
}

Scene everything_stops() {
    Scene s = make_scene();
    stop_all_beats(s);
    stop_events(s);
    return s;
}

void remove_samples(Scene& s) {
    std::erase_if(s.events, [](const EtwEventRecord& r) {
        return r.category == static_cast<uint16_t>(EventCategory::PROFILE);
    });
}

// `count` samples from one program, spread over the stall.
void add_stall_samples(Scene& s, uint32_t pid, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        s.events.push_back(record(EventCategory::PROFILE, kStart + 1000 + i * (186 * kMs / count), pid, 0));
    }
}

SystemStallAnalysis analyze(const Scene& s) {
    return stuttometer::analyze_system_stall(s.in, s.cores, s.events);
}

bool is(const Scene& s, StallVerdict verdict, StallReason reason = StallReason::NONE) {
    const SystemStallAnalysis a = analyze(s);
    return a.verdict == verdict && a.reason == reason;
}

bool inconclusive(const Scene& s, StallReason reason) {
    return is(s, StallVerdict::INCONCLUSIVE, reason);
}

bool close_to(double a, double b) {
    return std::abs(a - b) < 0.001;
}

}  // namespace

static void test_beat_ring() {
    std::cout << "[TEST] Beat ring...\n";
    constexpr uint64_t kCapacity = stuttometer::BeatRing::CAPACITY;
    const auto ring = std::make_unique<stuttometer::BeatRing>();
    STUTTO_ASSERT(ring->since(0).empty());

    for (uint64_t t = 1; t <= 10; ++t) ring->record(t * 10);
    STUTTO_ASSERT(ring->since(0).size() == 10);
    STUTTO_ASSERT((ring->since(80) == std::vector<uint64_t>{80, 90, 100}));
    STUTTO_ASSERT((ring->since(81) == std::vector<uint64_t>{90, 100}));
    STUTTO_ASSERT(ring->since(101).empty());

    // After wrapping around, the newest beats are left, still in order.
    for (uint64_t t = 11; t <= kCapacity * 2 + 100; ++t) ring->record(t * 10);
    const std::vector<uint64_t> beats = ring->since(0);
    STUTTO_ASSERT(beats.size() == kCapacity - 1);
    STUTTO_ASSERT(beats.back() == (kCapacity * 2 + 100) * 10);
    for (size_t i = 1; i < beats.size(); ++i) STUTTO_ASSERT(beats[i] == beats[i - 1] + 10);
}

static void test_beat_ring_read_while_written() {
    std::cout << "[TEST] Beat ring read while it is written...\n";
    const auto ring = std::make_unique<stuttometer::BeatRing>();
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (uint64_t t = 1; !stop.load(std::memory_order_relaxed); ++t) ring->record(t);
    });
    while (ring->since(0).empty()) std::this_thread::yield();
    // Far faster than real beats, so the writer keeps overtaking the reader. No beat may be wrong or missing.
    bool consecutive = true;
    for (int round = 0; round < 200; ++round) {
        const std::vector<uint64_t> beats = ring->since(0);
        for (size_t i = 1; i < beats.size(); ++i) consecutive = consecutive && beats[i] == beats[i - 1] + 1;
    }
    stop.store(true, std::memory_order_relaxed);
    writer.join();
    STUTTO_ASSERT(consecutive);
}

static void test_verdict_everything_stops() {
    std::cout << "[TEST] Verdict when everything stops...\n";
    const SystemStallAnalysis a = analyze(everything_stops());
    STUTTO_ASSERT(a.verdict == StallVerdict::ALL_CORES_SILENT);
    STUTTO_ASSERT(a.reason == StallReason::NONE);
    STUTTO_ASSERT(a.stall.start_qpc == kStart && a.stall.end_qpc == kEnd);
    STUTTO_ASSERT(close_to(a.gap_ms, 188.0));
    STUTTO_ASSERT(a.heartbeat_on);
    STUTTO_ASSERT(a.samples_working);
    STUTTO_ASSERT(close_to(a.beat_silence_ms, 188.0));
    STUTTO_ASSERT(close_to(a.event_silence_ms, 188.0));
    STUTTO_ASSERT(a.baseline_event_silence_ms > 1.0 && a.baseline_event_silence_ms < 7.0);
    STUTTO_ASSERT(a.cores.size() == 12);
    for (const auto& core : a.cores) {
        STUTTO_ASSERT(core.judged && core.stopped);
        STUTTO_ASSERT(core.beats == 0 && core.samples == 0);
        STUTTO_ASSERT(close_to(core.longest_gap_ms, 188.0));
    }
    STUTTO_ASSERT(a.busiest.empty());

    // The baseline has a 450 ms silence, as with the screen off.
    Scene s = everything_stops();
    stop_events(s, kStart - 600 * kMs, kStart - 150 * kMs);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    STUTTO_ASSERT(analyze(s).baseline_event_silence_ms > 450.0);

    // One long DPC does not matter while samples work.
    s = everything_stops();
    s.events.push_back(record(EventCategory::DPC, kEnd + kMs, 0, 190'000));
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    // Everything stops 15 ms after the stall starts.
    s = make_scene();
    stop_all_beats(s, kStart + 15 * kMs);
    stop_events(s, kStart + 15 * kMs);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    // One late sample in the last millisecond.
    s = everything_stops();
    s.events.push_back(record(EventCategory::PROFILE, kEnd - 5000, 100, 0));
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    STUTTO_ASSERT(analyze(s).busiest.empty());
}

static void test_verdict_something_keeps_running() {
    std::cout << "[TEST] Verdict when something keeps running...\n";
    // Every core sends a sample each 1 ms.
    Scene s = everything_stops();
    for (uint8_t cpu = 0; cpu < 12; ++cpu) {
        for (uint64_t ms = 0; ms < 188; ++ms) {
            s.events.push_back(record(EventCategory::PROFILE, kStart + 2000 + ms * kMs, 100, 0, cpu));
        }
    }
    STUTTO_ASSERT(is(s, StallVerdict::INTERRUPTS_RUNNING));
    STUTTO_ASSERT(analyze(s).cores[7].samples == 188);

    // Only one core sends them.
    s = everything_stops();
    for (uint64_t ms = 0; ms < 188; ++ms) {
        s.events.push_back(record(EventCategory::PROFILE, kStart + 2000 + ms * kMs, 100, 0, 3));
    }
    STUTTO_ASSERT(is(s, StallVerdict::INTERRUPTS_RUNNING));
    STUTTO_ASSERT(analyze(s).cores[3].samples == 188);
    STUTTO_ASSERT(analyze(s).cores[4].samples == 0);

    // All beats stop, events continue.
    s = make_scene();
    stop_all_beats(s);
    STUTTO_ASSERT(is(s, StallVerdict::INTERRUPTS_RUNNING));

    // One core's beats stop.
    s = make_scene();
    stop_beats(s.cores[5], kStart, kEnd);
    const SystemStallAnalysis one = analyze(s);
    STUTTO_ASSERT(one.verdict == StallVerdict::SOME_CORES_SILENT);
    for (size_t i = 0; i < 12; ++i) {
        STUTTO_ASSERT(one.cores[i].judged);
        STUTTO_ASSERT(one.cores[i].stopped == (i == 5));
    }
    STUTTO_ASSERT(one.cores[0].beats == 12);
    STUTTO_ASSERT(one.beat_silence_ms < 16.0);

    STUTTO_ASSERT(is(make_scene(), StallVerdict::CORES_ACTIVE));
}

static void test_verdict_without_samples() {
    std::cout << "[TEST] Verdict without samples...\n";
    Scene s = everything_stops();
    remove_samples(s);
    s.events.push_back(record(EventCategory::DPC, kEnd + kMs, 0, 190'000));
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));
    STUTTO_ASSERT(!analyze(s).samples_working);
    s.events.back().category = static_cast<uint16_t>(EventCategory::ISR);
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));
    // Only driver calls count.
    s.events.back().category = static_cast<uint16_t>(EventCategory::DISK);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    // A call that starts 1 ms into the stall and ends with it.
    s = everything_stops();
    remove_samples(s);
    s.events.push_back(record(EventCategory::DPC, kEnd, 0, 187'000));
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));

    s.events.back() = record(EventCategory::DPC, kEnd + kMs, 0, 100'000);
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));

    // The call must cover half the silence: here 94 ms, not counting the 1 ms after the stall.
    s.events.back().duration_us = 95'000;
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));
    s.events.back().duration_us = 94'999;
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    s = everything_stops();
    remove_samples(s);
    stop_events(s, kStart - 500 * kMs, kStart - 400 * kMs);
    STUTTO_ASSERT(inconclusive(s, StallReason::QUIET_BASELINE));
}

static void test_verdict_driver_call_and_late_beat() {
    std::cout << "[TEST] With the heartbeat on, a driver call is compared with the silence of beats and events...\n";
    const auto scene = [](uint64_t beat_ms, uint32_t call_us) {
        Scene s = everything_stops();
        remove_samples(s);
        s.cores[0].beats.push_back(kStart + beat_ms * kMs);
        std::sort(s.cores[0].beats.begin(), s.cores[0].beats.end());
        s.events.push_back(record(EventCategory::DPC, kEnd, 0, call_us));
        return s;
    };
    STUTTO_ASSERT(inconclusive(scene(15, 155'000), StallReason::LONG_DRIVER_CALL));

    // The beat leaves a silence of 168 ms, so 84 ms is half. It would not be half of the 188 ms without events.
    STUTTO_ASSERT(close_to(analyze(scene(20, 84'000)).event_silence_ms, 188.0));
    STUTTO_ASSERT(inconclusive(scene(20, 84'000), StallReason::LONG_DRIVER_CALL));
    STUTTO_ASSERT(is(scene(20, 83'999), StallVerdict::ALL_CORES_SILENT));

    // With the heartbeat off, only the events count.
    Scene s = scene(20, 94'000);
    s.in.heartbeat_on = false;
    s.cores.clear();
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));
    s.events.back().duration_us = 93'999;
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
}

static void test_verdict_quiet_baseline_limit() {
    std::cout << "[TEST] A baseline silence of half the gap is not yet quiet...\n";
    Scene s = everything_stops();
    remove_samples(s);
    stop_events(s, 0, kStart);
    // Marks every 94 ms from the start of the baseline; the last stretch is 60 ms.
    for (uint64_t i = 1; i <= 10; ++i) {
        s.events.push_back(record(EventCategory::DPC, kStart - kSecond + i * 94 * kMs));
    }
    STUTTO_ASSERT(close_to(analyze(s).baseline_event_silence_ms, 94.0));
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    s.events.back().qpc_timestamp += 1;  // the stretch before it is now one tick over half
    STUTTO_ASSERT(inconclusive(s, StallReason::QUIET_BASELINE));
}

static void test_verdict_missing_evidence() {
    std::cout << "[TEST] Verdict with missing evidence...\n";
    Scene s = everything_stops();
    stop_events(s, kEnd + 1, UINT64_MAX);
    STUTTO_ASSERT(inconclusive(s, StallReason::EVENTS_LATE));
    // A record of another kind after the stall is no proof that the trace caught up.
    s.events.push_back(record(EventCategory::DISK, kEnd + kMs));
    STUTTO_ASSERT(inconclusive(s, StallReason::EVENTS_LATE));
    s.events.back().category = static_cast<uint16_t>(EventCategory::ISR);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    s.events.back().category = static_cast<uint16_t>(EventCategory::PROFILE);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    s = everything_stops();
    s.in.lost.events = 1;
    STUTTO_ASSERT(inconclusive(s, StallReason::EVENTS_LOST));
    // The measurements are still there.
    const SystemStallAnalysis a = analyze(s);
    STUTTO_ASSERT(close_to(a.gap_ms, 188.0) && close_to(a.event_silence_ms, 188.0) && close_to(a.beat_silence_ms, 188.0));
    STUTTO_ASSERT(a.samples_working);
    STUTTO_ASSERT(a.cores.size() == 12 && a.cores[0].judged && a.cores[0].stopped);

    s = everything_stops();
    s.in.lost.buffers = 1;
    STUTTO_ASSERT(inconclusive(s, StallReason::EVENTS_LOST));
    s = everything_stops();
    s.in.ring_drops = 1;
    STUTTO_ASSERT(inconclusive(s, StallReason::EVENTS_LOST));

    s = everything_stops();
    s.in.capture_start_qpc = kStart - 500 * kMs;
    STUTTO_ASSERT(inconclusive(s, StallReason::WINDOW_CUT_SHORT));
    s.in.capture_start_qpc = kStart - 900 * kMs;
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    s.in.capture_start_qpc += 1;
    STUTTO_ASSERT(inconclusive(s, StallReason::WINDOW_CUT_SHORT));
    s = everything_stops();
    s.in.window_from_qpc = kStart - 900 * kMs + 1;
    STUTTO_ASSERT(inconclusive(s, StallReason::WINDOW_CUT_SHORT));

    s = everything_stops();
    s.in.kernel_trace_on = false;
    STUTTO_ASSERT(inconclusive(s, StallReason::KERNEL_TRACE_OFF));
    s.events.clear();
    STUTTO_ASSERT(inconclusive(s, StallReason::KERNEL_TRACE_OFF));
}

static void test_verdict_judged_cores() {
    std::cout << "[TEST] Which cores are judged...\n";
    Scene s = everything_stops();
    for (size_t i = 0; i < 3; ++i) s.cores[i].pinned = false;
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));  // 9 of 12 is 75%
    STUTTO_ASSERT(!analyze(s).cores[0].judged && !analyze(s).cores[0].stopped);
    s.cores[3].pinned = false;
    STUTTO_ASSERT(inconclusive(s, StallReason::TOO_FEW_CORES));

    // A core needs 32 beats in the second before the stall.
    s = everything_stops();
    auto& beats = s.cores[0].beats;
    beats.clear();
    for (uint64_t i = 0; i < 32; ++i) beats.push_back(kStart - kSecond + i * 30 * kMs);
    STUTTO_ASSERT(analyze(s).cores[0].judged);
    beats.erase(beats.begin());
    STUTTO_ASSERT(!analyze(s).cores[0].judged);

    s = everything_stops();
    s.cores.clear();
    STUTTO_ASSERT(inconclusive(s, StallReason::TOO_FEW_CORES));
    s.cores.resize(12);
    STUTTO_ASSERT(inconclusive(s, StallReason::TOO_FEW_CORES));
}

static void test_verdict_heartbeat_off() {
    std::cout << "[TEST] Verdict with the heartbeat off...\n";
    Scene s = make_scene();
    s.in.heartbeat_on = false;
    s.cores.clear();
    STUTTO_ASSERT(is(s, StallVerdict::INTERRUPTS_RUNNING));
    stop_events(s);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    const SystemStallAnalysis a = analyze(s);
    STUTTO_ASSERT(!a.heartbeat_on);
    STUTTO_ASSERT(a.beat_silence_ms == 0.0);
    STUTTO_ASSERT(a.cores.empty());
    remove_samples(s);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
}

static void test_verdict_silence_limit() {
    std::cout << "[TEST] Stopped means silent for the gap minus 20 ms...\n";
    Scene s = everything_stops();
    s.events.push_back(record(EventCategory::DISK, kStart + 20 * kMs));
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    s.events.back().qpc_timestamp += 1;
    STUTTO_ASSERT(is(s, StallVerdict::INTERRUPTS_RUNNING));

    s = everything_stops();
    s.cores[0].beats.push_back(kStart + 20 * kMs);
    std::sort(s.cores[0].beats.begin(), s.cores[0].beats.end());
    STUTTO_ASSERT(analyze(s).cores[0].stopped);
    s = everything_stops();
    s.cores[0].beats.push_back(kStart + 20 * kMs + 1);
    std::sort(s.cores[0].beats.begin(), s.cores[0].beats.end());
    STUTTO_ASSERT(!analyze(s).cores[0].stopped);
    STUTTO_ASSERT(is(s, StallVerdict::SOME_CORES_SILENT));

    // Samples are working from 20 in the baseline second.
    s = everything_stops();
    remove_samples(s);
    for (uint64_t i = 0; i < 19; ++i) {
        s.events.push_back(record(EventCategory::PROFILE, kStart - kSecond + i * 50 * kMs, 4, 0));
    }
    STUTTO_ASSERT(!analyze(s).samples_working);
    s.events.push_back(record(EventCategory::PROFILE, kStart - kMs, 4, 0));
    STUTTO_ASSERT(analyze(s).samples_working);
}

static void test_verdict_unsorted_and_early() {
    std::cout << "[TEST] Event order and timestamps near zero...\n";
    Scene s = everything_stops();
    std::reverse(s.events.begin(), s.events.end());
    const SystemStallAnalysis a = analyze(s);
    STUTTO_ASSERT(a.verdict == StallVerdict::ALL_CORES_SILENT);
    STUTTO_ASSERT(close_to(a.event_silence_ms, 188.0));
    STUTTO_ASSERT(a.baseline_event_silence_ms < 7.0);

    // A call longer than the clock has run.
    s = everything_stops();
    remove_samples(s);
    s.events.push_back(record(EventCategory::DPC, kEnd + kMs, 0, UINT32_MAX));
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));

    // A stall half a second into the clock, with half a second recorded.
    Scene early;
    early.in.stall = {500 * kMs, 688 * kMs};
    early.in.qpc_freq = kFreq;
    early.in.heartbeat_on = false;
    early.events.push_back(record(EventCategory::DPC, 700 * kMs));
    STUTTO_ASSERT(inconclusive(early, StallReason::WINDOW_CUT_SHORT));
    STUTTO_ASSERT(close_to(analyze(early).baseline_event_silence_ms, 500.0));

    // Input that is no stall at all never gives a claim.
    s = everything_stops();
    s.in.qpc_freq = 0;
    STUTTO_ASSERT(is(s, StallVerdict::INCONCLUSIVE));
    s = everything_stops();
    s.in.stall.end_qpc = kStart - 1;
    STUTTO_ASSERT(is(s, StallVerdict::INCONCLUSIVE));
}

static void test_verdict_needs_one_shared_silence() {
    std::cout << "[TEST] All cores must be silent at the same time...\n";
    // Three unpinned cores beat through a stall with no records in it.
    Scene s = make_scene();
    stop_events(s);
    for (size_t i = 3; i < 12; ++i) stop_beats(s.cores[i], kStart, kEnd);
    for (size_t i = 0; i < 3; ++i) s.cores[i].pinned = false;
    STUTTO_ASSERT(is(s, StallVerdict::SOME_CORES_SILENT));

    // A 50 ms stall: each core is silent long enough, but the two halves at different times.
    s = make_scene();
    s.in.stall.end_qpc = kStart + 50 * kMs;
    stop_events(s, kStart, s.in.stall.end_qpc);
    stop_all_beats(s, kStart, s.in.stall.end_qpc);
    for (size_t i = 0; i < 12; ++i) {
        auto& beats = s.cores[i].beats;
        beats.push_back(kStart + (i < 6 ? 3 : 31) * kMs);
        beats.push_back(kStart + (i < 6 ? 19 : 46) * kMs);
        std::sort(beats.begin(), beats.end());
    }
    STUTTO_ASSERT(is(s, StallVerdict::SOME_CORES_SILENT));
    for (const auto& core : analyze(s).cores) STUTTO_ASSERT(core.stopped);

    // The shared silence has the same 20 ms allowance, here against an unjudged core.
    s = everything_stops();
    s.cores[0].pinned = false;
    s.cores[0].beats.push_back(kStart + 20 * kMs);
    std::sort(s.cores[0].beats.begin(), s.cores[0].beats.end());
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    s = everything_stops();
    s.cores[0].pinned = false;
    s.cores[0].beats.push_back(kStart + 20 * kMs + 1);
    std::sort(s.cores[0].beats.begin(), s.cores[0].beats.end());
    STUTTO_ASSERT(is(s, StallVerdict::SOME_CORES_SILENT));
}

#ifdef _WIN32
static void test_text_when_the_detector_wakes_late() {
    std::cout << "[TEST] The text when everything stopped and the detector woke late...\n";
    // Everything stops for 188 ms. The detector was 2 ms into its sleep, and wakes 22 ms after the cores do.
    const uint64_t stop = kStart + 2 * kMs;
    const uint64_t resume = stop + 188 * kMs;
    Scene s = make_scene();
    s.in.stall.end_qpc = resume + 22 * kMs;
    stop_events(s, stop, resume);
    stop_all_beats(s, stop, resume);
    for (CoreBeats& core : s.cores) {
        core.beats.push_back(resume);
        std::sort(core.beats.begin(), core.beats.end());
    }
    const SystemStallAnalysis a = analyze(s);
    STUTTO_ASSERT(a.verdict == StallVerdict::CORES_ACTIVE);
    // The last event is just before the freeze, so the silence is a little longer than it.
    STUTTO_ASSERT(correlate_stall(a).diagnoses[0].summary ==
                  "Every CPU core stopped responding for at least part of the stall. Windows recorded nothing for 190 ms "
                  "of that time, so a firmware freeze cannot be ruled out.");
}

static void test_text_when_unjudged_cores_keep_beating() {
    std::cout << "[TEST] The text when cores that are not judged kept beating...\n";
    Scene s = everything_stops();
    const Scene running = make_scene();
    for (size_t i = 0; i < 3; ++i) {
        s.cores[i] = running.cores[i];
        s.cores[i].pinned = false;
    }
    const SystemStallAnalysis a = analyze(s);
    STUTTO_ASSERT(a.verdict == StallVerdict::SOME_CORES_SILENT);
    STUTTO_ASSERT(close_to(a.beat_silence_ms, 188.0) && close_to(a.event_silence_ms, 188.0));
    STUTTO_ASSERT(correlate_stall(a).diagnoses[0].summary ==
                  "Some CPU cores stopped responding while others kept running.");
}
#endif

static void test_verdict_incomplete_events() {
    std::cout << "[TEST] Events that were not all in yet...\n";
    Scene s = everything_stops();
    s.in.events_complete = false;
    STUTTO_ASSERT(inconclusive(s, StallReason::EVENTS_LATE));
}

static void test_verdict_baseline_starts_with_recording() {
    std::cout << "[TEST] The baseline starts no earlier than the recording...\n";
    Scene s = make_scene();
    s.in.stall.end_qpc = kStart + 100 * kMs;
    s.in.capture_start_qpc = kStart - 900 * kMs;
    remove_samples(s);
    stop_events(s, 0, s.in.capture_start_qpc - 1);
    stop_events(s, kStart, s.in.stall.end_qpc);
    stop_all_beats(s, kStart, s.in.stall.end_qpc);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
    STUTTO_ASSERT(analyze(s).baseline_event_silence_ms < 7.0);

    // The same when the captured window starts there.
    s.in.capture_start_qpc = kSecond;
    s.in.window_from_qpc = kStart - 900 * kMs;
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));
}

static void test_verdict_busiest() {
    std::cout << "[TEST] Busiest programs...\n";
    Scene s = everything_stops();
    add_stall_samples(s, 100, 60);
    add_stall_samples(s, 200, 25);
    add_stall_samples(s, 300, 12);
    add_stall_samples(s, 0, 3);
    SystemStallAnalysis a = analyze(s);
    STUTTO_ASSERT(a.verdict == StallVerdict::INTERRUPTS_RUNNING);
    STUTTO_ASSERT(a.busiest.size() == 2);
    STUTTO_ASSERT(a.busiest[0].pid == 100 && a.busiest[0].samples == 60 && close_to(a.busiest[0].share, 0.60));
    STUTTO_ASSERT(a.busiest[1].pid == 200 && a.busiest[1].samples == 25 && close_to(a.busiest[1].share, 0.25));

    s = everything_stops();
    add_stall_samples(s, 100, 9);
    add_stall_samples(s, 0, 91);
    a = analyze(s);
    STUTTO_ASSERT(a.verdict == StallVerdict::INTERRUPTS_RUNNING);
    STUTTO_ASSERT(a.busiest.empty());

    // 10% is enough, the lower pid wins a tie, and the unknown pid is never listed.
    s = everything_stops();
    add_stall_samples(s, 300, 10);
    add_stall_samples(s, 200, 10);
    add_stall_samples(s, 0xFFFFFFFF, 80);
    a = analyze(s);
    STUTTO_ASSERT(a.busiest.size() == 2);
    STUTTO_ASSERT(a.busiest[0].pid == 200 && close_to(a.busiest[0].share, 0.10));
    STUTTO_ASSERT(a.busiest[1].pid == 300);
}

static void test_verdict_names() {
    std::cout << "[TEST] Verdict and reason names...\n";
    using stuttometer::to_string;
    STUTTO_ASSERT(to_string(StallVerdict::INCONCLUSIVE) == "inconclusive");
    STUTTO_ASSERT(to_string(StallVerdict::ALL_CORES_SILENT) == "all_cores_silent");
    STUTTO_ASSERT(to_string(StallVerdict::INTERRUPTS_RUNNING) == "interrupts_running");
    STUTTO_ASSERT(to_string(StallVerdict::SOME_CORES_SILENT) == "some_cores_silent");
    STUTTO_ASSERT(to_string(StallVerdict::CORES_ACTIVE) == "cores_active");
    STUTTO_ASSERT(to_string(StallReason::NONE) == "none");
    STUTTO_ASSERT(to_string(StallReason::EVENTS_LOST) == "events_lost");
    STUTTO_ASSERT(to_string(StallReason::WINDOW_CUT_SHORT) == "window_cut_short");
    STUTTO_ASSERT(to_string(StallReason::KERNEL_TRACE_OFF) == "kernel_trace_off");
    STUTTO_ASSERT(to_string(StallReason::EVENTS_LATE) == "events_late");
    STUTTO_ASSERT(to_string(StallReason::TOO_FEW_CORES) == "too_few_cores");
    STUTTO_ASSERT(to_string(StallReason::LONG_DRIVER_CALL) == "long_driver_call");
    STUTTO_ASSERT(to_string(StallReason::QUIET_BASELINE) == "quiet_baseline");
}

int main() {
    test_unpack_sampled_profile();
    test_stall_gap_limits();
    test_stall_too_long_is_kept_once();
    test_stall_first_wake();
    test_stall_suspend_and_resume();
    test_stall_grace_goes_by_gap_end();
    test_stall_suspend_between_wakes();
    test_stall_queue();
    test_loss_history();
    test_enough_cores();
    test_beat_ring();
    test_beat_ring_read_while_written();
    test_verdict_everything_stops();
    test_verdict_something_keeps_running();
    test_verdict_without_samples();
    test_verdict_driver_call_and_late_beat();
    test_verdict_quiet_baseline_limit();
    test_verdict_missing_evidence();
    test_verdict_judged_cores();
    test_verdict_heartbeat_off();
    test_verdict_silence_limit();
    test_verdict_unsorted_and_early();
    test_verdict_needs_one_shared_silence();
    test_verdict_incomplete_events();
    test_verdict_baseline_starts_with_recording();
    test_verdict_busiest();
    test_verdict_names();
#ifdef _WIN32
    test_system_stall_labels_and_severity();
    test_system_stall_not_counted_as_stutter();
    test_engine_reports_stall();
    test_engine_rejects_empty_stall();
    test_engine_stall_ignores_target_and_severity();
    test_engine_stall_waits_for_audio_report();
    test_engine_stall_losing_its_claim_is_not_suppressed();
    test_engine_only_system_stalls();
    test_engine_only_system_stalls_can_be_switched_off();
    test_engine_only_system_stalls_filters_nothing();
    test_engine_only_system_stalls_keeps_the_benchmark();
    test_only_system_stalls_needs_detection();
    test_diagnosis_all_cores_silent();
    test_diagnosis_other_verdicts();
    test_held_up_text();
    test_blackout_text();
    test_partly_silent_text();
    test_text_when_the_cores_were_idle();
    test_text_when_the_detector_wakes_late();
    test_text_when_unjudged_cores_keep_beating();
    test_diagnosis_names_busiest_program();
    test_stall_details_come_first();
    test_driver_call_ranking_limits();
    test_longest_driver_call_comes_first();
    test_stall_diagnosis_has_no_core();
    test_stall_json();
    test_stall_redaction();
    test_monitor_with_heartbeat();
    test_monitor_without_heartbeat();
    test_monitor_stop_is_always_safe();
    test_offer_next_stall();
    test_stall_detector_warning();
    test_stall_watch_poll();
    test_analyze_captured_stall();
    test_sampled_profile_event();
    test_samples_follow_the_heartbeat();
    test_stall_settings_in_session_file();
    test_ignored_pause_is_noted();
    test_snapshot_waits_for_kernel_events();
    test_stall_watch_loss_figures();
    test_stall_analyzed_late();
    test_stall_capture_notices_missing_events();
    test_stall_switches_in_gui_settings();
    test_stall_switches_on_the_command_line();
    test_only_system_stalls_on_the_command_line();
    test_first_run_reports_dir();
    test_first_run_defaults();
    test_writable_reports_dir();
    test_is_first_run();
    test_keep_awake();
#endif
    std::cout << "All system stall tests PASSED.\n";
    return 0;
}
