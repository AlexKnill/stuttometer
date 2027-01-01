#include "test_common.hpp"
#include "stuttometer/internal/system_stall_monitor.hpp"
#include "stuttometer/system_stall.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include "stuttometer/correlator.hpp"
#include "stuttometer/internal/display_strings.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/session_benchmark.hpp"
#include "stuttometer/trigger_engine.hpp"

using namespace stuttometer;

static void test_system_stall_labels_and_severity() {
    std::cout << "[TEST] System stall trigger labels and severity...\n";
    STUTTO_ASSERT(trigger_source_to_string(TriggerSource::SYSTEM_STALL) == "SYSTEM_STALL");
    STUTTO_ASSERT(display::trigger_source_display("SYSTEM_STALL") == "System stall");
    STUTTO_ASSERT(display::hypothesis_display("system_wide_execution_blackout") == "All CPU cores stopped");
    STUTTO_ASSERT(display::hypothesis_display("system_stall_unexplained") == "System stall, cause unknown");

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
#endif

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
}

static void test_stall_queue() {
    std::cout << "[TEST] System stall queue...\n";
    stuttometer::SystemStallQueue queue;
    STUTTO_ASSERT(!queue.peek());
    queue.pop();  // popping an empty queue does nothing
    STUTTO_ASSERT(!queue.peek());

    for (uint64_t i = 0; i < 16; ++i) {
        STUTTO_ASSERT(queue.push({i, i + 100}));
    }
    STUTTO_ASSERT(queue.overflow_count() == 0);
    STUTTO_ASSERT(!queue.push({99, 199}));
    STUTTO_ASSERT(queue.overflow_count() == 1);

    for (uint64_t i = 0; i < 16; ++i) {
        const auto first = queue.peek();
        const auto again = queue.peek();
        STUTTO_ASSERT(first && again);
        STUTTO_ASSERT(first->start_qpc == i && first->end_qpc == i + 100);
        STUTTO_ASSERT(again->start_qpc == i);
        queue.pop();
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

    // With no sample old enough, the oldest one kept is used.
    stuttometer::LossHistory full;
    for (uint32_t i = 1; i <= 20; ++i) {
        full.record(i * kFreq, {i, 0});
    }
    // Samples 5 to 20 remain.
    STUTTO_ASSERT(full.lost_since(1 * kFreq, {30, 0}).events == 25);
    STUTTO_ASSERT(full.lost_since(5 * kFreq, {30, 0}).events == 25);
    STUTTO_ASSERT(full.lost_since(19 * kFreq, {30, 0}).events == 11);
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

    // A 100 ms call explains too little of the silence.
    s.events.back() = record(EventCategory::DPC, kEnd + kMs, 0, 100'000);
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    // The overlap must be the silence minus 20 ms: here the call starts 20 ms into the stall.
    s.events.back() = record(EventCategory::DPC, kEnd + kMs, 0, 169'000);
    STUTTO_ASSERT(inconclusive(s, StallReason::LONG_DRIVER_CALL));
    s.events.back().duration_us = 168'999;
    STUTTO_ASSERT(is(s, StallVerdict::ALL_CORES_SILENT));

    s = everything_stops();
    remove_samples(s);
    stop_events(s, kStart - 500 * kMs, kStart - 400 * kMs);
    STUTTO_ASSERT(inconclusive(s, StallReason::QUIET_BASELINE));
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
    test_stall_gap_limits();
    test_stall_first_wake();
    test_stall_suspend_and_resume();
    test_stall_grace_goes_by_gap_end();
    test_stall_suspend_between_wakes();
    test_stall_queue();
    test_loss_history();
    test_beat_ring();
    test_beat_ring_read_while_written();
    test_verdict_everything_stops();
    test_verdict_something_keeps_running();
    test_verdict_without_samples();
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
    test_monitor_with_heartbeat();
    test_monitor_without_heartbeat();
    test_monitor_stop_is_always_safe();
#endif
    std::cout << "All system stall tests PASSED.\n";
    return 0;
}
