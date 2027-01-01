#include "stuttometer/internal/system_stall_monitor.hpp"
#include "stuttometer/privilege_utils.hpp"

#include <windows.h>
#include <powrprof.h>

#include <exception>
#include <iostream>

namespace stuttometer {
namespace {

// Ties the calling thread to one logical core, counted across all processor groups.
bool pin_current_thread(DWORD core) noexcept {
    const WORD groups = GetActiveProcessorGroupCount();
    DWORD first = 0;
    for (WORD group = 0; group < groups; ++group) {
        const DWORD count = GetActiveProcessorCount(group);
        if (core < first + count) {
            GROUP_AFFINITY affinity{};
            affinity.Group = group;
            affinity.Mask = static_cast<KAFFINITY>(1) << (core - first);
            return SetThreadGroupAffinity(GetCurrentThread(), &affinity, nullptr) != FALSE;
        }
        first += count;
    }
    return false;
}

// Runs on any thread, until unregistering returns. `context` is the StallGate.
ULONG CALLBACK on_power_event(PVOID context, ULONG type, PVOID /*setting*/) {
    auto* gate = static_cast<StallGate*>(context);
    if (type == PBT_APMSUSPEND) {
        gate->on_suspend();
    } else if (type == PBT_APMRESUMEAUTOMATIC) {
        // PBT_APMRESUMESUSPEND is ignored: it comes later, on the first user input, and would hide real stalls.
        gate->on_resume(get_current_qpc());
    }
    return ERROR_SUCCESS;
}

}  // namespace

SystemStallMonitor::SystemStallMonitor(uint64_t qpc_freq, bool heartbeat_on)
    : heartbeat_on_(heartbeat_on), gate_(qpc_freq) {}

SystemStallMonitor::~SystemStallMonitor() {
    stop();
}

void SystemStallMonitor::start() {
    if (start_qpc_ != 0 || stop_.load(std::memory_order_relaxed)) return;

    // Before the detector, so that no suspend is missed.
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{on_power_event, &gate_};
    const DWORD error = PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &params, &power_notify_);
    if (error != ERROR_SUCCESS) {
        power_notify_ = nullptr;
        std::cerr << "[STALL] Warning: No sleep notices (error " << error
                  << "). A short sleep may be reported as a system stall.\n";
    }

    start_qpc_ = get_current_qpc();
    try {
        detector_ = std::thread([this] { detect(); });
    } catch (const std::exception&) {
        start_qpc_ = 0;
        stop();
        return;
    }
    if (heartbeat_on_) start_heartbeats();
}

void SystemStallMonitor::start_heartbeats() noexcept {
    const DWORD core_count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    try {
        heartbeats_.reserve(core_count);
        std::vector<Core> cores(core_count);
        cores_.swap(cores);
    } catch (const std::exception&) {
        return;  // no core has a heartbeat, so none is judged
    }
    for (DWORD i = 0; i < core_count; ++i) {
        try {
            heartbeats_.emplace_back([this, i] { beat(i); });
        } catch (const std::exception&) {
            // This core stays unpinned and without beats. The others carry on.
        }
    }
}

void SystemStallMonitor::stop() noexcept {
    if (power_notify_ != nullptr) {
        PowerUnregisterSuspendResumeNotification(power_notify_);
        power_notify_ = nullptr;
    }
    stop_.store(true, std::memory_order_relaxed);
    if (detector_.joinable()) detector_.join();
    for (std::thread& heartbeat : heartbeats_) {
        if (heartbeat.joinable()) heartbeat.join();
    }
}

std::vector<CoreBeats> SystemStallMonitor::beats_since(uint64_t from_qpc) const {
    std::vector<CoreBeats> result;
    result.reserve(cores_.size());
    for (const Core& core : cores_) {
        result.push_back({core.pinned.load(std::memory_order_relaxed), core.beats.since(from_qpc)});
    }
    return result;
}

// The thread functions below must not allocate, lock or log.

void SystemStallMonitor::detect() noexcept {
    // Without the priority, a busy PC can delay this thread. The heartbeats then show that the cores kept running.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!stop_.load(std::memory_order_relaxed)) {
        if (const auto stall = gate_.on_wake(get_current_qpc())) queue_.push(*stall);
        if (const auto pause = gate_.take_too_long()) ignored_pauses_.push(*pause);
        Sleep(1);
    }
}

void SystemStallMonitor::beat(uint32_t core_index) noexcept {
    Core& core = cores_[core_index];
    const bool prioritized = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != FALSE;
    core.pinned.store(pin_current_thread(core_index) && prioritized, std::memory_order_relaxed);
    while (!stop_.load(std::memory_order_relaxed)) {
        core.beats.record(get_current_qpc());
        Sleep(1);
    }
}

}  // namespace stuttometer
