# System Stall Trigger Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Stuttometer notices when the whole PC freezes, says whether every CPU core stopped, and saves a report on its own.

**Architecture:** Pure decision logic (gap rules, queue, verdict) lives in one Windows-free file that compiles and tests on Linux. A small Windows-only class owns the detector and heartbeat threads. The existing session loops (GUI and CLI) hand queued stalls to the existing trigger engine, so reports, saving and the list view work as they do today.

**Tech Stack:** C++20, MSVC with `/W4 /WX`, CMake, CTest, nlohmann/json, CLI11, Win32, GitHub Actions.

**Spec:** `docs/superpowers/specs/2026-12-31-system-stall-trigger-design.md` (revision 3)

## Global Constraints

- `TriggerInfo` stays exactly 64 bytes with `_pad1` zero. No other packed struct changes size.
- Core headers under `include/stuttometer/` never include `<windows.h>`.
- `classify_severity` stays allocation-free and lock-free.
- No em dashes in code, strings, logs or docs. English only.
- Never call `timeBeginPeriod`.
- A stall is a gap of 50 ms to 5,000 ms. Longer gaps are counted and ignored.
- "Stopped" means silent for at least the gap minus 20 ms.
- Every commit builds with `/WX` and passes all tests in Debug and Release.
- Never run `scripts/release.py` or the release workflow. Never touch `repomix.config.json` or `split_codebase.ps1`.
- The fork is public: no names or PC details in code, commits or docs.

**Changes to the usual `AGENTS.md` steps, approved by the owner on 2026-12-31. They override `AGENTS.md`:**

- New tests are written with the code they cover, not in a final commit.
- Existing tests change only where they check the schema version (`tests/test_json_schema.cpp`, `"1.6"` to `"1.7"`). Any other failing test is a bug in the new code.
- Tasks run one after another without stopping for confirmation. Work stops if a test fails for an unexpected reason or the design needs to change.

**How tests run:** Tasks 2 and 3 run locally first:
`g++ -std=c++20 -Wall -Wextra -Werror -Iinclude tests/test_system_stall.cpp src/system_stall.cpp -o /tmp/tss && /tmp/tss`.
Unfinished work, including tests that fail on purpose, is pushed to the throwaway branch `stall-wip`, which Task 1 adds
to the branch list in `.github/workflows/ci.yml`. A "Push" step means that branch. Only the finished, passing commit
goes to `system-stall-trigger`. "CI passes" means the run succeeds and shows `100% tests passed` twice (Debug and
Release), and the final commit of each task must pass on `system-stall-trigger` too.

## Review Focus

1. **One very long driver call.** A DPC or ISR is logged only when it ends, so 188 ms inside one looks like silence. With samples it must be `interrupts_running`. Without them it must be `inconclusive`. (Task 3)
2. **The PC sleeps or resumes.** No report, even if the detector wakes before Windows says it resumed. (Task 2)
3. **An audio glitch from the same freeze fires first.** The stall must still be reported afterwards. (Task 5)
4. **Events arrive or are counted late.** Events still on their way look like silence, and the kernel's lost count refreshes only every 1.6 seconds. Neither may lead to `all_cores_silent`. (Tasks 3, 5 and 6)
5. **The Desktop folder is missing or redirected.** Auto-save must still work, using the app's usual folder. (Task 8)

## Files

| File | Job |
|---|---|
| Create `include/stuttometer/system_stall.hpp`, `src/system_stall.cpp` | Gap rules, queue, loss history, verdict. No Windows code |
| Create `include/stuttometer/internal/system_stall_monitor.hpp`, `src/system_stall_monitor.cpp` | Detector thread, heartbeat threads, suspend notices |
| Create `tests/test_system_stall.cpp` | Tests for both |
| Modify `trigger_engine`, `correlator`, `json_reporter`, `session_benchmark`, `display_strings`, `gui_i18n` | New trigger, hypothesis and labels |
| Modify `internal/session_helpers.hpp`, `main.cpp`, `gui_controller.cpp`, `etw_session` | Wiring shared by both apps |
| Modify `gui_config`, `cli_parser`, `settings_dialog.cpp`, `gui_state.cpp`, `main_gui.cpp`, `README.md` | Settings, first-run defaults, docs |

---

### Task 1: Trigger type, labels and counting

