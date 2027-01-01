#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <syncstream>
#include <thread>
#include <vector>

#include "stuttometer/constants.hpp"
#include "stuttometer/correlator.hpp"
#include "stuttometer/csv_exporter.hpp"
#include "stuttometer/etw_session.hpp"
#include "stuttometer/flight_recorder.hpp"
#include "stuttometer/internal/async_report_writer.hpp"
#include "stuttometer/internal/system_stall_monitor.hpp"
#include "stuttometer/internal/utc_time.hpp"
#include "stuttometer/json_reporter.hpp"
#include "stuttometer/ndjson_writer.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/session_bundle.hpp"
#include "stuttometer/system_stall.hpp"
#include "stuttometer/trigger_engine.hpp"

namespace stuttometer::session_helpers {

[[nodiscard]] inline EtwSessionConfig make_etw_config(
    std::string_view tier, bool enable_audio, bool core_heartbeat = false) noexcept
{
    const bool minimal = is_minimal_provider_tier(tier);
    EtwSessionConfig etw_config;
    etw_config.enable_dxgi = true;
    etw_config.enable_audio = enable_audio && !minimal;
    etw_config.enable_kernel_dpc = !minimal;
    etw_config.enable_kernel_disk = !minimal;
    // CPU samples go with the heartbeat. Without kernel tracing, their thread ids could not be resolved.
    etw_config.enable_kernel_profile = core_heartbeat && etw_config.enable_kernel_dpc;
    etw_config.enable_kernel_cswitch = is_full_provider_tier(tier);
    etw_config.enable_dxgkrnl = !minimal;
    etw_config.enable_dwm_core = !minimal;
    etw_config.enable_kernel_pagefault = !minimal;
    etw_config.enable_processor_power = !minimal;
    etw_config.enable_antimalware = !minimal;
    etw_config.enable_d3d12 = !minimal;
    etw_config.enable_kernel_memory = !minimal;
    return etw_config;
}

// Whether system stalls are the only reports. Without stall detection the switch has no effect, because nothing at all
// would be reported.
[[nodiscard]] constexpr bool reports_only_system_stalls(bool enable_system_stall, bool only_system_stalls) noexcept {
    return enable_system_stall && only_system_stalls;
}

// Adds the stall switches to the settings saved in a session file, as they take effect: without stall detection the
// other two count as off, and so does the heartbeat in a tier without CPU samples.
inline void add_stall_settings(nlohmann::json& settings, std::string_view tier, bool enable_system_stall,
                               bool enable_core_heartbeat, bool only_system_stalls)
{
    settings["enable_system_stall"] = enable_system_stall;
    settings["enable_core_heartbeat"] =
        make_etw_config(tier, /*enable_audio=*/false, enable_system_stall && enable_core_heartbeat).enable_kernel_profile;
    settings["only_system_stalls"] = reports_only_system_stalls(enable_system_stall, only_system_stalls);
}

template <typename ConfigT>
[[nodiscard]] inline CorrelatorThresholds make_correlator_thresholds(const ConfigT& cfg) noexcept {
    CorrelatorThresholds thresholds;
    thresholds.dpc_threshold_us = cfg.dpc_threshold_us;
    thresholds.isr_threshold_us = cfg.isr_threshold_us;
    thresholds.disk_threshold_ms = cfg.disk_threshold_ms;
    thresholds.cswitch_preempt_ms = cfg.cswitch_preempt_ms;
    thresholds.smi_severity_threshold_ms = cfg.smi_severity_threshold_ms;
    thresholds.d3d12_pso_threshold_ms = cfg.d3d12_pso_threshold_ms;
    thresholds.vram_demoted_threshold_mb = cfg.vram_demoted_threshold_mb;
    thresholds.mem_alloc_threshold_mb = cfg.mem_alloc_threshold_mb;
    thresholds.mem_trim_threshold_mb = cfg.mem_trim_threshold_mb;
    thresholds.mem_physical_latency_us = cfg.mem_physical_latency_us;
    thresholds.dwm_min_missed_vblanks = cfg.dwm_min_missed_vblanks;
    if (cfg.smi_threshold_manual || cfg.smi_severity_threshold_ms != 33.3) {
        thresholds.auto_scale_smi = false;
    }
    return thresholds;
}

[[nodiscard]] inline ProviderContext build_provider_context(
    bool user_active,
    bool kernel_active,
    const ProviderStatus& status,
    const EtwSessionConfig& etw_config,
    uint32_t events_lost = 0,
    uint32_t buffers_lost = 0) noexcept
{
    ProviderContext p_ctx;
    p_ctx.kernel_dpc_active = kernel_active && etw_config.enable_kernel_dpc && status.kernel_dpc_enabled;
    p_ctx.kernel_disk_active = kernel_active && etw_config.enable_kernel_disk && status.kernel_disk_enabled;
    p_ctx.kernel_cswitch_active = kernel_active && etw_config.enable_kernel_cswitch && status.kernel_cswitch_enabled;
    p_ctx.user_dxgi_active = user_active && etw_config.enable_dxgi && status.dxgi_enabled;
    p_ctx.user_audio_active = user_active && etw_config.enable_audio && status.audio_enabled;
    p_ctx.user_dxgkrnl_active = user_active && etw_config.enable_dxgkrnl && status.dxgkrnl_enabled;
    p_ctx.user_dwm_active = user_active && etw_config.enable_dwm_core && status.dwm_core_enabled;
    p_ctx.kernel_pagefault_active = kernel_active && etw_config.enable_kernel_pagefault && status.kernel_pagefault_enabled;
    p_ctx.user_processor_power_active = user_active && etw_config.enable_processor_power && status.processor_power_enabled;
    p_ctx.user_antimalware_active = user_active && etw_config.enable_antimalware && status.antimalware_enabled;
    p_ctx.user_d3d12_active = user_active && etw_config.enable_d3d12 && status.d3d12_enabled;
    p_ctx.user_vram_paging_active = user_active && etw_config.enable_dxgkrnl && status.dxgkrnl_enabled;
    // Note: Kernel-Memory provider runs on the user trace session, not the NT Kernel Logger
    p_ctx.kernel_memory_active = user_active && etw_config.enable_kernel_memory && status.kernel_memory_enabled;
    p_ctx.etw_events_lost = events_lost;
    p_ctx.etw_buffers_lost = buffers_lost;
    return p_ctx;
}

[[nodiscard]] inline ProviderContext build_provider_context(
    const EtwSessionManager& session_mgr,
    const EtwSessionConfig& etw_config) noexcept
{
    return build_provider_context(
        session_mgr.is_user_session_active(),
        session_mgr.is_kernel_session_active(),
        session_mgr.provider_status(),
        etw_config,
        session_mgr.events_lost(),
        session_mgr.buffers_lost()
    );
}

// Stalls wait longer for late events, because missing events look like a freeze.
inline constexpr uint32_t STALL_DRAIN_BUDGET_MS = 1000;

// Returns whether the kernel events up to to_qpc were all in before the wait ran out.
inline bool capture_trigger_snapshot(
    EtwSessionManager& session_mgr,
    FlightRecorder& flight_recorder,
    uint64_t from_qpc,
    uint64_t to_qpc,
    std::vector<EtwEventRecord>& snapshot_buffer,
    uint64_t& out_drops,
    uint32_t wait_limit_ms = POST_TRIGGER_DRAIN_BUDGET_MS)
{
    // Kernel buffers are otherwise delivered only once a second, so a long wait flushes again.
    constexpr auto FLUSH_INTERVAL = std::chrono::milliseconds(100);
    session_mgr.flush_buffers();
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::milliseconds(wait_limit_ms);
    auto next_flush = start + FLUSH_INTERVAL;
    for (auto now = start; session_mgr.last_processed_qpc() < to_qpc && now < deadline;
         now = std::chrono::steady_clock::now()) {
        if (now >= next_flush) {
            session_mgr.flush_buffers();
            next_flush = now + FLUSH_INTERVAL;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(POST_TRIGGER_DRAIN_STEP_MS));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(POST_TRIGGER_DRAIN_STEP_MS));
    const bool kernel_events_complete = session_mgr.kernel_last_processed_qpc() >= to_qpc;  // before the snapshot

    out_drops = 0;
    flight_recorder.snapshot(from_qpc, to_qpc, snapshot_buffer, &out_drops);
    return kernel_events_complete;
}

// Hands the oldest queued stall to the engine and returns whether it was taken. It stays queued while the engine
// is busy.
inline bool offer_next_stall(SystemStallQueue& queue, TriggerEngine& engine) noexcept {
    const auto stall = queue.peek();
    if (!stall) return false;
    const bool empty = stall->end_qpc <= stall->start_qpc;  // never taken, so it would block the queue
    const bool taken = !empty && engine.on_system_stall(*stall);
    if (empty || taken) queue.pop();
    return taken;
}

// Rebuilds the stall from its trigger and decides what stopped. The monitor must have been created after the
// capture began, and its heartbeats must still be readable.
inline SystemStallAnalysis analyze_captured_stall(
    const TriggerInfo& t,
    uint64_t from_qpc,
    uint64_t qpc_freq,
    const SystemStallMonitor& monitor,
    bool kernel_trace_on,
    bool events_complete,
    LossCounts lost,
    uint64_t ring_drops,
    const std::vector<EtwEventRecord>& events)
{
    StallInput in;
    in.stall.end_qpc = t.trigger_timestamp_qpc;
    in.stall.start_qpc = t.trigger_timestamp_qpc - ms_to_qpc_delta(t.duration_ms, qpc_freq);
    in.qpc_freq = qpc_freq;
    in.window_from_qpc = from_qpc;
    in.capture_start_qpc = monitor.start_qpc();  // later than the start of the trace
    in.heartbeat_on = monitor.heartbeat_on();
    in.kernel_trace_on = kernel_trace_on;
    in.lost = lost;
    in.ring_drops = ring_drops;
    in.events_complete = events_complete;
    return analyze_system_stall(in, monitor.beats_since(from_qpc), events);
}

// What is known about the events captured for a stall.
struct StallEvidence {
    bool events_complete{false};  // the kernel events were all in before the wait ran out
    bool events_lost{true};       // some are missing, or their loss counts could not be read
};

// A pause over 5 seconds, which is not reported as a stall.
struct IgnoredPause {
    std::chrono::system_clock::time_point start;
    double duration_ms{0.0};
};

// The warning when the stall detector could not start. Without it, only_system_stalls has no effect.
constexpr std::string_view stall_detector_warning(bool only_system_stalls) noexcept {
    return only_system_stalls
        ? "[STALL] Warning: The system stall detector could not start. System stalls will not be reported. "
          "All other reports are back on, although only system stalls were asked for.\n"
        : "[STALL] Warning: The system stall detector could not start. System stalls will not be reported.\n";
}

// Stall detection for one capture. It belongs to the session loop: create it once the capture runs, and call
// stop() before the capture ends.
class StallWatch {
public:
    // only_system_stalls changes only the warning. The session loop switches the other reports back on.
    StallWatch(EtwSessionManager& session_mgr, uint64_t qpc_freq, bool core_heartbeat, bool only_system_stalls = false)
        : session_mgr_(session_mgr), qpc_freq_(qpc_freq), monitor_(qpc_freq, core_heartbeat)
    {
        record_loss();  // before the monitor starts, so that losses during an early stall count
        monitor_.start();
        if (!started()) {
            std::osyncstream(std::cerr) << stall_detector_warning(only_system_stalls);
        }
    }

