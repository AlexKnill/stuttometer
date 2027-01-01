#pragma once

#include "stuttometer/event_types.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
    // The gap that the last on_wake ignored for being over 5,000 ms, once. Detector thread only.
    std::optional<SystemStall> take_too_long() noexcept;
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
    std::optional<SystemStall> too_long_;  // detector thread only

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
    uint64_t waiting_count() const noexcept;  // reader only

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

// The last 128 loss count samples (about 4 minutes), to tell how much was lost after a given time. Session loop only.
class LossHistory {
public:
    void record(uint64_t qpc, LossCounts c) noexcept;

    // Compares with the newest sample at or before from_qpc, or the oldest kept if none is that old.
    // Returns `now` with no samples, or when either count went down.
    LossCounts lost_since(uint64_t from_qpc, LossCounts now) const noexcept;

    // Whether lost_since(from_qpc) is exact or too high, never too low. Until a sample is discarded, the history
    // goes back to the start of the capture.
    bool covers(uint64_t from_qpc) const noexcept;

private:
    struct Sample {
        uint64_t qpc{0};
        LossCounts counts{};
    };
    static constexpr size_t CAPACITY = 128;

    std::array<Sample, CAPACITY> samples_{};
    size_t next_{0};
    size_t size_{0};
};

// What the cores did during a stall.
enum class StallVerdict : uint8_t { INCONCLUSIVE, ALL_CORES_SILENT, INTERRUPTS_RUNNING, SOME_CORES_SILENT, CORES_ACTIVE };

// Why a verdict is INCONCLUSIVE.
enum class StallReason : uint8_t {
    NONE,
    EVENTS_LOST,
    WINDOW_CUT_SHORT,
    KERNEL_TRACE_OFF,
    EVENTS_LATE,
    TOO_FEW_CORES,
    LONG_DRIVER_CALL,
    QUIET_BASELINE
};

std::string_view to_string(StallVerdict v) noexcept;
std::string_view to_string(StallReason r) noexcept;

// Whether enough cores have a usable heartbeat to judge a stall: at least 75%, and never none.
bool enough_cores(size_t usable, size_t total) noexcept;

// The heartbeat of one core.
struct CoreBeats {
    bool pinned{false};
    std::vector<uint64_t> beats;  // sorted
};

struct StallInput {
    SystemStall stall;
    uint64_t qpc_freq{0};
    uint64_t window_from_qpc{0};    // start of the captured window
    uint64_t capture_start_qpc{0};  // when recording began
    bool heartbeat_on{true};
    bool kernel_trace_on{true};
    LossCounts lost;  // around the stall only
    uint64_t ring_drops{0};
    bool events_complete{true};  // false when the wait for late events ran out
};

struct CoreStallInfo {
    bool judged{false};
    bool stopped{false};
    uint32_t beats{0};    // inside the stall
    uint32_t samples{0};  // inside the stall
    double longest_gap_ms{0.0};
};

struct BusyProcess {
    uint32_t pid{0};
    uint32_t samples{0};
    double share{0.0};  // 0 to 1, of all samples in the stall
    std::string process{};  // left empty by analyze_system_stall; the correlator looks it up
};

struct SystemStallAnalysis {
    SystemStall stall;
    double gap_ms{0.0};
    StallVerdict verdict{StallVerdict::INCONCLUSIVE};
    StallReason reason{StallReason::NONE};
    bool heartbeat_on{true};
    bool samples_working{false};
    // Longest time in the stall with no beat from any judged core. 0 when the heartbeat is off or no core
    // was judged: not measured, rather than never silent.
    double beat_silence_ms{0.0};
    double event_silence_ms{0.0};  // the same for all records, samples included
    double baseline_event_silence_ms{0.0};
    std::vector<CoreStallInfo> cores;
    std::vector<BusyProcess> busiest;  // at most 2, only for INTERRUPTS_RUNNING
};

// Decides whether every core stopped during a stall. `cores` is indexed like EtwEventRecord::cpu_index;
// `events` may be in any order. Allocates: not for hot paths.
// Expects a gap of at least 50 ms, as StallGate produces.
SystemStallAnalysis analyze_system_stall(const StallInput& in, const std::vector<CoreBeats>& cores,
                                         const std::vector<EtwEventRecord>& events);

}  // namespace stuttometer