**Files:** Modify `include/stuttometer/trigger_engine.hpp`, `src/correlator.cpp`, `src/display_strings.cpp`, `src/gui/gui_i18n.hpp`, `src/gui/gui_i18n.cpp`, `src/session_benchmark.cpp`, `src/gui/main_gui.cpp`. Create `tests/test_system_stall.cpp`; add it to `CMakeLists.txt` the way `test_id_remapper` is added. Add `stall-wip` to `.github/workflows/ci.yml` in its own commit first.

**Interfaces:**
- Produces: `TriggerSource::SYSTEM_STALL = 7`, string `"SYSTEM_STALL"`, display name `"System stall"`.
- Produces: display names for hypotheses `system_wide_execution_blackout` ("All CPU cores stopped") and `system_stall_unexplained` ("System stall details").

- [ ] **Step 1: Write the failing tests.** `tests/test_system_stall.cpp` follows the layout of `tests/test_id_remapper.cpp`. Put tests that need `stuttometer_core` inside `#ifdef _WIN32` so the pure tests also build on Linux.

```cpp
void test_system_stall_labels_and_severity() {
    STUTTO_ASSERT(trigger_source_to_string(TriggerSource::SYSTEM_STALL) == "SYSTEM_STALL");
    STUTTO_ASSERT(display::trigger_source_display("SYSTEM_STALL") == "System stall");
    TriggerInfo t{};
    t.source = TriggerSource::SYSTEM_STALL;
    t.duration_ms = 50.0;
    STUTTO_ASSERT(classify_severity(t, 16.67) == MetricSeverity::DANGER);
    STUTTO_ASSERT(classify_severity(t, 100.0) == MetricSeverity::DANGER);
}
void test_system_stall_not_counted_as_stutter() {
    // ingest_report with source SYSTEM_STALL, 188 ms, target_pid 0:
    // summary.stutters_detected == 0, minor_stutters == 0, audio_glitches_detected == 0
}
```

- [ ] **Step 2: Push. Expected:** CI fails to compile, `SYSTEM_STALL` is not a member.
- [ ] **Step 3: Implement.** `classify_severity` returns `DANGER` for the new source next to the audio check. `ingest_report` returns early for it, next to the audio check. `handle_new_report` does not raise `g_session_stutter_count` for it. New `StrId` entries go in the same position in the enum and the table. `classify_event_context` already skips sources it does not list, so the loading-screen filter needs no change.
- [ ] **Step 4: Push. Expected:** CI passes with 23 test programs.
- [ ] **Step 5: Commit** as `feat: add the system stall trigger type`.

### Task 2: Gap rules, queue and loss history

**Files:** Create `include/stuttometer/system_stall.hpp`, `src/system_stall.cpp`. Modify `CMakeLists.txt` (add to `stuttometer_core`). Test: `tests/test_system_stall.cpp`.

**Interfaces (namespace `stuttometer`):**

```cpp
struct SystemStall { uint64_t start_qpc{0}; uint64_t end_qpc{0}; };

class StallGate {            // on_wake: detector thread only. on_suspend/on_resume: any thread.
public:
    explicit StallGate(uint64_t qpc_freq) noexcept;
    std::optional<SystemStall> on_wake(uint64_t now_qpc) noexcept;
    void on_suspend() noexcept;
    void on_resume(uint64_t now_qpc) noexcept;
    uint64_t too_long_count() const noexcept;
};

class SystemStallQueue {     // one writer, one reader, 16 slots, no locks
public:
    bool push(const SystemStall& s) noexcept;                 // false when full, and counts it
    std::optional<SystemStall> peek() const noexcept;
    void pop() noexcept;
    uint64_t overflow_count() const noexcept;
};

struct LossCounts { uint32_t events{0}; uint32_t buffers{0}; };
class LossHistory {          // session loop only, last 16 samples
public:
    void record(uint64_t qpc, LossCounts c) noexcept;
    LossCounts lost_since(uint64_t from_qpc, LossCounts now) const noexcept;
};
```