    // False when the detector could not start, so that no stall will ever be reported.
    bool started() const noexcept { return monitor_.start_qpc() != 0; }

    // Call on every pass of the loop. Does its work every 2 seconds.
    void update() {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_update_ < std::chrono::seconds(2)) return;
        last_update_ = now;
        record_loss();
        if (!heartbeat_checked_) {
            heartbeat_checked_ = true;  // not in the constructor: the heartbeat threads need a moment to start
            warn_if_too_few_heartbeats();
        }
    }

    // Polls the engine like poll_state, and offers it the oldest waiting stall before and after. The poll is what ends a
    // cooldown, so a stall offered only before it could lose every turn to triggers that arrive on other threads.
    bool poll(TriggerEngine& engine, uint64_t current_qpc, TriggerInfo& out_trigger, uint64_t& out_from_qpc,
              uint64_t& out_to_qpc)
    {
        offer_next(engine);
        if (engine.poll_state(current_qpc, out_trigger, out_from_qpc, out_to_qpc)) return true;
        offer_next(engine);
        return false;
    }

    // Call first for a stall report. Captures its events like capture_trigger_snapshot and updates the session's
    // loss counts.
    StallEvidence capture(FlightRecorder& recorder, uint64_t from_qpc, uint64_t to_qpc,
                          std::vector<EtwEventRecord>& events, uint64_t& out_drops)
    {
        // Before anything can throw: a failed report is logged as such, and this stall no longer waits.
        if (taken_unreported_ > 0) --taken_unreported_;
        StallEvidence evidence;
        evidence.events_complete = capture_trigger_snapshot(
            session_mgr_, recorder, from_qpc, to_qpc, events, out_drops, STALL_DRAIN_BUDGET_MS);
        const bool counts_known = session_mgr_.refresh_loss_counts();
        evidence.events_lost = !counts_known || out_drops > 0 || recorder.kernel_overwritten_since(from_qpc);
        return evidence;
    }

