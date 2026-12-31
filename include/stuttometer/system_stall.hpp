#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace stuttometer {

// A time during which the detector thread did not run.
struct SystemStall {
    uint64_t start_qpc{0};
    uint64_t end_qpc{0};
};

// Decides which gaps between detector wakes are stalls: 50 ms to 5,000 ms, both included.
// on_wake: detector thread only. on_suspend/on_resume: any thread.
class StallGate {
public:
    explicit StallGate(uint64_t qpc_freq) noexcept;

    std::optional<SystemStall> on_wake(uint64_t now_qpc) noexcept;
    void on_suspend() noexcept;
    void on_resume(uint64_t now_qpc) noexcept;

    // Gaps over 5,000 ms that no suspend or resume explains.
    uint64_t too_long_count() const noexcept;

private:
    const uint64_t min_ticks_;
    const uint64_t max_ticks_;
    const uint64_t grace_ticks_;

    uint64_t last_wake_qpc_{0};  // detector thread only
    bool has_last_wake_{false};  // detector thread only

    std::atomic<bool> suspended_{false};
    std::atomic<bool> suspend_seen_{false};  // a suspend notice since the last wake
    std::atomic<uint64_t> grace_end_qpc_{0};  // 0 until the first resume
    std::atomic<uint64_t> too_long_count_{0};
};

// Hands stalls from the detector thread to the session loop: one writer, one reader, no locks.
class SystemStallQueue {
public:
    bool push(const SystemStall& s) noexcept;  // false when full, and counts it
    std::optional<SystemStall> peek() const noexcept;
    void pop() noexcept;
    uint64_t overflow_count() const noexcept;

private:
    static constexpr uint64_t CAPACITY = 16;

    std::array<SystemStall, CAPACITY> slots_{};
    std::atomic<uint64_t> head_{0};  // items popped, written by the reader
    std::atomic<uint64_t> tail_{0};  // items pushed, written by the writer
    std::atomic<uint64_t> overflow_count_{0};

    static_assert(std::atomic<uint64_t>::is_always_lock_free);
};

// Events and buffers the trace has lost since it started.
struct LossCounts {
    uint32_t events{0};
    uint32_t buffers{0};
};

// The last 16 loss count samples, to tell how much was lost after a given time. Session loop only.
class LossHistory {
public:
    void record(uint64_t qpc, LossCounts c) noexcept;

    // Compares with the newest sample at or before from_qpc, or the oldest kept if none is that old.
    // Returns `now` with no samples, or when either count went down.
    LossCounts lost_since(uint64_t from_qpc, LossCounts now) const noexcept;

private:
    struct Sample {
        uint64_t qpc{0};
        LossCounts counts{};
    };
    static constexpr size_t CAPACITY = 16;

    std::array<Sample, CAPACITY> samples_{};
    size_t next_{0};
    size_t size_{0};
};

}  // namespace stuttometer
