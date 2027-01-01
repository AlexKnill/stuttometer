#include "stuttometer/system_stall.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace stuttometer {
namespace {

struct Span {
    uint64_t from{0};
    uint64_t to{0};

    uint64_t length() const noexcept { return to - from; }
};

// The longest stretch of [from, to] without a mark. The marks are sorted and inside [from, to].
Span longest_silence(const std::vector<uint64_t>& marks, uint64_t from, uint64_t to) noexcept {
    Span longest{from, from};
    uint64_t previous = from;
    for (const uint64_t mark : marks) {
        if (mark - previous > longest.length()) longest = {previous, mark};
        previous = mark;
    }
    if (to - previous > longest.length()) longest = {previous, to};
    return longest;
}

uint64_t saturating_sub(uint64_t a, uint64_t b) noexcept {
    return a > b ? a - b : 0;
}

bool is_category(const EtwEventRecord& r, EventCategory category) noexcept {
    return r.category == static_cast<uint16_t>(category);
}

bool is_driver_call(const EtwEventRecord& r) noexcept {
    return is_category(r, EventCategory::DPC) || is_category(r, EventCategory::ISR);
}

// True when one DPC or ISR ran for at least half of `silence`. A record is written when its call ends.
bool driver_call_covers(const std::vector<EtwEventRecord>& events, Span silence, uint64_t qpc_freq) noexcept {
    return std::any_of(events.begin(), events.end(), [&](const EtwEventRecord& r) {
        if (!is_driver_call(r)) return false;
        const uint64_t ticks = (static_cast<uint64_t>(r.duration_us) * qpc_freq + 999'999) / 1'000'000;
        const uint64_t from = std::max(saturating_sub(r.qpc_timestamp, ticks), silence.from);
        const uint64_t overlap = saturating_sub(std::min(r.qpc_timestamp, silence.to), from);
        return overlap * 2 >= silence.length();
    });
}

// The up to two programs with the most samples, leaving out those under 10% of all samples.
std::vector<BusyProcess> busiest_processes(const std::map<uint32_t, uint32_t>& samples_by_pid, uint32_t total) {
    std::vector<BusyProcess> busiest;
    for (const auto& [pid, samples] : samples_by_pid) {
        // Pid 0 is idle and 0xFFFFFFFF is unknown.
        if (pid == 0 || pid == UINT32_MAX || uint64_t{samples} * 10 < total) continue;
        busiest.push_back({pid, samples, static_cast<double>(samples) / static_cast<double>(total)});
    }
    // The map is in pid order, so a stable sort lets the lower pid win a tie.
    std::stable_sort(busiest.begin(), busiest.end(),
                     [](const BusyProcess& a, const BusyProcess& b) { return a.samples > b.samples; });
    if (busiest.size() > 2) busiest.resize(2);
    return busiest;
}

}  // namespace

StallGate::StallGate(uint64_t qpc_freq) noexcept
    : min_ticks_((qpc_freq + 19) / 20),  // 50 ms, rounded up to a whole tick
      max_ticks_(qpc_freq * 5),
      grace_ticks_(qpc_freq * 2) {}

std::optional<SystemStall> StallGate::on_wake(uint64_t now_qpc) noexcept {
    const uint64_t last = last_wake_qpc_;
    const bool has_last = has_last_wake_;
    last_wake_qpc_ = now_qpc;
    has_last_wake_ = true;
    too_long_.reset();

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
        too_long_ = SystemStall{last, now_qpc};
        return std::nullopt;
    }
    return SystemStall{last, now_qpc};
}

std::optional<SystemStall> StallGate::take_too_long() noexcept {
    return std::exchange(too_long_, std::nullopt);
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

uint64_t SystemStallQueue::waiting_count() const noexcept {
    return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_relaxed);
}

void LossHistory::record(uint64_t qpc, LossCounts c) noexcept {
    samples_[next_] = {qpc, c};
    next_ = (next_ + 1) % CAPACITY;
    if (size_ < CAPACITY) ++size_;
}

