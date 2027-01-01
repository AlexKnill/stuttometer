# System stall trigger: design

Status: revision 3, approved 2026-12-31, with program names added at the owner's request. Base: upstream acf162f.

- Revision 1 (approved) used CPU samples as a heartbeat. Tests showed that sleeping cores send too few.
- Revision 2 (approved) replaced them with a heartbeat thread on each core.
- Revision 3 keeps the heartbeat and adds CPU samples back for a different job: telling a busy PC from a frozen one.
  Without them, most freezes with the screen off would be `inconclusive`. See "What phase 0 showed".

## Why

One Windows 11 PC freezes for about 188 ms at a time: in games, in video, and at idle.
No single DPC or ISR runs longer than 4.5 ms, so the suspicion is that the CPU is held below Windows (firmware SMI or
the hypervisor). Stuttometer cannot see this today, because every trigger needs a frame or an audio glitch.

The person with the PC is not technical. They need an app they can start, leave running overnight, and get one small
file from.

## What the user does

1. Unzip, run `stuttometer_gui.exe`, approve the admin prompt.
2. Click Start. Nothing to configure, no game to pick.
3. Leave it running, overnight if needed.
4. Send the one `stutto_session_*.jsonl` file from the `Stuttometer Reports` folder on the Desktop.

Each freeze is written to that file as it happens, so nothing is lost if the PC crashes or nobody clicks Export.

## Goals

- Catch freezes of 50 ms or more with no game, no audio and no target process.
- Say whether every CPU core went silent, only some did, or the rest kept running.
- Save every report automatically.
- Add little load: under 1% of total CPU on top of what Stuttometer uses today.

## Non-goals for this version

- Telling firmware from hypervisor. If every core stops, both look the same from inside Windows.
- Threshold fields in Settings, session statistics.

## What would make it a failure

- Reporting "all cores stopped" when they did not. An honest "inconclusive" is always better.
- Missing the freeze because another trigger fired first.

## Approaches

How to tell that every core stopped:

| | How | Trade-off |
|---|---|---|
| A. CPU samples (approved first, now rejected) | Turn on Windows' sampled profile events as a heartbeat | Cheap, but few samples arrive from idle cores |
| B. Samples plus context switches | Also record every thread switch | Same gap at idle, and can overwrite evidence in busy games |
| C. Interrupts and DPCs only | What the default tier records today | No new load, but most cores are quiet for longer than a freeze |
| D. Our own heartbeat | One small thread per core wakes about 64 times a second and notes the time. Used together with C's events | Steady on every core, tiny cost. Cannot confirm a freeze while the screen is off |
| **E. Heartbeat plus CPU samples (proposed)** | D, with A's samples to show whether any core was still running | Works with the screen on or off. Adds the cost of both |

**E may change what it measures.** Waking every core 64 times a second could hide a freeze that only happens in deep
idle. So the heartbeat and samples share one switch, separate from the detector. If a night with it on catches nothing, the next
night runs with it off.

## What phase 0 showed

One Windows 11 PC, 12 logical cores. The heartbeat ran for 275 seconds each at idle, in a light game (about 8% CPU) and
with the screen off. The table covers the first two.

| | CPU samples | Heartbeat |
|---|---|---|
| Longest silence on a core | 0.4 to 1.1 seconds on 11 of 12 cores | 31 ms |
| Times all cores stopped together for 50 ms or more | not measured | 0 |
| Longest time with no beat from any core | not applicable | 16.6 ms |
| Added load | about 0.5 points of CPU at idle, too small to measure in the game | about 0.02% of CPU for the tool itself |

- Windows events from all cores together were never silent for more than 6.2 ms.
- Blocking one core for 200 ms showed only on that core. Blocking all of them showed a 215 ms gap on every core, while
  371 Windows events still arrived. So a program hogging the CPU looks different from a full stop.

- **Screen off:** all cores still never stopped together, and the longest time with no beat was 16.1 ms. But Windows events
  from all cores together went silent for up to 501 ms, which is normal. So silent events alone prove nothing overnight.
- **CPU samples while every core was blocked for 200 ms:** 199 or 200 on every core, with the screen on and off. A
  healthy PC sent 156 or more in every second, all cores together.
- While the screens woke up, single cores had gaps of up to 216 ms. All of them together did not.

**Not tested:** a real firmware freeze, a heavy game, and Memory Integrity on. That a firmware freeze stops samples is
reasoning, not a measurement.

## Design

### Detecting a freeze

- A time-critical thread loops on `Sleep(1)` and measures each gap with QPC. It runs only while capturing. It does not
  call `timeBeginPeriod`, which could change the behavior being measured.
- A gap of 50 ms to 5,000 ms is a stall. Longer gaps are counted and ignored, since they are usually sleep or a
  debugger. Gaps that overlap a suspend or resume notification are ignored too.
