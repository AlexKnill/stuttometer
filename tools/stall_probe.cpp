// Throwaway measurement tool (phase 0 of the system stall trigger). Not part of the app.
// Runs Stuttometer's normal ETW capture with a per-core heartbeat off and on in turn. The
// heartbeat is one pinned thread per core that loops on Sleep(1) and notes the time.
// Reports the cost, the longest heartbeat gap per core, and every time all cores stopped together.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <powrprof.h>
#include <intrin.h>

#include "stuttometer/etw_session.hpp"
#include "stuttometer/flight_recorder.hpp"
#include "stuttometer/internal/session_helpers.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/trigger_engine.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int ROUNDS = 5;
constexpr int SETTLE_SECONDS = 5;
constexpr int MEASURE_SECONDS = 55;
constexpr double SNAPSHOT_LAG_MS = 500.0;
constexpr double STALL_MS = 50.0;      // same limit as the design
constexpr double BLOCK_MS = 200.0;     // self-test freeze length
constexpr size_t MAX_BEATS = 120000;   // enough for 1,000 beats/s for a whole phase
constexpr size_t MAX_LISTED = 20;

uint64_t to_u64(const FILETIME& ft) noexcept {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

double to_ms(uint64_t ticks, uint64_t freq) noexcept {
    return 1000.0 * static_cast<double>(ticks) / static_cast<double>(freq);
}

uint64_t from_ms(double ms, uint64_t freq) noexcept {
    return static_cast<uint64_t>(ms / 1000.0 * static_cast<double>(freq));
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

// ---- Display state (0 = off, 1 = on, 2 = dimmed, -1 = unknown) ----

std::atomic<int> g_display_state{-1};

ULONG CALLBACK on_power_setting(PVOID /*context*/, ULONG /*type*/, PVOID setting) {
    const auto* s = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (s != nullptr && s->DataLength >= sizeof(DWORD)) {
        g_display_state.store(static_cast<int>(s->Data[0]), std::memory_order_relaxed);
    }
    return ERROR_SUCCESS;
}

void watch_display() {
    static const GUID console_display_state = {
        0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};
    static DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{on_power_setting, nullptr};
    static HPOWERNOTIFY handle = nullptr; // kept until the process exits
    PowerSettingRegisterNotification(&console_display_state, DEVICE_NOTIFY_CALLBACK, &params, &handle);
}

void turn_display_off() {
    PostMessageW(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
}

// ---- Heartbeat ----

bool pin_current_thread(DWORD core) noexcept {
    const WORD groups = GetActiveProcessorGroupCount();
    DWORD first = 0;
    for (WORD g = 0; g < groups; ++g) {
        const DWORD count = GetActiveProcessorCount(g);
        if (core < first + count) {
            GROUP_AFFINITY affinity{};
            affinity.Group = g;
            affinity.Mask = static_cast<KAFFINITY>(1) << (core - first);
            return SetThreadGroupAffinity(GetCurrentThread(), &affinity, nullptr) != FALSE;
        }
        first += count;
    }
    return false;
}

class Heartbeat {
public:
    Heartbeat(DWORD core_count, int priority) : cores_(core_count) {
        for (DWORD i = 0; i < core_count; ++i) {
            cores_[i].beats.reserve(MAX_BEATS);
            threads_.emplace_back([this, i, priority] { beat(i, priority); });
        }
    }
    ~Heartbeat() { stop(); }
    Heartbeat(const Heartbeat&) = delete;
    Heartbeat& operator=(const Heartbeat&) = delete;

    void stop() {
        stop_.store(true, std::memory_order_relaxed);
        for (auto& t : threads_) {
            if (t.joinable()) t.join();
        }
    }
    // Read these only after stop().
    const std::vector<uint64_t>& beats(size_t core) const { return cores_[core].beats; }
    bool all_pinned() const {
        return std::all_of(cores_.begin(), cores_.end(), [](const Core& c) { return c.pinned; });
    }

private:
    struct alignas(64) Core {
        std::vector<uint64_t> beats;
        bool pinned{false};
    };

    void beat(DWORD core, int priority) {
        auto& c = cores_[core];
        c.pinned = pin_current_thread(core) && SetThreadPriority(GetCurrentThread(), priority) != FALSE;
        while (!stop_.load(std::memory_order_relaxed)) {
            Sleep(1);
            if (c.beats.size() < MAX_BEATS) c.beats.push_back(stuttometer::get_current_qpc());
        }
    }

    std::vector<Core> cores_;
    std::vector<std::thread> threads_;
    std::atomic<bool> stop_{false};
};

struct Gap {
    uint64_t start{0};
    uint64_t end{0};
    uint64_t length() const noexcept { return end - start; }
};

struct GapStats {
    uint64_t count{0};   // times inside the window
    Gap longest;
    std::vector<Gap> stalls; // gaps of STALL_MS or more
};

// `times` must be sorted. The window edges count as marks, so a source that never fires shows up.
GapStats find_gaps(const std::vector<uint64_t>& times, uint64_t from, uint64_t to, uint64_t freq) {
    GapStats s;
    const uint64_t limit = from_ms(STALL_MS, freq);
    uint64_t last = from;
    const auto close_gap = [&](uint64_t t) {
        const Gap g{last, t};
        if (g.length() > s.longest.length()) s.longest = g;
        if (g.length() >= limit) s.stalls.push_back(g);
        last = t;
    };
    for (auto it = std::lower_bound(times.begin(), times.end(), from); it != times.end() && *it <= to; ++it) {
        ++s.count;
        close_gap(*it);
    }
    close_gap(to);
    return s;
}

std::vector<uint64_t> merge_beats(const Heartbeat& hb, size_t core_count) {
    std::vector<uint64_t> all;
    for (size_t i = 0; i < core_count; ++i) {
        all.insert(all.end(), hb.beats(i).begin(), hb.beats(i).end());
    }
    std::sort(all.begin(), all.end());
    return all;
}

// ---- Capture (the same ETW setup the app uses today, without CPU samples) ----

struct Mark {
    uint64_t qpc;
    uint32_t core;
    bool sample;
};

struct Capture {
    stuttometer::EtwSessionConfig cfg;
    stuttometer::FlightRecorder recorder;
    stuttometer::TriggerConfig trigger_cfg;
    stuttometer::TriggerEngine engine;
    stuttometer::EtwSessionManager session;
    std::vector<stuttometer::EtwEventRecord> scratch;
    uint64_t ring_drops{0};

    static stuttometer::EtwSessionConfig make_config(bool samples_on) {
        auto c = stuttometer::session_helpers::make_etw_config("standard", true);
        c.enable_kernel_profile = samples_on;
        return c;
    }

    explicit Capture(uint64_t qpc_freq, bool samples_on = false)
        : cfg(make_config(samples_on)),
          recorder(stuttometer::compute_recommended_buffer_slots(cfg, 65536U)),
          engine(trigger_cfg, qpc_freq),
          session(recorder, engine, cfg) {}

    bool start() {
        session.prime_sync_time();
        const auto started = session.start();
        if (started == stuttometer::SessionStartResult::FAILED ||
            started == stuttometer::SessionStartResult::DEGRADED_USER_ONLY) {
            std::cout << "\nCould not start the kernel trace (error " << session.kernel_start_error() << ").\n";
            session.stop();
            return false;
        }
        return true;
    }

    void collect(uint64_t from, uint64_t to, std::vector<Mark>& out) {
        uint64_t drops = 0;
        recorder.snapshot(from, to, scratch, &drops);
        ring_drops += drops;
        for (const auto& ev : scratch) {
            out.push_back({ev.qpc_timestamp, static_cast<uint32_t>(ev.cpu_index),
                           ev.category == static_cast<uint16_t>(stuttometer::EventCategory::PROFILE)});
        }
    }
};

std::vector<uint64_t> sorted_times(std::vector<Mark>& marks) {
    std::sort(marks.begin(), marks.end(), [](const Mark& a, const Mark& b) { return a.qpc < b.qpc; });
    std::vector<uint64_t> times;
    times.reserve(marks.size());
    for (const auto& m : marks) times.push_back(m.qpc);
    return times;
}

// Windows events recorded strictly inside a gap, and how many cores they came from.
std::pair<uint64_t, size_t> events_inside(const std::vector<Mark>& sorted, const Gap& g) {
    uint64_t events = 0;
    std::set<uint32_t> cores;
    auto it = std::upper_bound(sorted.begin(), sorted.end(), g.start,
                               [](uint64_t v, const Mark& m) { return v < m.qpc; });
    for (; it != sorted.end() && it->qpc < g.end; ++it) {
        ++events;
        cores.insert(it->core);
    }
    return {events, cores.size()};
}

// ---- Measured phase ----

struct CpuUse {
    uint64_t idle{0};
    uint64_t total{0};
    uint64_t process_cycles{0};
    uint64_t tsc{0};
};

CpuUse read_cpu_use() noexcept {
    CpuUse u;
    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        u.idle = to_u64(idle);
        u.total = to_u64(kernel) + to_u64(user); // kernel time includes idle time
    }
    // Cycles, because tick-based CPU times can miss threads that only run for a moment on each tick.
    ULONG64 cycles = 0;
    if (QueryProcessCycleTime(GetCurrentProcess(), &cycles)) u.process_cycles = cycles;
    u.tsc = __rdtsc();
    return u;
}

struct PhaseResult {
    bool ok{false};
    double system_busy_pct{0.0};
    double process_pct{0.0};
    uint64_t all_core_stalls{0};
};

PhaseResult run_phase(std::ostream& os, int round, bool heartbeat_on, bool screen_off,
                      DWORD core_count, uint64_t qpc_freq) {
    PhaseResult result;
    if (screen_off && g_display_state.load(std::memory_order_relaxed) != 0) turn_display_off();

    Capture cap(qpc_freq);
    if (!cap.start()) return result;
    std::unique_ptr<Heartbeat> hb;
    if (heartbeat_on) hb = std::make_unique<Heartbeat>(core_count, THREAD_PRIORITY_TIME_CRITICAL);

    Sleep(SETTLE_SECONDS * 1000);
    const uint64_t lag = from_ms(SNAPSHOT_LAG_MS, qpc_freq);
    const uint32_t lost_events_start = cap.session.events_lost();
    const uint32_t lost_buffers_start = cap.session.buffers_lost();
    const CpuUse use_start = read_cpu_use();
    const uint64_t begin = stuttometer::get_current_qpc() - lag;
    uint64_t from = begin;
    uint64_t to = begin;
    int display_off_seconds = 0;
    std::vector<Mark> marks;
    marks.reserve(1U << 20U);
    for (int s = 0; s < MEASURE_SECONDS; ++s) {
        Sleep(1000);
        cap.session.flush_buffers();
        to = stuttometer::get_current_qpc() - lag;
        cap.collect(from, to, marks);
        from = to + 1;
        if (g_display_state.load(std::memory_order_relaxed) == 0) ++display_off_seconds;
    }
    const CpuUse use_end = read_cpu_use();
    const uint32_t events_lost = cap.session.events_lost() - lost_events_start;
    const uint32_t buffers_lost = cap.session.buffers_lost() - lost_buffers_start;
    if (hb) hb->stop();
    cap.session.stop();

    const double total = static_cast<double>(use_end.total - use_start.total);
    if (total > 0.0) {
        result.system_busy_pct = 100.0 * (1.0 - static_cast<double>(use_end.idle - use_start.idle) / total);
    }
    const double cycles = static_cast<double>(use_end.tsc - use_start.tsc) * static_cast<double>(core_count);
    if (cycles > 0.0) {
        result.process_pct = 100.0 * static_cast<double>(use_end.process_cycles - use_start.process_cycles) / cycles;
    }

    const std::vector<uint64_t> event_times = sorted_times(marks);
    const GapStats events = find_gaps(event_times, begin, to, qpc_freq);

    os << "Round " << round << ", heartbeat " << (heartbeat_on ? "ON " : "OFF")
       << " | whole PC busy " << result.system_busy_pct << "%"
       << " | this tool " << std::setprecision(3) << result.process_pct << std::setprecision(2) << "%"
       << " | screen off " << display_off_seconds << " of " << MEASURE_SECONDS << " s"
       << " | events lost " << events_lost
       << " | buffers lost " << buffers_lost
       << " | ring drops " << cap.ring_drops << "\n"
       << "  Windows events, all cores: longest silence " << to_ms(events.longest.length(), qpc_freq)
       << " ms, silences of 50 ms or more: " << events.stalls.size() << "\n";

    if (hb) {
        const double seconds = static_cast<double>(to - begin) / static_cast<double>(qpc_freq);
        if (!hb->all_pinned()) os << "  WARNING: at least one heartbeat could not be tied to its core.\n";
        for (DWORD i = 0; i < core_count; ++i) {
            const GapStats g = find_gaps(hb->beats(i), begin, to, qpc_freq);
            os << "  core " << std::setw(2) << i
               << "  beats/s " << std::setw(7) << static_cast<double>(g.count) / seconds
               << "  longest gap " << std::setw(8) << to_ms(g.longest.length(), qpc_freq) << " ms"
               << "  gaps of 50 ms or more " << g.stalls.size() << "\n";
        }
        const GapStats all = find_gaps(merge_beats(*hb, core_count), begin, to, qpc_freq);
        result.all_core_stalls = all.stalls.size();
        os << "  ALL CORES STOPPED TOGETHER (50 ms or more): " << all.stalls.size()
           << " times | longest gap with no beat from any core "
           << to_ms(all.longest.length(), qpc_freq) << " ms\n";
        for (size_t i = 0; i < std::min(all.stalls.size(), MAX_LISTED); ++i) {
            const auto [count, cores] = events_inside(marks, all.stalls[i]);
            os << "    at " << to_ms(all.stalls[i].start - begin, qpc_freq) / 1000.0 << " s: "
               << to_ms(all.stalls[i].length(), qpc_freq) << " ms, Windows events during it: "
               << count << " from " << cores << " cores\n";
        }
    }
    os << "\n";
    result.ok = true;
    return result;
}

// ---- Self-test: block cores on purpose and check the heartbeat sees exactly that ----

void block_core(DWORD core, HANDLE go, uint64_t ticks, std::atomic<int>& ready) {
    pin_current_thread(core);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    ready.fetch_add(1);
    WaitForSingleObject(go, INFINITE);
    const uint64_t end = stuttometer::get_current_qpc() + ticks;
    while (stuttometer::get_current_qpc() < end) YieldProcessor();
}

struct BlockTest {
    std::vector<DWORD> cores;
    Gap window;
    std::vector<Mark> marks;
};

bool run_self_test(std::ostream& os, DWORD core_count, uint64_t qpc_freq, bool samples_on) {
    Capture cap(qpc_freq, samples_on);
    if (!cap.start()) return false;
    // High class: the heartbeat runs at 13 and the blocker at 15, so the blocker always wins.
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    Heartbeat hb(core_count, THREAD_PRIORITY_NORMAL);
    Sleep(2000);

    std::vector<BlockTest> tests(static_cast<size_t>(core_count) + 1);
    for (DWORD i = 0; i < core_count; ++i) {
        tests[i].cores = {i};
        tests[core_count].cores.push_back(i);
    }
    const uint64_t ticks = from_ms(BLOCK_MS, qpc_freq);
    const uint64_t margin = from_ms(100.0, qpc_freq);
    for (auto& t : tests) {
        const HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (go == nullptr) break;
        std::atomic<int> ready{0};
        std::vector<std::thread> blockers;
        for (const DWORD core : t.cores) {
            blockers.emplace_back([core, go, ticks, &ready] { block_core(core, go, ticks, ready); });
        }
        while (ready.load() < static_cast<int>(t.cores.size())) Sleep(1);
        Sleep(200);
        t.window.start = stuttometer::get_current_qpc() - margin;
        SetEvent(go);
        for (auto& b : blockers) b.join();
        t.window.end = stuttometer::get_current_qpc() + margin;
        CloseHandle(go);
        Sleep(700);
        cap.session.flush_buffers();
        Sleep(100);
        cap.collect(t.window.start, t.window.end, t.marks);
    }
    hb.stop();
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    cap.session.stop();

    os << "SELF-TEST: each core blocked for " << BLOCK_MS << " ms, then all cores at once.\n"
       << "Windows interrupts still run, so this imitates a busy program, not a firmware freeze.\n";
    if (!hb.all_pinned()) os << "  WARNING: at least one heartbeat could not be tied to its core.\n";
    const std::vector<uint64_t> merged = merge_beats(hb, core_count);
    for (auto& t : tests) {
        if (t.window.end == 0) {
            os << "  a block could not be started\n";
            continue;
        }
        sorted_times(t.marks);
        double shortest_blocked = 1e9;
        double longest_other = 0.0;
        for (DWORD i = 0; i < core_count; ++i) {
            const double gap = to_ms(
                find_gaps(hb.beats(i), t.window.start, t.window.end, qpc_freq).longest.length(), qpc_freq);
            if (std::find(t.cores.begin(), t.cores.end(), i) != t.cores.end()) {
                shortest_blocked = std::min(shortest_blocked, gap);
            } else {
                longest_other = std::max(longest_other, gap);
            }
        }
        const Gap together = find_gaps(merged, t.window.start, t.window.end, qpc_freq).longest;
        const auto [count, cores] = events_inside(t.marks, together);
        if (t.cores.size() == 1) {
            os << "  blocked core " << std::setw(2) << t.cores[0]
               << ": its gap " << std::setw(7) << shortest_blocked
               << " ms, longest on any other core " << std::setw(7) << longest_other << " ms";
        } else {
            os << "  blocked ALL cores: shortest gap on any core " << shortest_blocked << " ms";
        }
        os << ", no beat from any core for " << to_ms(together.length(), qpc_freq) << " ms ("
           << count << " Windows events from " << cores << " cores in that time)\n";
        if (samples_on) {
            std::vector<uint64_t> per_core(core_count, 0);
            for (const auto& m : t.marks) {
                if (m.sample && m.core < core_count && m.qpc > together.start && m.qpc < together.end) ++per_core[m.core];
            }
            if (t.cores.size() > 1) {
                os << "    CPU samples while all cores were blocked, per core:";
                for (const uint64_t n : per_core) os << " " << n;
                os << "\n";
            }
        }
    }
    os << "\n";
    return true;
}

// ---- Samples check: how quiet is a healthy PC once CPU samples are counted too? ----

bool run_sample_baseline(std::ostream& os, DWORD core_count, uint64_t qpc_freq) {
    Capture cap(qpc_freq, true);
    if (!cap.start()) return false;
    Heartbeat hb(core_count, THREAD_PRIORITY_TIME_CRITICAL);
    Sleep(SETTLE_SECONDS * 1000);
    const uint64_t lag = from_ms(SNAPSHOT_LAG_MS, qpc_freq);
    const uint64_t begin = stuttometer::get_current_qpc() - lag;
    uint64_t from = begin;
    uint64_t to = begin;
    int off_seconds = 0;
    constexpr int seconds = 30;
    std::vector<Mark> marks;
    for (int i = 0; i < seconds; ++i) {
        Sleep(1000);
        cap.session.flush_buffers();
        to = stuttometer::get_current_qpc() - lag;
        cap.collect(from, to, marks);
        from = to + 1;
        if (g_display_state.load(std::memory_order_relaxed) == 0) ++off_seconds;
    }
    hb.stop();
    cap.session.stop();
    const std::vector<uint64_t> times = sorted_times(marks);
    uint64_t samples = 0;
    uint64_t fewest = UINT64_MAX;
    const uint64_t second = from_ms(1000.0, qpc_freq);
    std::vector<uint64_t> per_second(static_cast<size_t>((to - begin) / second) + 1, 0);
    for (const auto& m : marks) {
        if (!m.sample) continue;
        ++samples;
        ++per_second[static_cast<size_t>((m.qpc - begin) / second)];
    }
    per_second.pop_back(); // the last second is partial
    for (const uint64_t n : per_second) fewest = std::min(fewest, n);
    const GapStats quiet = find_gaps(times, begin, to, qpc_freq);
    const GapStats beats = find_gaps(merge_beats(hb, core_count), begin, to, qpc_freq);
    os << "NORMAL RUNNING, samples and heartbeat on, " << seconds << " s | screen off " << off_seconds << " s"
       << " | events lost " << cap.session.events_lost() << " | ring drops " << cap.ring_drops << "\n"
       << "  samples per second, all cores: " << samples / static_cast<uint64_t>(seconds)
       << " | fewest in one second: " << fewest << "\n"
       << "  longest silence of events and samples together: " << to_ms(quiet.longest.length(), qpc_freq)
       << " ms | silences of 50 ms or more: " << quiet.stalls.size() << "\n"
       << "  all cores stopped together: " << beats.stalls.size() << " times | longest gap with no beat "
       << to_ms(beats.longest.length(), qpc_freq) << " ms\n\n";
    return true;
}

int run() {
    std::cout << "Stuttometer heartbeat test\n\n"
              << "This takes about 10 minutes. It only measures; it changes no settings.\n"
              << "Close Stuttometer first if it is running.\n\n"
              << "  1 = idle test (start it, then leave the PC alone)\n"
              << "      It first freezes the PC on purpose for a fifth of a second, to check itself.\n"
              << "  2 = game test (start it, then play normally)\n"
              << "  3 = screen-off test (it turns the screen off; do not touch the mouse or keyboard)\n"
              << "  4 = quick check, about 2 minutes (freezes the PC briefly, then turns the screen off)\n\n"
              << "Type 1, 2, 3 or 4 and press Enter: ";
    std::string choice;
    std::getline(std::cin, choice);
    if (choice != "1" && choice != "2" && choice != "3" && choice != "4") {
        std::cout << "Please run it again and type 1, 2, 3 or 4.\n";
        return 1;
    }
    const bool screen_off = choice == "3";
    const std::string mode = (choice == "1") ? "idle" : (choice == "2") ? "game" : (choice == "3") ? "screen_off" : "quick_check";

    if (!stuttometer::enable_system_profile_privilege()) {
        std::cout << "Warning: could not enable the system profile privilege.\n";
    }
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    watch_display();
    const uint64_t qpc_freq = stuttometer::get_qpc_frequency();
    const DWORD core_count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

    std::ostringstream report;
    report << std::fixed << std::setprecision(2)
           << "Stuttometer heartbeat test: " << mode << "\n"
           << "Logical cores: " << core_count << "\n"
           << "Memory Integrity setting: " << memory_integrity_setting() << "\n\n";

    if (screen_off) {
        std::cout << "\nThe screen turns off in 10 seconds. Come back in about 11 minutes and move the mouse.\n"
                  << "If you wake it early, it turns off again at the next step.\n" << std::flush;
        Sleep(10000);
    }
    if (mode == "idle") {
        std::cout << "\nSelf-test...\n" << std::flush;
        if (!run_self_test(report, core_count, qpc_freq, false)) return 1;
    }

    double busy[2]{};
    double process[2]{};
    std::vector<double> differences;
    uint64_t all_core_stalls = 0;
    for (int round = 1; round <= ROUNDS && mode != "quick_check"; ++round) {
        double round_busy[2]{};
        for (int step = 0; step < 2; ++step) {
            // Swap the order every round, so slow drift in the PC's own load cancels out.
            const bool heartbeat_on = (step == 1) == (round % 2 == 1);
            std::cout << "Round " << round << " of " << ROUNDS << ", heartbeat "
                      << (heartbeat_on ? "on" : "off") << "...\n" << std::flush;
            const PhaseResult r = run_phase(report, round, heartbeat_on, screen_off, core_count, qpc_freq);
            if (!r.ok) return 1;
            const int k = heartbeat_on ? 1 : 0;
            round_busy[k] = r.system_busy_pct;
            busy[k] += r.system_busy_pct / ROUNDS;
            process[k] += r.process_pct / ROUNDS;
            all_core_stalls += r.all_core_stalls;
        }
        differences.push_back(round_busy[1] - round_busy[0]);
    }
    if (mode == "quick_check") {
        for (const bool off : {false, true}) {
            if (off) {
                std::cout << "\nThe screen turns off in 5 seconds. Do not touch the mouse or keyboard for a minute.\n" << std::flush;
                Sleep(5000);
                turn_display_off();
                Sleep(5000);
            }
            std::cout << "Checking with the screen " << (off ? "off" : "on") << "...\n" << std::flush;
            report << "===== SCREEN " << (off ? "OFF" : "ON") << " =====\n";
            if (!run_sample_baseline(report, core_count, qpc_freq)) return 1;
            if (!run_self_test(report, core_count, qpc_freq, true)) return 1;
            report << "Screen was " << (g_display_state.load() == 0 ? "off" : "on") << " at the end of this part.\n\n";
        }
    } else {
        std::sort(differences.begin(), differences.end());
        report << "SUMMARY  whole PC busy: off " << busy[0] << "%, on " << busy[1]
               << "%, middle difference " << differences[differences.size() / 2] << " points\n"
               << std::setprecision(3)
               << "SUMMARY  this tool:     off " << process[0] << "%, on " << process[1]
               << "%, difference " << (process[1] - process[0]) << " points\n"
               << "SUMMARY  all cores stopped together: " << all_core_stalls << " times in "
               << ROUNDS * MEASURE_SECONDS << " seconds\n";
    }

    wchar_t exe_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    const std::filesystem::path out_path =
        std::filesystem::path(exe_path).parent_path() / ("heartbeat_" + mode + ".txt");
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
