#include "stuttometer/system_stall.hpp"

namespace stuttometer {

StallGate::StallGate(uint64_t qpc_freq) noexcept
    : min_ticks_((qpc_freq + 19) / 20),  // 50 ms, rounded up to a whole tick
      max_ticks_(qpc_freq * 5),
      grace_ticks_(qpc_freq * 2) {}

std::optional<SystemStall> StallGate::on_wake(uint64_t now_qpc) noexcept {
    const uint64_t last = last_wake_qpc_;
    const bool has_last = has_last_wake_;
    last_wake_qpc_ = now_qpc;
    has_last_wake_ = true;

    // Read suspended_ first: once it reads false, the grace end that on_resume stored is visible.
    const bool suspended = suspended_.load(std::memory_order_acquire);
    const bool suspend_seen = suspend_seen_.exchange(false, std::memory_order_acq_rel);
    const uint64_t grace_end = grace_end_qpc_.load(std::memory_order_acquire);

    if (!has_last || suspended || suspend_seen) return std::nullopt;
    // Drop gaps that end in the grace period, and gaps that started before the resume.
    if (grace_end != 0 && (now_qpc <= grace_end || last < grace_end - grace_ticks_)) return std::nullopt;

    const uint64_t gap = now_qpc > last ? now_qpc - last : 0;
    if (gap < min_ticks_) return std::nullopt;
    if (gap > max_ticks_) {
        too_long_count_.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }
    return SystemStall{last, now_qpc};
}

void StallGate::on_suspend() noexcept {
    suspend_seen_.store(true, std::memory_order_release);
    suspended_.store(true, std::memory_order_release);
}

void StallGate::on_resume(uint64_t now_qpc) noexcept {
    grace_end_qpc_.store(now_qpc + grace_ticks_, std::memory_order_release);
    suspended_.store(false, std::memory_order_release);
}

uint64_t StallGate::too_long_count() const noexcept {
    return too_long_count_.load(std::memory_order_relaxed);
}

bool SystemStallQueue::push(const SystemStall& s) noexcept {
    const uint64_t tail = tail_.load(std::memory_order_relaxed);
    if (tail - head_.load(std::memory_order_acquire) == CAPACITY) {
        overflow_count_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    slots_[tail % CAPACITY] = s;
    tail_.store(tail + 1, std::memory_order_release);
    return true;
}

std::optional<SystemStall> SystemStallQueue::peek() const noexcept {
    const uint64_t head = head_.load(std::memory_order_relaxed);
    if (head == tail_.load(std::memory_order_acquire)) return std::nullopt;
    return slots_[head % CAPACITY];
}

void SystemStallQueue::pop() noexcept {
    const uint64_t head = head_.load(std::memory_order_relaxed);
    if (head == tail_.load(std::memory_order_acquire)) return;
    head_.store(head + 1, std::memory_order_release);
}

uint64_t SystemStallQueue::overflow_count() const noexcept {
    return overflow_count_.load(std::memory_order_relaxed);
}

void LossHistory::record(uint64_t qpc, LossCounts c) noexcept {
    samples_[next_] = {qpc, c};
    next_ = (next_ + 1) % CAPACITY;
    if (size_ < CAPACITY) ++size_;
}

LossCounts LossHistory::lost_since(uint64_t from_qpc, LossCounts now) const noexcept {
    if (size_ == 0) return now;

    // Walk back from the newest sample, stopping at the first one old enough.
    size_t index = next_;
    for (size_t i = 0; i < size_; ++i) {
        index = (index + CAPACITY - 1) % CAPACITY;
        if (samples_[index].qpc <= from_qpc) break;
    }

    const LossCounts& base = samples_[index].counts;
    if (now.events < base.events || now.buffers < base.buffers) return now;
    return {now.events - base.events, now.buffers - base.buffers};
}

}  // namespace stuttometer