    // Explains a stall report. ctx must hold the loss totals from after capture(). Its loss since the previous
    // report, which may be hours old, is replaced with the loss since from_qpc.
    SystemStallAnalysis analyze(const TriggerInfo& trigger, uint64_t from_qpc, const StallEvidence& evidence,
                                const std::vector<EtwEventRecord>& events, ProviderContext& ctx) const
    {
        const LossCounts lost = losses_.lost_since(
            from_qpc, {ctx.etw_events_lost, ctx.etw_buffers_lost + session_mgr_.undelivered_buffers()});
        ctx.etw_events_lost_delta = lost.events;
        ctx.etw_buffers_lost_delta = lost.buffers;
        // Missing events look like a freeze, so any doubt counts as a loss.
        const bool events_lost = evidence.events_lost || !losses_.covers(from_qpc);
        return analyze_captured_stall(trigger, from_qpc, qpc_freq_, monitor_, ctx.kernel_dpc_active,
                                      evidence.events_complete, lost, events_lost ? 1 : 0, events);
    }

    // The oldest waiting pause that was too long for a stall report, once. Works after stop() too.
    std::optional<IgnoredPause> take_ignored_pause() noexcept {
        const auto pause = monitor_.ignored_pauses().peek();
        if (!pause) return std::nullopt;
        monitor_.ignored_pauses().pop();
        // Reports are stamped by the system clock, so count back from there.
        const std::chrono::duration<double, std::milli> age(
            qpc_delta_to_ms(get_current_qpc() - pause->start_qpc, qpc_freq_));
        const auto start = std::chrono::system_clock::now() -
                           std::chrono::duration_cast<std::chrono::system_clock::duration>(age);
        return IgnoredPause{start, qpc_delta_to_ms(pause->end_qpc - pause->start_qpc, qpc_freq_)};
    }