- [ ] **Step 1: Write the failing tests** with a clock of 10,000,000 ticks per second:
  - Gaps of 49.9 ms and 5,000.1 ms return nothing. Gaps of 50 ms and 5,000 ms return a stall with the exact start and end. Only the 5,000.1 ms gap raises `too_long_count()`.
  - The first `on_wake` never returns a stall.
  - `on_suspend`, then a 3,000 ms gap, returns nothing **before** `on_resume` is called. Gaps ending within 2,000 ms after `on_resume` return nothing. A 100 ms gap that starts later than that is reported.
  - Queue: 16 pushes succeed, the 17th returns false and `overflow_count() == 1`. Items come out in order. `peek` does not remove.
  - Loss: samples (t=0 s, 5 lost), (2 s, 5), (4 s, 9). `lost_since(3 s, {9,0}).events == 4`. `lost_since(5 s, {9,0}).events == 0`. With no sample old enough, the oldest sample is used. With no samples, the result is `now`. If the count went down, the result is `now`.
- [ ] **Step 2: Run locally. Expected:** compile error, the header does not exist.
- [ ] **Step 3: Implement.** `lost_since` compares with the newest sample at or before `from_qpc`.
- [ ] **Step 4: Run locally, expected** `All tests passed`. **Push, expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: add stall gap rules, queue and loss history`.

### Task 3: The verdict

**Files:** Modify `include/stuttometer/system_stall.hpp`, `src/system_stall.cpp`. Test: `tests/test_system_stall.cpp`.

**Interfaces:**

```cpp
enum class StallVerdict : uint8_t { INCONCLUSIVE, ALL_CORES_SILENT, INTERRUPTS_RUNNING, SOME_CORES_SILENT, CORES_ACTIVE };
enum class StallReason : uint8_t { NONE, EVENTS_LOST, WINDOW_CUT_SHORT, KERNEL_TRACE_OFF, EVENTS_LATE, TOO_FEW_CORES,
                                    LONG_DRIVER_CALL, QUIET_BASELINE };
std::string_view to_string(StallVerdict v) noexcept;   // "all_cores_silent", "interrupts_running", ...
std::string_view to_string(StallReason r) noexcept;    // "none", "events_lost", ...

struct CoreBeats { bool pinned{false}; std::vector<uint64_t> beats; };   // sorted
struct StallInput {
    SystemStall stall;
    uint64_t qpc_freq{0};
    uint64_t window_from_qpc{0};     // start of the captured window
    uint64_t capture_start_qpc{0};   // when recording began
    bool heartbeat_on{true};
    bool kernel_trace_on{true};
    LossCounts lost;                 // around the stall only
    uint64_t ring_drops{0};
    bool events_complete{true};      // false when the wait for late events ran out
};
struct CoreStallInfo { bool judged{false}; bool stopped{false}; uint32_t beats{0}; uint32_t samples{0}; double longest_gap_ms{0.0}; };
struct BusyProcess { uint32_t pid{0}; uint32_t samples{0}; double share{0.0}; };   // share: 0 to 1, of all samples in the stall
struct SystemStallAnalysis {
    SystemStall stall;
    double gap_ms{0.0};
    StallVerdict verdict{StallVerdict::INCONCLUSIVE};
    StallReason reason{StallReason::NONE};
    bool heartbeat_on{true};
    bool samples_working{false};
    double beat_silence_ms{0.0};     // longest time in the stall with no beat from any judged core
    double event_silence_ms{0.0};    // the same for all records, samples included
    double baseline_event_silence_ms{0.0};
    std::vector<CoreStallInfo> cores;
    std::vector<BusyProcess> busiest;    // at most 2, only for INTERRUPTS_RUNNING
};
SystemStallAnalysis analyze_system_stall(const StallInput& in, const std::vector<CoreBeats>& cores,
                                         const std::vector<EtwEventRecord>& events);
