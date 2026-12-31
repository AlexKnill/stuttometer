// Throwaway measurement tool (phase 0 of the system stall trigger). Not part of the app.
// Runs Stuttometer's normal ETW capture with CPU samples off and on in turn, and records
// per-core sample rates, the longest silence per core, lost events and CPU use.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "stuttometer/etw_session.hpp"
#include "stuttometer/flight_recorder.hpp"
#include "stuttometer/internal/session_helpers.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/trigger_engine.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr int ROUNDS = 5;
constexpr int SETTLE_SECONDS = 5;
constexpr int MEASURE_SECONDS = 55;
constexpr double SNAPSHOT_LAG_MS = 500.0;

uint64_t to_u64(const FILETIME& ft) noexcept {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

struct CpuTimes {
    uint64_t idle{0};
    uint64_t total{0};
    uint64_t process{0};
};

CpuTimes read_cpu_times() noexcept {
    CpuTimes t;
    FILETIME idle{}, kernel{}, user{}, created{}, exited{}, pk{}, pu{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        t.idle = to_u64(idle);
        t.total = to_u64(kernel) + to_u64(user); // kernel time includes idle time
    }
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &pk, &pu)) {
        t.process = to_u64(pk) + to_u64(pu);
    }
    return t;
}

std::string memory_integrity_setting() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    const LSTATUS st = RegGetValueW(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity",
        L"Enabled", RRF_RT_REG_DWORD, nullptr, &value, &size);
    if (st != ERROR_SUCCESS) return "not set";
    return value != 0 ? "on" : "off";
}

struct CoreStats {
    uint64_t samples{0};
    uint64_t events{0};
    uint64_t second_samples{0};
    uint64_t min_samples_per_second{UINT64_MAX};
    uint64_t last_qpc{0};
    uint64_t longest_silence{0};
};

struct PhaseResult {
    bool ok{false};
    double system_busy_pct{0.0};
    double process_pct{0.0};
    uint64_t ring_drops{0};
    uint32_t events_lost{0};
    uint32_t buffers_lost{0};
    std::vector<CoreStats> cores;
};

PhaseResult run_phase(bool samples_on, DWORD core_count, uint64_t qpc_freq) {
    PhaseResult result;
    result.cores.resize(core_count);

    stuttometer::EtwSessionConfig cfg = stuttometer::session_helpers::make_etw_config("standard", true);
    cfg.enable_kernel_profile = samples_on;
    stuttometer::FlightRecorder recorder(stuttometer::compute_recommended_buffer_slots(cfg, 65536U));
    stuttometer::TriggerConfig trigger_cfg;
    stuttometer::TriggerEngine engine(trigger_cfg, qpc_freq);
    stuttometer::EtwSessionManager session(recorder, engine, cfg);
    session.prime_sync_time();
    const auto started = session.start();
    if (started == stuttometer::SessionStartResult::FAILED ||
        started == stuttometer::SessionStartResult::DEGRADED_USER_ONLY) {
        std::cout << "\nCould not start the kernel trace (error " << session.kernel_start_error() << ").\n";
        session.stop();
        return result;
    }

    Sleep(SETTLE_SECONDS * 1000);
    const uint64_t lag = static_cast<uint64_t>(SNAPSHOT_LAG_MS / 1000.0 * static_cast<double>(qpc_freq));
    const uint32_t lost_events_start = session.events_lost();
    const uint32_t lost_buffers_start = session.buffers_lost();
    const CpuTimes cpu_start = read_cpu_times();
    uint64_t from = stuttometer::get_current_qpc() - lag;
    for (auto& c : result.cores) c.last_qpc = from;

    std::vector<stuttometer::EtwEventRecord> events;
    for (int s = 0; s < MEASURE_SECONDS; ++s) {
        Sleep(1000);
        session.flush_buffers();
        const uint64_t to = stuttometer::get_current_qpc() - lag;
        uint64_t drops = 0;
        recorder.snapshot(from, to, events, &drops);
        result.ring_drops += drops;
        std::sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
            return a.qpc_timestamp < b.qpc_timestamp;
        });
        for (auto& c : result.cores) c.second_samples = 0;
        for (const auto& ev : events) {
            if (ev.cpu_index >= result.cores.size()) continue;
            auto& c = result.cores[ev.cpu_index];
            ++c.events;
            if (ev.category == static_cast<uint16_t>(stuttometer::EventCategory::PROFILE)) {
                ++c.samples;
                ++c.second_samples;
            }
            if (ev.qpc_timestamp > c.last_qpc) {
                c.longest_silence = std::max(c.longest_silence, ev.qpc_timestamp - c.last_qpc);
                c.last_qpc = ev.qpc_timestamp;
            }
        }
        for (auto& c : result.cores) {
            c.min_samples_per_second = std::min(c.min_samples_per_second, c.second_samples);
        }
        from = to + 1;
    }
    for (auto& c : result.cores) {
        if (from > c.last_qpc) c.longest_silence = std::max(c.longest_silence, from - c.last_qpc);
    }

    const CpuTimes cpu_end = read_cpu_times();
    const double total = static_cast<double>(cpu_end.total - cpu_start.total);
    if (total > 0.0) {
        result.system_busy_pct = 100.0 * (1.0 - static_cast<double>(cpu_end.idle - cpu_start.idle) / total);
        result.process_pct = 100.0 * static_cast<double>(cpu_end.process - cpu_start.process) / total;
    }
    result.events_lost = session.events_lost() - lost_events_start;
    result.buffers_lost = session.buffers_lost() - lost_buffers_start;
    session.stop();
    result.ok = true;
    return result;
}