    void record_loss_for_test(uint64_t qpc, LossCounts counts) noexcept { losses_.record(qpc, counts); }
    void queue_stall_for_test(const SystemStall& stall) noexcept { monitor_.queue().push(stall); }  // after stop()
    void queue_ignored_pause_for_test(const SystemStall& pause) noexcept {  // after stop()
        monitor_.ignored_pauses().push(pause);
    }

    void stop() {
        monitor_.stop();
        const uint64_t overflow = monitor_.queue().overflow_count();
        const uint64_t too_long = monitor_.too_long_count();
        const uint64_t waiting = monitor_.queue().waiting_count() + taken_unreported_;
        if (overflow > 0 || too_long > 0 || waiting > 0) {
            std::osyncstream(std::cerr) << "[STALL] Warning: Not reported in this session: " << overflow
                                        << " stall(s) because too many came at once, " << waiting
                                        << " stall(s) still waiting when the session ended, " << too_long
                                        << " gap(s) longer than 5 seconds.\n";
        }
    }

private:
    void offer_next(TriggerEngine& engine) noexcept {
        if (offer_next_stall(monitor_.queue(), engine)) ++taken_unreported_;
    }

    void record_loss() noexcept {
        // If this fails, the sample is too low. An earlier loss then counts as later, which is the safe side.
        session_mgr_.refresh_loss_counts();
        // Timed after the query, so that a loss in between counts as later.
        losses_.record(get_current_qpc(), {session_mgr_.events_lost(),
                                           session_mgr_.buffers_lost() + session_mgr_.undelivered_buffers()});
    }

    void warn_if_too_few_heartbeats() const {
        if (!started() || !monitor_.heartbeat_on()) return;
        const std::vector<CoreBeats> cores = monitor_.beats_since(get_current_qpc());
        const auto working = static_cast<size_t>(
            std::count_if(cores.begin(), cores.end(), [](const CoreBeats& core) { return core.pinned; }));
        if (enough_cores(working, cores.size())) return;
        std::osyncstream(std::cerr) << "[STALL] Warning: Only " << working << " of " << cores.size()
                                    << " CPU cores have a working heartbeat. "
                                    << "System stalls are reported, but their cause cannot be judged.\n";
    }

