#include "test_common.hpp"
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

int main() {
#ifdef _WIN32
    test_system_stall_labels_and_severity();
    test_system_stall_not_counted_as_stutter();
#endif
    std::cout << "All system stall tests PASSED.\n";
    return 0;
}