void print_phase(std::ostream& os, int round, bool samples_on, const PhaseResult& r, uint64_t qpc_freq) {
    os << "Round " << round << ", samples " << (samples_on ? "ON " : "OFF")
       << std::fixed << std::setprecision(2)
       << " | whole PC busy " << r.system_busy_pct << "%"
       << " | this tool " << r.process_pct << "%"
       << " | events lost " << r.events_lost
       << " | buffers lost " << r.buffers_lost
       << " | ring drops " << r.ring_drops << "\n";
    for (size_t i = 0; i < r.cores.size(); ++i) {
        const auto& c = r.cores[i];
        os << "  core " << std::setw(2) << i
           << "  events/s " << std::setw(8) << static_cast<double>(c.events) / MEASURE_SECONDS
           << "  samples/s " << std::setw(8) << static_cast<double>(c.samples) / MEASURE_SECONDS
           << "  fewest in a second " << std::setw(5) << c.min_samples_per_second
           << "  longest silence " << std::setw(9)
           << 1000.0 * static_cast<double>(c.longest_silence) / static_cast<double>(qpc_freq) << " ms\n";
    }
    os << "\n";
}

int run() {
    std::cout << "Stuttometer CPU sample test\n\n"
              << "This takes about 10 minutes. It only measures; it changes no settings.\n"
              << "Close Stuttometer first if it is running.\n\n"
              << "  1 = idle test (start it, then leave the PC alone)\n"
              << "  2 = game test (start it, then play normally)\n\n"
              << "Type 1 or 2 and press Enter: ";
    std::string choice;
    std::getline(std::cin, choice);
    if (choice != "1" && choice != "2") {
        std::cout << "Please run it again and type 1 or 2.\n";
        return 1;
    }
    const std::string mode = (choice == "1") ? "idle" : "game";

    if (!stuttometer::enable_system_profile_privilege()) {
        std::cout << "Warning: could not enable the system profile privilege.\n";
    }
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    const uint64_t qpc_freq = stuttometer::get_qpc_frequency();
    const DWORD core_count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

    std::ostringstream report;
    report << "Stuttometer CPU sample test: " << mode << "\n"
           << "Logical cores: " << core_count << "\n"
           << "Memory Integrity setting: " << memory_integrity_setting() << "\n\n";

    double busy[2]{};
    double process[2]{};
    for (int round = 1; round <= ROUNDS; ++round) {
        for (const bool samples_on : {false, true}) {
            std::cout << "Round " << round << " of " << ROUNDS << ", samples "
                      << (samples_on ? "on" : "off") << "...\n" << std::flush;
            const PhaseResult r = run_phase(samples_on, core_count, qpc_freq);
            if (!r.ok) return 1;
            busy[samples_on ? 1 : 0] += r.system_busy_pct / ROUNDS;
            process[samples_on ? 1 : 0] += r.process_pct / ROUNDS;
            print_phase(report, round, samples_on, r, qpc_freq);
        }
    }
    report << std::fixed << std::setprecision(2)
           << "AVERAGE  whole PC busy: off " << busy[0] << "%, on " << busy[1]
           << "%, difference " << (busy[1] - busy[0]) << " points\n"
           << "AVERAGE  this tool:     off " << process[0] << "%, on " << process[1]
           << "%, difference " << (process[1] - process[0]) << " points\n";

    wchar_t exe_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    const std::filesystem::path out_path =
        std::filesystem::path(exe_path).parent_path() / ("stall_probe_" + mode + ".txt");
    std::ofstream out(out_path, std::ios::binary);
    out << report.str();
    out.close();
    if (!out) {
        std::cout << "\nCould not save the file, so here are the results:\n\n" << report.str();
        return 1;
    }
    std::wcout << L"\nDone. Results saved to:\n" << out_path.wstring() << L"\n";
    return 0;
}

} // namespace

int main() {
    int code = 1;
    try {
        code = run();
    } catch (const std::exception& e) {
        std::cout << "\nError: " << e.what() << "\n";
    }
    std::cout << "\nPress Enter to close.";
    std::string line;
    std::getline(std::cin, line);
    return code;
}