```

Rules, checked in this order:

1. `EVENTS_LOST` if anything was lost or `ring_drops > 0`. `WINDOW_CUT_SHORT` if less than 900 ms was recorded before the stall. `KERNEL_TRACE_OFF` if `!kernel_trace_on`. `EVENTS_LATE` if `!events_complete`, or if no `DPC`, `ISR` or `PROFILE` record has a timestamp after the stall's end.
2. Heartbeat on: a core is judged if it is pinned and has at least 32 beats in the 1 second before the stall. Fewer than 75% judged gives `TOO_FEW_CORES`. No core stopped gives `CORES_ACTIVE`. Some but not all judged cores stopped gives `SOME_CORES_SILENT`.
3. All judged cores stopped, or heartbeat off: if records were silent for less than the gap minus 20 ms, `INTERRUPTS_RUNNING`. Heartbeat on: merge the beats of every core, judged or not, with all records. If that combined silence is less than the gap minus 20 ms, `SOME_CORES_SILENT`, because some core was running while others were not. If samples are working, `ALL_CORES_SILENT`.
4. Samples not working: if one `DPC` or `ISR` record (from `qpc_timestamp - duration_us` to `qpc_timestamp`) overlaps that silence for at least its length minus 20 ms, `LONG_DRIVER_CALL`. If the longest event silence in the baseline is more than half the gap, `QUIET_BASELINE`. Otherwise `ALL_CORES_SILENT`.

Samples are working when the baseline second holds at least 20 `PROFILE` records from all cores together. The baseline is measured from the later of one second before the stall and the start of recording. Silence is measured between record timestamps inside the stall, with its start and end counted as marks. `CoreStallInfo::beats` and `samples` count inside the stall.

`busiest` groups the `PROFILE` records inside the stall by `pid`. Records with pid 0 or 0xFFFFFFFF count towards the total but are never listed. Programs under 10% of the total are left out. The most samples come first, and the lower pid wins a tie.

- [ ] **Step 1: Write the failing tests.** A helper builds 12 cores beating every 15.6 ms, DPC events every 6 ms and 300 samples a second, for 1 second before and after a 188 ms stall. "Everything stops" means beats, events and samples. One test each:

| Case | Expected |
|---|---|
| Everything stops | `ALL_CORES_SILENT` |
| Everything stops, and the baseline has a 450 ms event and sample silence (screen off) | `ALL_CORES_SILENT` |
| All beats and events stop, every core sends a sample each 1 ms | `INTERRUPTS_RUNNING` |
| All beats and events stop, one core sends a sample each 1 ms | `INTERRUPTS_RUNNING` |
| Everything stops, and one DPC of 190,000 us ends just after the stall | `ALL_CORES_SILENT` |
| Everything stops 15 ms after the stall starts | `ALL_CORES_SILENT` |
| All beats stop, events continue | `INTERRUPTS_RUNNING` |
| 188 ms stall, no records inside it, 3 of 12 cores unpinned but beating every 15 ms throughout | `SOME_CORES_SILENT` |
| 50 ms stall, no records inside it, half the cores beat at 3 and 19 ms, the other half at 31 and 46 ms | `SOME_CORES_SILENT` |
| Everything stops, `events_complete` is false | `INCONCLUSIVE`, `EVENTS_LATE` |
| One core's beats stop, events continue | `SOME_CORES_SILENT`, only that core has `stopped` |
| Nothing stops | `CORES_ACTIVE` |
| No samples at all; all stop, and one DPC of 190,000 us ends just after the stall | `INCONCLUSIVE`, `LONG_DRIVER_CALL` |
| No samples at all; all stop, and one DPC starts 1 ms into the stall and ends with it | `INCONCLUSIVE`, `LONG_DRIVER_CALL` |
| No samples at all; all stop, and one 100 ms DPC ends just after the stall | `ALL_CORES_SILENT` |
| No samples at all; all stop, and one disk event of 190,000 us ends just after the stall | `ALL_CORES_SILENT` |
| Everything stops, and nothing was recorded after the stall | `INCONCLUSIVE`, `EVENTS_LATE` |
| No samples at all; all stop, but the baseline has a 100 ms event silence | `INCONCLUSIVE`, `QUIET_BASELINE` |
| One lost event; one lost buffer; one ring drop | `INCONCLUSIVE`, `EVENTS_LOST` |
| Recording began 500 ms before the stall | `INCONCLUSIVE`, `WINDOW_CUT_SHORT` |
| Kernel trace off | `INCONCLUSIVE`, `KERNEL_TRACE_OFF` |
| 4 of 12 cores not pinned | `INCONCLUSIVE`, `TOO_FEW_CORES` |
| 3 of 12 cores not pinned, everything stops | `ALL_CORES_SILENT` |
| Heartbeat off, events stop | `ALL_CORES_SILENT` |
| Heartbeat off, events continue | `INTERRUPTS_RUNNING` |
| Busy stall: pid 100 has 60% of samples, pid 200 has 25%, pid 300 has 12%, pid 0 has 3% | `INTERRUPTS_RUNNING`, `busiest` is 100 (0.60) then 200 (0.25) |
| Busy stall: pid 100 has 9%, pid 0 has 91% | `INTERRUPTS_RUNNING`, `busiest` is empty |
| Everything stops, one late sample from pid 100 in the last 1 ms | `ALL_CORES_SILENT`, `busiest` is empty |

- [ ] **Step 2: Run locally. Expected:** compile error, `analyze_system_stall` is not declared.
- [ ] **Step 3: Implement** the rules above.
- [ ] **Step 4: Run locally, expected** `All tests passed`. **Push, expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: decide which cores stopped during a stall`.