    EtwSessionManager& session_mgr_;
    const uint64_t qpc_freq_;
    LossHistory losses_;
    SystemStallMonitor monitor_;
    std::chrono::steady_clock::time_point last_update_{std::chrono::steady_clock::now()};
    bool heartbeat_checked_{false};
    uint64_t taken_unreported_{0};  // taken by the engine, but its report has not begun
};

// Logs each waiting pause over 5 seconds and adds it to the session file, if one is open. Call it on every pass of the
// session loop, and again after watch.stop() but before writer.stop(). `bundle` and `write_failed` must outlive the
// writer's tasks; write_failed is set when a pause could not be written.
inline void note_ignored_pauses(
    StallWatch& watch, SessionBundleWriter& bundle, AsyncReportWriter& writer, std::atomic<bool>& write_failed)
{
    while (const auto pause = watch.take_ignored_pause()) {
        std::osyncstream(std::cerr) << "[STALL] Ignored a pause of " << std::fixed << std::setprecision(1)
                                    << pause->duration_ms << " ms that began at " << format_utc_ms(pause->start)
                                    << ": longer than 5 seconds, so it is not reported as a system stall.\n";
        if (!bundle.is_open()) continue;
        const bool enqueued = writer.enqueue([ignored = *pause, &bundle, &write_failed] {
            if (bundle.write_ignored_pause(ignored.start, ignored.duration_ms)) return;
            std::osyncstream(std::cerr) << "[STALL] Warning: Failed to add an ignored pause to the session file.\n";
            write_failed.store(true, std::memory_order_release);
        });
        if (!enqueued) {
            std::osyncstream(std::cerr) << "[STALL] Warning: Report writer busy; an ignored pause is missing from the "
                                        << "session file.\n";
            write_failed.store(true, std::memory_order_release);
        }
    }
}

inline bool save_per_trigger_reports(
    const DiagnosticReport& report,
    const std::filesystem::path& dir,
    uint32_t report_count,
    uint64_t current_qpc,
    bool redact,
    JsonReporter& reporter,
    std::string_view log_prefix,
    IdRemapper* remapper = nullptr)
{
    bool ok = true;
    const std::string json_name = "stutto_report_" + std::to_string(report_count + 1) + "_" + std::to_string(current_qpc) + ".json";
    if (reporter.save_to_file(report, dir / json_name, redact, remapper)) {
        rotate_directory_by_prefix(dir, "stutto_report_", ".json", 100);
    } else {
        std::osyncstream(std::cerr) << log_prefix << "Failed to write report to '" << utf16_to_utf8((dir / json_name).native()) << "'\n";
        ok = false;
    }
    const std::string csv_name = "stutto_pacing_" + std::to_string(report_count + 1) + "_" + std::to_string(current_qpc) + ".csv";
    if (csv::export_to_file(report, dir / csv_name)) {
        rotate_directory_by_prefix(dir, "stutto_pacing_", ".csv", 100);
    } else {
        std::osyncstream(std::cerr) << log_prefix << "Failed to export pacing CSV to '" << utf16_to_utf8((dir / csv_name).native()) << "'\n";
        ok = false;
    }
    return ok;
}

inline void drain_filtered_events(TriggerEngine& engine, NdjsonWriter& writer, int max_count = -1) {
    FilteredEvent fe;
    int drained = 0;
    while ((max_count < 0 || drained < max_count) && engine.pop_filtered_event(fe)) {
        EtwEventRecord rec{};
        rec.qpc_timestamp  = fe.qpc_timestamp;
        rec.duration_us    = saturating_double_to_u32(fe.duration_ms * 1000.0);
        rec.pid            = fe.target_pid;
        rec.tid            = fe.target_tid;
        rec.cpu_index      = fe.cpu_index;
        rec.category       = static_cast<uint16_t>(EventCategory::TRIGGER_FILTERED);
        rec.event_id       = fe.reason;
        rec.flags          = fe.source;
        rec.auxiliary_data = static_cast<uint64_t>(fe.severity) | (static_cast<uint64_t>(fe.filter_kind) << 4);
        writer.push(rec);
        ++drained;
    }
}

} // namespace stuttometer::session_helpers