- The thread puts the stall in a small fixed-size queue. The existing session loop turns queued stalls into triggers
  when the engine is free. If an audio or frame trigger from the same freeze is being processed, the stall waits for it
  instead of being dropped. Queue overflows are counted.
- Stalls ignore the target process, because the whole machine is affected. They always count as DANGER, and the
  loading-screen filter never hides them.

### The heartbeat

- One thread per logical core, tied to that core, at time-critical priority. It loops on `Sleep(1)`, which comes to
  about 64 wakes a second, and stores the time in a fixed-size buffer. It runs only while capturing.
- It never triggers a report. It is evidence for a stall the detector found.
- If a thread cannot be tied to its core, that core is not judged.

### Deciding what stopped

The capture window covers 1 second before the stall (the baseline), the stall, and 1 second after it. Two signals are
compared: the heartbeats, and all recorded events including CPU samples ("activity").

"Stopped" means silent for at least the gap minus 20 ms.

| Verdict | Rule |
|---|---|
| `all_cores_silent` | No beat and no activity from any core, all at the same time |
| `interrupts_running` | No beat from any core, but there was activity. Something held programs up while Windows still ran |
| `some_cores_silent` | Some cores were silent while others kept running, or cores went silent at different times |
| `cores_active` | No core's heartbeat stopped. Only the detector was delayed |
| `inconclusive` | See below. The reason is included |

Why no beat and no activity means a freeze: a busy core would have sent samples, and an idle core would have woken for
its heartbeat. A core stuck in a driver counts as busy.

It is `inconclusive` when events were lost near the stall or had not arrived yet, the window was cut short, the kernel
trace was off, or fewer than 75% of cores had a working heartbeat.

If samples are not arriving (fewer than 20 in the baseline second, or switched off), silence is weaker evidence. The
result is then also `inconclusive` when:

- a single driver call (DPC or ISR) ran for at least half of the silence, or
- activity had already been silent for more than half the stall's length at some point in the baseline.

That silence is the one the verdict rests on: of beats and events together, or of events alone with the heartbeat off.

With the heartbeat and samples switched off, only `all_cores_silent`, `interrupts_running` and `inconclusive` are
possible, and the report says so. Most stalls with the screen off will then be `inconclusive`.

Lost events only count if they were lost around the stall. The app currently compares loss counts with the previous
report, which could be hours earlier, so one early loss would spoil a whole night. The session loop will record the loss
count every 2 seconds and compare across the capture window only.

The 20 ms allows for the normal wait before the freeze began. The numbers are starting points, to be checked against
real captures.

- `all_cores_silent` adds the hypothesis `system_wide_execution_blackout`: "All CPU cores stopped at once. A firmware
  interrupt (SMI) or hypervisor stall is likely."
- Otherwise a stall-specific summary is listed first, and the existing hypotheses follow in their usual order. Most of
  them measure waits, and a freeze makes every wait in progress longer, so a long disk read may be an effect.
  - Only a driver call may come before the summary. It must have run for at least half of the stall, and Windows must not
    have been silent for more than half of it. Otherwise the freeze may have made the call longer too.
  - Without an analysis of the stall, the summary comes first.
- The existing "unprofiled hardware or SMI" fallback must not claim a firmware stall when cores were active.

The report states the limits of its evidence. "Long" and "quiet" mean silent for more than half of the stall:

| Verdict | When | What the report adds or says instead |
|---|---|---|
| `all_cores_silent` | Heartbeat off | This is less certain |
| `all_cores_silent` | Windows was also quiet in the baseline | This is less certain |
| `interrupts_running` | Long event silence | For how long Windows recorded nothing, and that a firmware freeze cannot be ruled out. The busiest program is not named, because few samples are left |
| `interrupts_running` | Heartbeat off | Only Stuttometer is known to have been held up, not other programs |
| `interrupts_running` | Cores mostly idle (see below), no long event silence | Stuttometer could not run, but the CPU seems to have been mostly idle and Windows was still handling interrupts. Either Stuttometer itself was paused, or Windows woke programs late. The busiest program is not named, because none kept even one core busy for half of the stall |
| `some_cores_silent`, `cores_active` | Every core quiet (see below), long event silence | Every core stopped responding for part of the stall, for how long Windows recorded nothing, and that a firmware freeze cannot be ruled out |
| `some_cores_silent`, `cores_active` | Every core quiet and cores mostly idle (see below), no long event silence | Stuttometer could not run for part of the stall, but the CPU seems to have been mostly idle and Windows was still handling interrupts |
| `some_cores_silent`, `cores_active` | Every core quiet and not known to be idle, no long event silence | Programs were held up on every core for part of the stall, but Windows was still handling interrupts |