### Task 4: Detector and heartbeat threads

**Files:** Create `include/stuttometer/internal/system_stall_monitor.hpp`, `src/system_stall_monitor.cpp`. Modify `CMakeLists.txt` (add the source, link `powrprof` privately). Test: `tests/test_system_stall.cpp`.

**Interfaces:**
- Consumes: `StallGate`, `SystemStallQueue`, `CoreBeats`.
- Produces:

```cpp
class SystemStallMonitor {
public:
    SystemStallMonitor(uint64_t qpc_freq, bool heartbeat_on);
    ~SystemStallMonitor();                       // stops and joins every thread
    void start();
    void stop() noexcept;                        // safe to call twice
    SystemStallQueue& queue() noexcept;
    uint64_t start_qpc() const noexcept;
    bool heartbeat_on() const noexcept;
    uint64_t too_long_count() const noexcept;
    std::vector<CoreBeats> beats_since(uint64_t from_qpc) const;   // safe while running
};
```

- [ ] **Step 1: Write the failing tests** (Windows only):
  - Run 1,500 ms with the heartbeat on. Every logical core has an entry, is pinned, has at least 32 beats, and its beats are sorted.
  - With the heartbeat off, `beats_since` returns an empty list.
  - `stop()` twice, and destroying without `start()`, both return.
  - Do not assert an empty queue: a shared CI machine can really stall.
- [ ] **Step 2: Push. Expected:** compile error, the header does not exist.
- [ ] **Step 3: Implement.**
  - Every thread loops on `Sleep(1)` at `THREAD_PRIORITY_TIME_CRITICAL`. The detector is not tied to a core.
  - Heartbeat threads are pinned with `SetThreadGroupAffinity`, walking the processor groups as `pin_current_thread` does in `tools/stall_probe.cpp` on `spike/cpu-samples`.
  - Each core has a fixed ring of 16,384 `std::atomic<uint64_t>` and an atomic write position. That covers 16 seconds even at 1,000 beats a second, twice the longest capture window plus the wait for late events.
  - `PowerRegisterSuspendResumeNotification` with a callback feeds the gate: `PBT_APMSUSPEND` calls `on_suspend`, `PBT_APMRESUMEAUTOMATIC` calls `on_resume`. Ignore `PBT_APMRESUMESUSPEND`: Windows sends it later, on the first user input, and it would hide real stalls. Unregister before the threads stop.
  - Threads allocate nothing after they start.
