#include "test_common.hpp"
#include "stuttometer/system_stall.hpp"
#include <iostream>

#ifdef _WIN32
#include "stuttometer/correlator.hpp"
#include "stuttometer/internal/display_strings.hpp"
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

int main() {
    test_stall_gap_limits();
    test_stall_first_wake();
    test_stall_suspend_and_resume();
    test_stall_grace_goes_by_gap_end();
    test_stall_suspend_between_wakes();
    test_stall_queue();
    test_loss_history();
#ifdef _WIN32
    test_system_stall_labels_and_severity();
    test_system_stall_not_counted_as_stutter();
#endif
    std::cout << "All system stall tests PASSED.\n";
    return 0;
}
