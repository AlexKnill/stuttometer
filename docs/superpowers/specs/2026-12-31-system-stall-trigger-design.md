# System stall trigger: design

Status: draft, waiting for approval. Base: upstream acf162f.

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
- Threshold fields in Settings, new translations, session statistics.

## What would make it a failure

- Reporting "all cores stopped" when they did not. An honest "inconclusive" is always better.
- Missing the freeze because another trigger fired first.

## Approaches

How to tell that every core stopped:

| | How | Trade-off |
|---|---|---|
| **A. CPU samples (picked)** | Turn on Windows' sampled profile events, about 1,000 per second per core, as a heartbeat | Steady signal, including at idle. About 24,000 events per second on a 24-thread CPU |
| B. Samples plus context switches | Also record every thread switch | Shows what was running, but can overwrite evidence in busy games |
| C. Interrupts and DPCs only | What the default tier records today | No new load, but idle cores are often quiet, so it is weakest at idle |

Picked: A, if the extra load is small. If it measures at 1% of total CPU or more, fall back to C. The analysis is the
same for both; C will answer "inconclusive" more often.

**A may change what it measures.** Waking every core 1,000 times a second keeps it out of deep idle, and these freezes
happen at idle. So the samples have their own switch, separate from the detector. If a night with samples on catches
nothing, the next night runs with them off.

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

### Deciding what stopped

The capture window covers 1 second before the stall (the baseline), the stall, and the normal time after it.

1. From the baseline, find which cores were sending a steady heartbeat. Only those cores are judged.
2. Find the longest stretch inside the stall when no judged core recorded any event: the common silence.
3. Give one verdict:

| Verdict | Rule |
|---|---|
| `all_cores_silent` | Common silence is at least the gap minus 20 ms, and at least 75% of logical cores could be judged |
| `some_cores_silent` | At least one judged core was silent that long, but not all |
| `cores_active` | No judged core was silent that long |
| `inconclusive` | Events were lost near the stall, too few cores could be judged, or the window was cut short. The reason is included |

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
- Reports gain a `system_stall` section: gap, start and end time, verdict, reason, common silence, and per core the
  baseline rate, event count and longest silence. The report schema goes from 1.6 to 1.7.
- Stalls are left out of the session's stutter counts for now, so they do not distort frame statistics.
- New labels use the English text in all three languages for now, because the app will not compile with empty ones.
- The capture window for this trigger is the gap plus 1 second, up to 6 seconds.

### Running overnight

- **Auto-save:** the app already has it, off by default. When there is no saved settings file, this build turns it on
  in one-file-per-session mode, saving to `Desktop\Stuttometer Reports`, because the app's
  usual folder under `%LOCALAPPDATA%` is hidden from most people. The Desktop is looked up with
  `SHGetKnownFolderPath(FOLDERID_Desktop)`, since OneDrive often moves it. If the lookup fails, use the app's usual folder. Existing users' settings are untouched.
- **Sleep:** while capturing, ask Windows not to put the PC to sleep. The screen can still turn off.
- **Switches:** two checkboxes in Settings, both on by default: "Detect system stalls" and "Use CPU samples".
- The CLI gets the matching `--no-system-stall` and `--no-cpu-samples`.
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

**Phase 0, a throwaway test build.** Upstream has the code for CPU samples but nothing turns it on, so it may never have
run on a real PC. Before building on it, a small test build turns samples on and logs, per core and per second, how many
arrive, plus lost events and CPU use. Run it for 10 minutes at idle and 10 minutes in a game. This decides A or C.

**Then, one commit each:** types and labels; detector and queue; verdicts and report; settings, CLI, auto-save and
sleep; tests.

## Checks before it goes out

1. CI passes in Debug and Release, and `stuttometer.exe --self-check` is clean.
2. The phase 0 results hold in the real build: load, steady heartbeat on idle cores, and no regular event loss.
3. If possible, repeat the heartbeat check with Memory Integrity on.
4. **False alarm:** suspend the app for 1 second. It must report a stall and must not say `all_cores_silent`.
5. **Quiet run:** 1 hour at idle with no reports from this trigger.
6. **Auto-save:** force a stall, then end the app from Task Manager. The report must be in the file.

A real all-cores freeze cannot be produced safely on a healthy PC, so that verdict is covered by unit tests with
made-up events until the affected PC catches one.

## Left to the builder

File layout, names, the queue implementation, and the exact baseline rate that counts as a steady heartbeat.