- [ ] **Step 4: Push. Expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: add the stall detector and per-core heartbeat threads`.

### Task 5: Engine, diagnosis and JSON

**Files:** Modify `include/stuttometer/trigger_engine.hpp`, `src/trigger_engine.cpp`, `include/stuttometer/correlator.hpp`, `src/correlator.cpp`, `src/json_reporter.cpp`, `README.md` (schema 1.7). Test: `tests/test_system_stall.cpp`, `tests/test_json_schema.cpp` (`"1.6"` to `"1.7"` only).

**Interfaces:**
- Consumes: `SystemStall`, `SystemStallAnalysis`.
- Produces: `bool TriggerEngine::on_system_stall(const SystemStall& s) noexcept`, true when the engine took it.
- Produces: last field of `CorrelateOptions`, `const SystemStallAnalysis* system_stall{nullptr}`, and `std::optional<SystemStallAnalysis> DiagnosticReport::system_stall`.

- [ ] **Step 1: Write the failing tests:**
  - `on_system_stall` with a 188 ms stall on an armed engine returns true. Its report has `source == SYSTEM_STALL`, `duration_ms` 188, `trigger_timestamp_qpc == end_qpc`, `target_pid == 0`, a window start of `end - 1,188 ms` and a window end of `end + 1,000 ms`. A 5,000 ms stall gives a window start of `end - 6,000 ms`.
  - It is accepted when a target process is set and `min_report_severity` is `DANGER`.
  - **Same freeze, audio first:** after `on_audio_glitch` is taken, `on_system_stall` returns false and `suppressed_trigger_count()` does not change. After the audio report completes and the cooldown ends, the same stall returns true.
  - `ALL_CORES_SILENT`: the first diagnosis is `system_wide_execution_blackout`, even when the window also holds a 4.5 ms DPC, and its summary is exactly `All CPU cores stopped at once. A firmware interrupt (SMI) or hypervisor stall is likely.`
  - Every other verdict: no diagnosis is `system_wide_execution_blackout` or `unprofiled_hardware_or_smi_stall`. `system_stall_unexplained` is always listed, so its summary is never hidden by another finding. With no other evidence it comes first. With a 4.5 ms DPC in the window, the DPC diagnosis comes first.
  - JSON: `schema_version == "1.7"`. `system_stall` has `gap_ms`, `start_qpc`, `end_qpc`, `verdict`, `reason`, `heartbeat_on`, `samples_working`, `beat_silence_ms`, `event_silence_ms`, `baseline_event_silence_ms`, and `cores[]` with `core`, `judged`, `stopped`, `beats`, `samples`, `longest_gap_ms`. `beat_silence_ms` is null when the heartbeat was off or no core was judged. `event_silence_ms` and `baseline_event_silence_ms` are null for the reasons `kernel_trace_off` and `events_late`. Other triggers have no `system_stall` key.
  - `busiest[]` in the same section has `pid`, `process`, `samples`, `share_pct`. With redaction on, the pid is remapped and the name is handled as the evidence list handles `pid` and process names.
  - `interrupts_running` with a program at 60%: the summary ends with ` Most active program: NAME (60% of CPU samples).` At 24% it has no such sentence.
- [ ] **Step 2: Push. Expected:** compile error, `on_system_stall` is not a member.
- [ ] **Step 3: Implement.**
  - Names come from `get_process_name_by_pid`, looked up in the correlator, never in the analysis code. It returns `PID_1234` when there is no name; use that as it is. Test the named case with pid 4, which is always `System`. The sentence needs a share of at least 25%.
  - `on_system_stall` returns false when the state is not `ARMED`, before `initiate_trigger_atomic`, so waiting does not inflate the suppressed count.
  - `poll_state` uses a pre-window of `min(gap + 1,000 ms, 6,000 ms)` for this source, and its post-window is the larger of the setting and 1,000 ms. With the screen off, a healthy PC can record nothing for 500 ms.
  - The blackout hypothesis has confidence 0.95, is tagged `EXTERNAL_CONTENTION`, and is placed before the others so it wins ties. If another hypothesis scores higher, raise the blackout to that score.
  - The existing SMI fallback is skipped for this source. `system_stall_unexplained` has confidence 0.30 and these summaries:

| Verdict | Summary |
|---|---|
| `interrupts_running` | `Programs were held up on every core, but Windows was still handling interrupts. This points to software or a driver, not a firmware freeze.` |
| `some_cores_silent` | `Some CPU cores stopped responding while others kept running.` |
| `cores_active` | `Stuttometer was held up, but every CPU core kept running.` |
| `inconclusive` | `The PC stalled, but there was not enough evidence to say which cores stopped.` |

- [ ] **Step 4: Push. Expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: report system stalls (report schema 1.7)`.

### Task 6: Wire it into the GUI and CLI

**Files:** Modify `include/stuttometer/etw_session.hpp`, `src/etw_session.cpp`, `src/etw_handlers_kernel_mof.cpp`, `include/stuttometer/internal/session_helpers.hpp`, `src/gui/gui_controller.cpp`, `src/main.cpp`. Test: `tests/test_system_stall.cpp`.

**Interfaces:**
- Consumes: everything above.
- Produces: `void EtwSessionManager::refresh_loss_counts() noexcept`, which queries both sessions now and updates the same counters as the periodic query. That query moves into this function, so there is one copy.
- Produces, in a header without `<windows.h>`: `bool unpack_sampled_profile(const void* data, size_t size, uint64_t& address, uint32_t& tid) noexcept`.
- Produces, in `session_helpers`:

