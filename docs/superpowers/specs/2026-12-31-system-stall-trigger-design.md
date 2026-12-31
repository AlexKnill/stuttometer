# System stall trigger: design

Status: revision 2, waiting for approval. Base: upstream acf162f.

Revision 1 was approved on 2026-12-31. Revision 2 replaces CPU samples with a heartbeat thread on each core, because
the phase 0 tests showed that samples cannot do the job. See "What phase 0 showed".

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
| **D. Our own heartbeat (proposed)** | One small thread per core wakes about 64 times a second and notes the time. Used together with C's events | Steady on every core, tiny cost. Wakes idle cores |

**D may change what it measures.** Waking every core 64 times a second could hide a freeze that only happens in deep
idle. So the heartbeat has its own switch, separate from the detector. If a night with it on catches nothing, the next
night runs with it off.

## What phase 0 showed

One Windows 11 PC, 12 logical cores, 275 seconds each with the heartbeat on at idle and in a light game (about 8% CPU).

| | CPU samples | Heartbeat |
|---|---|---|
| Longest silence on a core | 0.4 to 1.1 seconds on 11 of 12 cores | 31 ms |
| Times all cores stopped together for 50 ms or more | not measured | 0 |
| Longest time with no beat from any core | not applicable | 16.6 ms |
| Added load | about 0.5 points of CPU at idle, too small to measure in the game | about 0.02% of CPU for the tool itself |

- Windows events from all cores together were never silent for more than 6.2 ms.
- Blocking one core for 200 ms showed only on that core. Blocking all of them showed a 215 ms gap on every core, while
  371 Windows events still arrived. So a program hogging the CPU looks different from a full stop.

**Not tested:** a real firmware freeze, a heavy game, Memory Integrity on, and the screen off. The 6 ms event rhythm
may come from the display, so it may disappear when the screen turns off.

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

The capture window covers 1 second before the stall (the baseline), the stall, and the normal time after it. Two
signals are compared: the heartbeats, and the Windows events from all cores taken together.

"Stopped" means silent for at least the gap minus 20 ms.

| Verdict | Rule |
|---|---|
| `all_cores_silent` | No beat and no Windows event from any core |
| `interrupts_running` | No beat from any core, but Windows events kept arriving. Something held programs up while the cores still ran |
| `some_cores_silent` | At least one core's heartbeat stopped, but not all |
| `cores_active` | No core's heartbeat stopped. Only the detector was delayed |
| `inconclusive` | See below. The reason is included |

It is `inconclusive` when events were lost near the stall or had not arrived yet, the window was cut short, the kernel
trace was off, or fewer than 75% of cores had a working heartbeat. It is also `inconclusive` when a single driver call
(DPC or ISR) covers the whole silence, because a freeze during that call and a stuck driver look the same. It is also `inconclusive` when no core beat and no event arrived, but events had already been silent
for more than half the stall's length at some point in the baseline. Then the silence proves nothing. This covers a PC
that goes very quiet with the screen off.

With the heartbeat switched off, only the Windows events are left. The verdict is then `all_cores_silent`,
`interrupts_running` or `inconclusive`, and the report says the heartbeat was off.

Lost events only count if they were lost around the stall. The app currently compares loss counts with the previous
report, which could be hours earlier, so one early loss would spoil a whole night. The session loop will record the loss
count every 2 seconds and compare across the capture window only.

The 20 ms allows for the normal wait before the freeze began. The numbers are starting points, to be checked against
real captures.

- `all_cores_silent` adds the hypothesis `system_wide_execution_blackout`: "All CPU cores stopped at once. A firmware
  interrupt (SMI) or hypervisor stall is likely."
- Otherwise the existing hypotheses rank as they do now, with a stall-specific summary if none fit. The existing
  "unprofiled hardware or SMI" fallback must not claim a firmware stall when cores were active.

### Reporting

- `TriggerSource::SYSTEM_STALL = 7`, shown as "System stall". `TriggerInfo` stays 64 bytes: the start is derived from
  the end time and the duration.
- Reports gain a `system_stall` section: gap, start and end time, verdict, reason, longest silence of all beats and of
  all events, and per core the beat count and longest gap. The report schema goes from 1.6 to 1.7.
- Stalls are left out of the session's stutter counts for now, so they do not distort frame statistics.
- The capture window for this trigger is the gap plus 1 second, up to 6 seconds.

### Running overnight

- **Auto-save:** the app already has it, off by default. When there is no saved settings file, this build turns it on
  in one-file-per-session mode, saving to `Desktop\Stuttometer Reports`, because the app's
  usual folder under `%LOCALAPPDATA%` is hidden from most people. The Desktop is looked up with
  `SHGetKnownFolderPath(FOLDERID_Desktop)`, since OneDrive often moves it. If the lookup fails, use the app's usual folder. Existing users' settings are untouched.
- **Sleep:** while capturing, ask Windows not to put the PC to sleep. The screen can still turn off.
- **Switches:** two checkboxes in Settings, both on by default: "Detect system stalls" and
  "Use core heartbeat".
- The CLI gets the matching `--no-system-stall` and `--no-core-heartbeat`.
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

**Phase 0, throwaway test builds.** Done, except for one 10-minute run with the screen off. That run does not block the
plan, but it must pass before the build goes out.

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
