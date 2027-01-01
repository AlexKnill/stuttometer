#pragma once

#include "stuttometer/system_stall.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace stuttometer {

// The latest beats of one core: one writer that never waits, any number of readers.
class BeatRing {
public:
    static constexpr uint64_t CAPACITY = 16'384;  // over 16 seconds, even at 1,000 beats a second

    void record(uint64_t qpc) noexcept {
        const uint64_t count = count_.load(std::memory_order_relaxed);
        slots_[count % CAPACITY].store(qpc, std::memory_order_release);
        count_.store(count + 1, std::memory_order_release);
    }

    // The beats at or after from_qpc, sorted. At most CAPACITY - 1, since the oldest slot may be in use by the writer.
    std::vector<uint64_t> since(uint64_t from_qpc) const {
        std::vector<uint64_t> beats;
        // From newest to oldest, until a beat is too old or the writer has reached its slot again.
        for (uint64_t i = count_.load(std::memory_order_acquire); i-- > 0;) {
            const uint64_t qpc = slots_[i % CAPACITY].load(std::memory_order_acquire);
            // If the slot held a newer beat, the acquire above makes this load see at least i + CAPACITY.
            if (count_.load(std::memory_order_relaxed) >= i + CAPACITY || qpc < from_qpc) break;
            beats.push_back(qpc);
        }
        std::reverse(beats.begin(), beats.end());
        return beats;
    }

private:
    std::array<std::atomic<uint64_t>, CAPACITY> slots_{};
    std::atomic<uint64_t> count_{0};  // beats recorded since the start

    static_assert(std::atomic<uint64_t>::is_always_lock_free);
};

// Owns the detector thread, which finds stalls, and one heartbeat thread per logical core.
// start() and stop() belong to the owner's thread, and so does reading queue() and ignored_pauses().
class SystemStallMonitor {
public:
    SystemStallMonitor(uint64_t qpc_freq, bool heartbeat_on);
    ~SystemStallMonitor();  // stops and joins every thread

    SystemStallMonitor(const SystemStallMonitor&) = delete;
    SystemStallMonitor& operator=(const SystemStallMonitor&) = delete;

    // Never throws. If the detector cannot start, nothing runs and start_qpc() stays 0.
    // A core whose heartbeat cannot start, be pinned or be prioritized reports pinned = false.
    // Does nothing once started or stopped: a monitor runs once.
    void start();
    void stop() noexcept;  // safe to call twice

    SystemStallQueue& queue() noexcept { return queue_; }
    SystemStallQueue& ignored_pauses() noexcept { return ignored_pauses_; }  // gaps over 5 seconds, not stalls
    uint64_t start_qpc() const noexcept { return start_qpc_; }  // when detection began, 0 if it did not
    bool heartbeat_on() const noexcept { return heartbeat_on_; }
    uint64_t too_long_count() const noexcept { return gate_.too_long_count(); }

    // One entry per logical core, in system-wide order. Empty when the heartbeat is off. Safe while running.
    std::vector<CoreBeats> beats_since(uint64_t from_qpc) const;

private:
    struct alignas(64) Core {
        std::atomic<bool> pinned{false};  // to its core, at time-critical priority
        BeatRing beats;
    };

    void start_heartbeats() noexcept;
    void detect() noexcept;
    void beat(uint32_t core_index) noexcept;

    const bool heartbeat_on_;
    StallGate gate_;
    SystemStallQueue queue_;
    SystemStallQueue ignored_pauses_;
    uint64_t start_qpc_{0};
    std::vector<Core> cores_;  // fixed before the heartbeat threads start
    std::atomic<bool> stop_{false};
    void* power_notify_{nullptr};  // HPOWERNOTIFY
    std::thread detector_;
    std::vector<std::thread> heartbeats_;
};

}  // namespace stuttometer