```cpp
void offer_next_stall(SystemStallQueue& queue, TriggerEngine& engine) noexcept;  // pops only if taken
SystemStallAnalysis analyze_captured_stall(const TriggerInfo& t, uint64_t from_qpc, uint64_t qpc_freq,
                                           const SystemStallMonitor& monitor, bool kernel_trace_on, bool events_complete, LossCounts lost,
                                           uint64_t ring_drops, const std::vector<EtwEventRecord>& events);
```

- [ ] **Step 1: Write the failing tests:** `unpack_sampled_profile` reads the address at offset 0 and the thread ID at offset 8 of a 16-byte payload. An 8-byte payload gives the address and thread ID 0. Under 8 bytes, or null, returns false. `offer_next_stall` leaves the stall queued while the engine is busy and removes it once taken. With two queued, one call takes only the first. `analyze_captured_stall` rebuilds the start as end minus duration, to within 1 microsecond.
- [ ] **Step 2: Push. Expected:** compile error, `offer_next_stall` is not declared.
- [ ] **Step 3: Implement.** The sampled-profile handler sets `rec.tid` from the payload and `rec.pid` with `normalize_and_resolve_pid(0, tid, tid_to_pid_)`, because the event header does not reliably hold the sampled thread. Thread ID 0 is the idle thread and gives pid 0. Then, in both loops:
  - Set `etw_config.enable_kernel_profile` when the monitor will run with the heartbeat on. Nothing else turns samples on. Leave it off when `enable_kernel_dpc` is false (the minimal tier): kernel tracing is off there, and thread IDs would go stale.
  - Record a first `LossHistory` sample before starting the monitor, so losses during an early stall count.
  - Create the monitor after capture starts, and stop it before capture ends.
  - Every 2 seconds call `refresh_loss_counts()` and record the result in `LossHistory`.
  - Call `offer_next_stall` just before `poll_state`. In the GUI, hold `trigger_engine_mutex_` as that code already does.
  - For `SYSTEM_STALL` reports: take the snapshot with a wait limit of 1,000 ms for late events (new last parameter of `capture_trigger_snapshot`, default `POST_TRIGGER_DRAIN_BUDGET_MS`), set `events_complete` only if the kernel consumer's own watermark (not the lower of kernel and user) passed the window end before the wait ran out, call `refresh_loss_counts()`, work out the loss since `from_qpc`, analyze, and pass the result in `CorrelateOptions`. Set `.window_pre_ms` to the real window length. Other triggers keep their current loss figures.
  - At the end of a session, log the overflow and too-long counts if either is above zero.
- [ ] **Step 4: Push. Expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: detect system stalls while capturing`.

### Task 7: Settings and command-line switches

**Files:** Modify `include/stuttometer/gui_config.hpp`, `src/gui_config.cpp`, `include/stuttometer/cli_parser.hpp`, `src/cli_parser.cpp`, `src/gui/settings_dialog.cpp`, `src/gui/gui_i18n.hpp`, `src/gui/gui_i18n.cpp`, `src/gui/gui_controller.cpp`, `src/main.cpp`, `README.md`. Test: `tests/test_system_stall.cpp`.

**Interfaces:**
- Produces: `bool enable_system_stall{true}` and `bool enable_core_heartbeat{true}` in `GuiConfig` and the CLI config. JSON keys have the same names.
- Produces: CLI flags `--system-stall,!--no-system-stall` and `--core-heartbeat,!--no-core-heartbeat`.

- [ ] **Step 1: Write the failing tests:** both default to true. False survives saving and loading. A settings file without the keys loads as true. Each `--no-` flag sets only its own value. A flag beats the settings file.
- [ ] **Step 2: Push. Expected:** compile error, the fields do not exist.
- [ ] **Step 3: Implement.** Copy every place `enable_transition_salience` appears in these files, including the "reset to defaults" button, which sets both back to on. Labels: `Detect system stalls` and `Use core heartbeat and CPU samples`. The second is greyed out when the first is off. With detection off, no monitor is created and samples stay off.
- [ ] **Step 4: Push. Expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: add switches for stall detection and the heartbeat`.