bool LossHistory::covers(uint64_t from_qpc) const noexcept {
    return size_ < CAPACITY || samples_[next_].qpc <= from_qpc;  // once full, next_ is the oldest
}

bool enough_cores(size_t usable, size_t total) noexcept {
    return usable > 0 && usable * 4 >= total * 3;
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

std::string_view to_string(StallVerdict v) noexcept {
    switch (v) {
        case StallVerdict::INCONCLUSIVE:       return "inconclusive";
        case StallVerdict::ALL_CORES_SILENT:   return "all_cores_silent";
        case StallVerdict::INTERRUPTS_RUNNING: return "interrupts_running";
        case StallVerdict::SOME_CORES_SILENT:  return "some_cores_silent";
        case StallVerdict::CORES_ACTIVE:       return "cores_active";
    }
    return "inconclusive";
}

std::string_view to_string(StallReason r) noexcept {
    switch (r) {
        case StallReason::NONE:             return "none";
        case StallReason::EVENTS_LOST:      return "events_lost";
        case StallReason::WINDOW_CUT_SHORT: return "window_cut_short";
        case StallReason::KERNEL_TRACE_OFF: return "kernel_trace_off";
        case StallReason::EVENTS_LATE:      return "events_late";
        case StallReason::TOO_FEW_CORES:    return "too_few_cores";
        case StallReason::LONG_DRIVER_CALL: return "long_driver_call";
        case StallReason::QUIET_BASELINE:   return "quiet_baseline";
    }
    return "none";
}

SystemStallAnalysis analyze_system_stall(const StallInput& in, const std::vector<CoreBeats>& cores,
                                         const std::vector<EtwEventRecord>& events) {
    SystemStallAnalysis result;
    result.stall = in.stall;
    result.heartbeat_on = in.heartbeat_on;

    const uint64_t start = in.stall.start_qpc;
    const uint64_t end = in.stall.end_qpc;
    if (in.qpc_freq == 0 || end <= start) return result;  // not a stall, so no claim

    const uint64_t gap = end - start;
    const uint64_t slack = in.qpc_freq / 50;  // 20 ms
    const uint64_t second_before = saturating_sub(start, in.qpc_freq);
    const uint64_t recorded_from = std::max(in.window_from_qpc, in.capture_start_qpc);
    // Nothing is known about the time before the recording, so it is not silence.
    const uint64_t baseline_from = std::min(start, std::max(second_before, recorded_from));
    const auto to_ms = [&](uint64_t ticks) {
        return static_cast<double>(ticks) * 1000.0 / static_cast<double>(in.qpc_freq);
    };
    // Added to the silence rather than taken off the gap, which could go below zero.
    const auto is_stopped = [&](Span silence) { return silence.length() + slack >= gap; };

    // Records: the stall, the baseline and whatever shows that the trace has caught up.
    std::vector<uint64_t> stall_marks;
    std::vector<uint64_t> baseline_marks;
    std::vector<uint32_t> core_samples(cores.size(), 0);
    std::map<uint32_t, uint32_t> samples_by_pid;
    uint32_t stall_samples = 0;
    uint32_t baseline_samples = 0;
    bool caught_up = false;
    for (const EtwEventRecord& r : events) {
        const uint64_t t = r.qpc_timestamp;
        const bool sample = is_category(r, EventCategory::PROFILE);
        if (t > end && (sample || is_driver_call(r))) caught_up = true;
        if (t >= baseline_from && t < start) {
            baseline_marks.push_back(t);
            if (sample) ++baseline_samples;
        } else if (t >= start && t <= end) {
            stall_marks.push_back(t);
            if (sample) {
                ++stall_samples;
                ++samples_by_pid[r.pid];
                if (r.cpu_index < core_samples.size()) ++core_samples[r.cpu_index];
            }
        }
    }
    std::sort(stall_marks.begin(), stall_marks.end());
    std::sort(baseline_marks.begin(), baseline_marks.end());

    const Span event_silence = longest_silence(stall_marks, start, end);
    result.gap_ms = to_ms(gap);
    result.samples_working = baseline_samples >= 20;
    result.event_silence_ms = to_ms(event_silence.length());
    const uint64_t baseline_silence = longest_silence(baseline_marks, baseline_from, start).length();
    result.baseline_event_silence_ms = to_ms(baseline_silence);

    // Heartbeats.
    size_t judged = 0;
    size_t stopped = 0;
    std::vector<uint64_t> judged_beats;  // of all judged cores, inside the stall
    std::vector<uint64_t> activity = stall_marks;  // all records and the beats of every core
    for (size_t i = 0; i < cores.size(); ++i) {
        const std::vector<uint64_t>& beats = cores[i].beats;
        const auto first = std::lower_bound(beats.begin(), beats.end(), start);
        const std::vector<uint64_t> inside(first, std::upper_bound(first, beats.end(), end));
        const auto baseline_beats = first - std::lower_bound(beats.begin(), first, second_before);
        const Span silence = longest_silence(inside, start, end);

        activity.insert(activity.end(), inside.begin(), inside.end());

        CoreStallInfo info;
        info.samples = core_samples[i];
        if (in.heartbeat_on) {
            info.beats = static_cast<uint32_t>(inside.size());
            info.longest_gap_ms = to_ms(silence.length());
            info.judged = cores[i].pinned && baseline_beats >= 32;
        }
        if (info.judged) {
            info.stopped = is_stopped(silence);
            ++judged;
            if (info.stopped) ++stopped;
            judged_beats.insert(judged_beats.end(), inside.begin(), inside.end());
        }
        result.cores.push_back(info);
    }
    if (judged > 0) {
        std::sort(judged_beats.begin(), judged_beats.end());
        result.beat_silence_ms = to_ms(longest_silence(judged_beats, start, end).length());
    }

    const auto conclude = [&](StallVerdict verdict, StallReason reason = StallReason::NONE) {
        result.verdict = verdict;
        result.reason = reason;
        if (verdict == StallVerdict::INTERRUPTS_RUNNING) {
            result.busiest = busiest_processes(samples_by_pid, stall_samples);
        }
        return result;
    };
    const auto inconclusive = [&](StallReason reason) { return conclude(StallVerdict::INCONCLUSIVE, reason); };

    // Is the evidence complete?
    if (in.lost.events > 0 || in.lost.buffers > 0 || in.ring_drops > 0) return inconclusive(StallReason::EVENTS_LOST);
    if (recorded_from + in.qpc_freq * 9 / 10 > start) return inconclusive(StallReason::WINDOW_CUT_SHORT);
    if (!in.kernel_trace_on) return inconclusive(StallReason::KERNEL_TRACE_OFF);
    if (!in.events_complete || !caught_up) return inconclusive(StallReason::EVENTS_LATE);

    // Did every core's heartbeat stop?
    if (in.heartbeat_on) {
        if (!enough_cores(judged, cores.size())) return inconclusive(StallReason::TOO_FEW_CORES);
        if (stopped == 0) return conclude(StallVerdict::CORES_ACTIVE);
        if (stopped < judged) return conclude(StallVerdict::SOME_CORES_SILENT);
    }

    // Was anything still running?
    if (!is_stopped(event_silence)) return conclude(StallVerdict::INTERRUPTS_RUNNING);
    Span silence = event_silence;
    if (in.heartbeat_on) {
        // Each core was silent long enough, but they must also have been silent at the same time.
        std::sort(activity.begin(), activity.end());
        silence = longest_silence(activity, start, end);
        if (!is_stopped(silence)) return conclude(StallVerdict::SOME_CORES_SILENT);
    }
    if (result.samples_working) return conclude(StallVerdict::ALL_CORES_SILENT);

    // Without samples, silence is weaker evidence.
    if (driver_call_covers(events, silence, in.qpc_freq)) return inconclusive(StallReason::LONG_DRIVER_CALL);
    if (baseline_silence * 2 > gap) return inconclusive(StallReason::QUIET_BASELINE);
    return conclude(StallVerdict::ALL_CORES_SILENT);
}

}  // namespace stuttometer