"Every core quiet" means a long time with no beat from any judged core, and a long gap between beats on every core, judged
or not. Without it, these two verdicts keep their usual text. They need this because the stall can be longer than the
freeze: it starts before the freeze, and the detector can wake late.

"Cores mostly idle" means that the heartbeat was on, samples were working, and all of these hold:

- All cores together gave under half of 1 sample per ms per core. The longest event silence does not count as time here,
  because no samples could arrive in it.
- No single core gave half a sample per ms of the stall or more.
- Neither did the busiest program, on all cores together. It is only known for `interrupts_running`.

Otherwise the report keeps its usual text, which can name a program. Limits:

- The rule assumes that a busy core gives 1 sample per ms, the default of Windows. Stuttometer neither sets nor reads that
  interval. If another tool has set it to more than 2 ms, busy cores look idle.
- Stuck cores give no samples either, so the text only says that the CPU "seems to have been" mostly idle.
- On the CI virtual machine, idle cores gave as many samples as busy ones. There, the report keeps its usual text.

### Naming the busy program

For `interrupts_running`, the report names up to two programs that had the most CPU samples during the stall, with their
share of all samples. Programs under 10% are left out, and so are idle samples. The summary names the first one if it
has at least 25%, unless Windows recorded nothing for more than half of the stall or the cores were mostly
idle.

This shows what was running, not what is to blame. A driver that interrupts a program is counted under that program, so
the driver findings in the same report matter too.

### Reporting

- `TriggerSource::SYSTEM_STALL = 7`, shown as "System stall". `TriggerInfo` stays 64 bytes: the start is derived from
  the end time and the duration.
- Reports gain a `system_stall` section: gap, start and end time, verdict, reason, longest silence of all beats and of
  all activity, whether samples were working, and per core the beat count, sample count and longest gap. The report schema goes from 1.6 to 1.7.
- Stalls are left out of the Session Summary for now, so they do not distort frame statistics. The "Events" figure in the
  status bar includes them.
- The capture window for this trigger is the gap plus 1 second, up to 6 seconds.

### Running overnight

- **Auto-save:** the app already has it, off by default. When there is no saved settings file, this build turns it on
  in one-file-per-session mode, saving to `Desktop\Stuttometer Reports`, because the app's
  usual folder under `%LOCALAPPDATA%` is hidden from most people. The Desktop is looked up with
  `SHGetKnownFolderPath(FOLDERID_Desktop)`, since OneDrive often moves it. If the lookup fails, use the app's usual folder. Existing users' settings are untouched.
- **Sleep:** while capturing, ask Windows not to put the PC to sleep. The screen can still turn off.
- **Switches:** two checkboxes in Settings, both on by default: "Detect system stalls" and
  "Use core heartbeat and CPU samples".
- The CLI gets the matching `--no-system-stall` and `--no-core-heartbeat`.
- The settings at the start of a session file say whether each was on, so that a night without reports can be read. The
  heartbeat counts as on only with stall detection on and in a tier with CPU samples.
- The on-screen pop-up stays off by default, as it is today.

The auto-save default, the sleep request, the CI change and this document each get their own commit, so they can be left
out of an upstream pull request.

## Constraints

From `AGENTS.md`: fixed struct sizes, no allocation on hot paths, no `<windows.h>` in core headers, no em dashes,
warnings are errors, one logical phase per commit, no changes under `tests/` until the owner agrees.

This needs new tests for the detector limits, the queue, the verdicts and the JSON. Changing existing tests is only
expected where they check the schema version or list every trigger type. Any other failure is treated as a bug in the
new code.

## Building

GitHub Actions in the fork builds and tests it. Today CI only runs for `main`, so on this branch the workflow also needs
to run on pushes to `system-stall-trigger` and upload the two executables. Neither the release script nor the release
workflow is used.

## Order of work

**Phase 0, throwaway test builds.** Done. The results are above.

**Then, one commit each:** types and labels; detector and queue; heartbeat; verdicts and report; settings, CLI, auto-save and
sleep; tests.

## Checks before it goes out

1. CI passes in Debug and Release, and `stuttometer.exe --self-check` is clean.
2. The phase 0 results hold in the real build: load, steady heartbeat on every core, and no regular event loss.
3. If possible, repeat the heartbeat check with Memory Integrity on.
4. **False alarm:** suspend the app for 1 second. It must report a stall and say `interrupts_running`.
5. **Quiet run:** 1 hour at idle with no reports from this trigger.
6. **Auto-save:** force a stall, then end the app from Task Manager. The report must be in the file.

A real all-cores freeze cannot be produced safely on a healthy PC, so that verdict is covered by unit tests with
made-up events until the affected PC catches one.

## Left to the builder

File layout, names, and the queue and heartbeat buffer implementations.