### Task 8: Auto-save on first run

**Files:** Modify `include/stuttometer/gui_config.hpp`, `src/gui_config.cpp`, `src/gui/gui_state.cpp`, `src/gui/settings_dialog.hpp`, `src/gui/settings_dialog.cpp`, `README.md`. Test: `tests/test_system_stall.cpp`.

**Interfaces:**
- Produces: `std::wstring first_run_reports_dir(const std::wstring& desktop, const std::wstring& fallback)`, which returns `desktop + L"\\Stuttometer Reports"`, or `fallback` when `desktop` is empty.
- Produces: `void apply_first_run_defaults(GuiConfig& config, const std::wstring& reports_dir)`.

- [ ] **Step 1: Write the failing tests:** a normal Desktop, a Desktop ending in a backslash (no double backslash), and an empty Desktop (gives the fallback). `apply_first_run_defaults` sets `output_dir` and `SESSION_BUNDLE` and changes nothing else. With an empty folder it changes nothing.
- [ ] **Step 2: Push. Expected:** compile error, the functions do not exist.
- [ ] **Step 3: Implement.** `load_user_settings` applies the defaults only when the settings file does not exist. An unreadable or oversized file does not count as a first run. Look the Desktop up with `SHGetKnownFolderPath(FOLDERID_Desktop)` and treat it as empty if the lookup fails or the folder does not exist. The fallback is `resolve_default_reports_dir()`, no longer `static`.
- [ ] **Step 4: Push. Expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: save reports to the Desktop on first run`.

### Task 9: Keep the PC awake while capturing

**Files:** Create `include/stuttometer/internal/keep_awake.hpp`, `src/keep_awake.cpp`. Modify `CMakeLists.txt`, `src/gui/gui_controller.cpp`, `src/main.cpp`, `README.md`. Test: `tests/test_system_stall.cpp`.

**Interfaces:** Produces `class KeepAwake`, which must be created and destroyed on the same thread, with `bool active() const noexcept`.

- [ ] **Step 1: Write the failing test** (Windows only): while a `KeepAwake` exists, `SetThreadExecutionState(ES_CONTINUOUS)` on that thread returns a value that includes `ES_SYSTEM_REQUIRED` and does not include `ES_DISPLAY_REQUIRED`.
- [ ] **Step 2: Push. Expected:** compile error, the header does not exist.
- [ ] **Step 3: Implement** with `SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)`, cleared in the destructor. Create it at the start of capture in both session loops.
- [ ] **Step 4: Push. Expected:** CI passes.
- [ ] **Step 5: Commit** as `feat: keep the PC awake while capturing`.

### Task 10: Checks on a real PC

No code. Uses the app from the last CI run. The results go in this file.

- [ ] Microsoft Defender accepts the download. If not, report the file to Microsoft as a false positive and wait for the answer.
- [ ] `stuttometer.exe --self-check` is clean.
- [ ] Close the app and rename `%LOCALAPPDATA%\Stuttometer\settings.json` to `settings.old.json`, if it exists. Rename it back after these checks.
- [ ] With no settings file, the app starts with auto-save on, pointing to `Stuttometer Reports` on the Desktop. Both new checkboxes are ticked and the Settings window looks right.
- [ ] **False alarm:** suspend the app for 1 second from Resource Monitor. It reports one system stall with verdict `interrupts_running`.
- [ ] **Program name:** run a program that keeps every core busy at the highest priority for 200 ms. If a stall is reported, it names that program.
- [ ] **Auto-save:** suspend it again, then end it from Task Manager. The report is in the `.jsonl` file.
- [ ] **Screen off:** repeat the false alarm check with the screen off. The verdict is the same and `samples_working` is true.
- [ ] In the screen-off report, note `baseline_event_silence_ms`. If it stays under half of a typical gap over several reports, a quiet baseline can become `inconclusive` instead of only adding "this is less certain".
- [ ] **Quiet run:** 1 hour at idle gives no system stall reports. CPU use with stall detection on is less than 1 point higher than with `--no-system-stall`, at idle and in the heaviest game available.
- [ ] In the heaviest game, `events_lost` and ring drops stay at 0. Session files stay small enough to send in chat (under 10 MB).
- [ ] If possible, repeat the quiet run with Memory Integrity on.
