#include "gui_i18n.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace stuttometer::gui::i18n {

namespace {

constexpr std::array<std::wstring_view, kStrCount> kTable = {{
    // General / Common
    /* AppTitle */                     L"Stuttometer",
    /* Ok */                           L"OK",
    /* Cancel */                       L"Cancel",
    /* Save */                         L"Save",
    /* Close */                        L"Close",
    /* Apply */                        L"Apply",
    /* ResetDefaults */                L"Reset Defaults",
    /* Browse */                       L"Browse",
    /* Copy */                         L"Copy",
    /* Export */                       L"Export",
    /* Yes */                          L"Yes",
    /* No */                           L"No",
    /* None */                         L"None",
    /* Unknown */                      L"Unknown",
    /* Other */                        L"Other",
    /* AutoDetect */                   L"Auto",
    /* Enabled */                      L"Enabled",
    /* Disabled */                     L"Disabled",

    // Main Window - Header & Controls
    /* BtnStart */                     L"Start",
    /* BtnStop */                      L"Stop",
    /* BtnStarting */                  L"Starting...",
    /* BtnStopping */                  L"Stopping...",
    /* BtnSettings */                  L"Settings",
    /* BtnBenchmark */                 L"Session Summary",
    /* BtnExportJson */                L"Export JSON",
    /* BtnCopyJson */                  L"Copy JSON",
    /* BtnExportCsv */                 L"Export CSV",
    /* BtnExportCard */                L"Export Card",
    /* BtnClear */                     L"Clear",
    /* BtnOpenReports */               L"Open Reports",
    /* LblTargetProcess */             L"Target:",
    /* LblSeverityFilter */            L"Filter:",
    /* ProcessAllSystemWide */         L"All Processes (System-Wide)",
    /* ProcessWaitingSuffix */         L" (Waiting)",
    /* FilterAll */                    L"All Events",
    /* FilterWarningDanger */          L"Noticeable & Severe",
    /* FilterDangerOnly */             L"Severe Only",
    /* TooltipStart */                 L"Start ETW stutter capture",
    /* TooltipStop */                  L"Stop the active capture session",
    /* TooltipSettings */              L"Open capture and UI settings",
    /* TooltipBenchmark */             L"Open session benchmark summary",
    /* TooltipRefreshProcesses */      L"Refresh running process list",
    /* TooltipSeverityFilter */        L"Filter captured events by severity",
    /* TooltipTargetProcess */         L"Choose a specific process or monitor system-wide",
    /* TooltipClear */                 L"Clear captured events from the list",
    /* TooltipExportCard */            L"Save selected event as PNG card",
    /* TooltipExportJson */            L"Export selected event to JSON",
    /* TooltipExportCsv */             L"Export captured events to CSV",

    // Main Window - Status / Metrics / Banners
    /* StatusIdle */                   L"Idle",
    /* StatusStarting */               L"Starting ETW session...",
    /* StatusRunning */                L"Capturing",
    /* StatusDegradedUserOnly */       L"Capturing (User ETW only)",
    /* StatusDegradedKernelOnly */     L"Capturing (Kernel ETW only)",
    /* StatusStopping */               L"Stopping...",
    /* StatusNoTarget */               L"All processes",
    /* StatusWaitingTarget */          L"Waiting for target...",
    /* StatusAttachedTarget */         L"Attached",
    /* MetricsSummaryFmt */            L"Time: {0}  |  Events: {1}  |  Audio: {2}",
    /* BannerCaptureFailedFmt */       L"Capture failed to start ({0})",
    /* BannerPrewarmUnavailableFmt */  L"ETW pre-warm unavailable ({0})",
    /* BannerKernelInactiveFmt */      L"Kernel ETW inactive ({0})",
    /* BannerUserInactiveFmt */        L"User ETW inactive ({0})",
    /* BannerDriverHintFmt */          L" [Driver: {0}]",
    /* BannerStartBeforeGameHint */    L" Try starting capture before launching the game.",
    /* TagLoading */                   L" [Loading]",
    /* TagTransition */                L" [Transition]",
    /* TagMinor */                     L" [Minor]",

    // Main Window - ListView Columns
    /* ColTime */                      L"Time",
    /* ColProcess */                   L"Target Process",
    /* ColSeverity */                  L"Severity",
    /* ColDuration */                  L"Duration",
    /* ColAttribution */               L"Attribution",
    /* ColReason */                    L"Trigger Reason",
    /* ColHypothesis */                L"Primary Culprit / Hypothesis",
    /* ColConfidence */                L"Confidence",

    // Main Window - Inspector
    /* InspectorTitle */               L"Event Inspector",
    /* InspectorEmptyPrompt */         L"Select a stutter event to inspect diagnostics.",
    /* InspectorProcess */             L"Process",
    /* InspectorTrigger */             L"Trigger",
    /* InspectorDuration */            L"Duration",
    /* InspectorAttribution */         L"Attribution",
    /* InspectorConfidence */          L"Confidence",
    /* InspectorHypothesis */          L"Hypothesis",
    /* InspectorDetails */             L"Details",
    /* InspectorEvidence */            L"Evidence",
    /* InspectorFrameTimeline */       L"Frame Timeline",
    /* InspectorRawEvents */           L"Raw Events",
    /* InspectorCulprit */             L"Culprit",
    /* InspectorDurationBreakdown */   L"Duration Breakdown",
    /* InspectorDroppedEvents */       L"Dropped ETW events",

    // Main Window - Dialogs / Messages
    /* MsgNoStutterSelected */         L"No stutter event is selected.",
    /* MsgExportSuccessFmt */          L"Saved to {0}",
    /* MsgExportFailedFmt */           L"Failed to save file: {0}",
    /* MsgCopiedToClipboard */         L"Copied to clipboard.",
    /* MsgConfirmClearTitle */         L"Clear Events",
    /* MsgConfirmClearBody */          L"Clear all captured stutter events from the current view?",
    /* MsgBenchmarkUnavailable */      L"No active benchmark data yet.",

    // Attribution Tags
    /* AttrGameEngine */               L"GAME ENGINE",
    /* AttrDwmComposition */           L"DWM COMPOSITION",
    /* AttrExternalContention */       L"EXTERNAL CONTENTION",
    /* AttrUnknown */                  L"UNKNOWN",

    // Severity Levels
    /* SevNormal */                    L"Normal",
    /* SevWarning */                   L"Warning",
    /* SevDanger */                    L"Danger",

    // Display Reasons
    /* ReasonStaticThreshold */        L"Static Threshold",
    /* ReasonRelativeSpike */          L"Relative Spike",
    /* ReasonStatisticalOutlier */     L"Statistical Outlier",
    /* ReasonCadenceJudder */          L"Cadence Judder",
    /* ReasonAudioUnderrun */          L"Audio Underrun",
    /* ReasonDwmCompositorGlitch */    L"DWM Compositor Glitch",
    /* ReasonSystemStall */            L"Response gap",

    // Display Sources
    /* SourceDxgiPresent */            L"DXGI Present",
    /* SourceAudioGlitch */            L"Audio Glitch",
    /* SourceManual */                 L"Manual",
    /* SourceKernelFrameStall */       L"Kernel Frame Stall",
    /* SourceDwmGlitch */              L"DWM Glitch",
    /* SourcePacingJudder */           L"Pacing Judder",
    /* SourceSystemStall */            L"System stall",

    // Display Hypotheses
    /* HypDpcIsrSpike */               L"DPC / ISR Execution Spike",
    /* HypDiskIoStall */               L"Disk I/O Latency Stall",
    /* HypContextSwitchInterference */ L"Thread Preemption & Scheduling Contention",
    /* HypGpuPipelineStall */          L"GPU Pipeline / Shader Execution Stall",
    /* HypDwmCompositorStall */        L"Desktop Window Manager (DWM) Compositor Stall",
    /* HypPageFaultStall */            L"Hard Page Fault Latency Stall",
    /* HypThermalThrottle */           L"Hardware Thermal Throttling",
    /* HypAntimalwareInterference */   L"Antimalware Real-Time Scan Contention",
    /* HypD3d12ShaderCompile */        L"D3D12 Shader / PSO Compilation Stall",
    /* HypVramExhaustion */            L"VRAM Eviction & PCIe Paging Stall",
    /* HypVirtualAllocStall */         L"VirtualAlloc Allocation Latency Stall",
    /* HypWorkingSetTrimStall */       L"Low-Memory Working Set Trim Stall",
    /* HypPhysicalAllocStall */        L"Contiguous Physical Memory Allocation Stall",
    /* HypFramePacingJudder */         L"Presentation Frame Pacing Judder",
    /* HypUnprofiledHardwareSmi */     L"Unprofiled Hardware or Firmware SMI Stall",
    /* HypSystemWideBlackout */        L"All CPU cores stopped",
    /* HypSystemStallUnexplained */    L"System stall details",
    /* HypInsufficientEvidence */      L"Insufficient Diagnostic Evidence",
    /* HypUnattributed */              L"Unattributed Anomaly",

    // Synthetic Process Names
    /* ProcSystemAudio */              L"System Audio",
    /* ProcDesktopDwm */               L"Desktop (DWM)",
    /* ProcSystemWide */               L"System-Wide",

    // ETW Errors
    /* EtwErrSuccess */                L"Success",
    /* EtwErrAccessDeniedElevated */   L"Error 5: Access denied (already elevated; ETW session blocked by kernel anti-cheat such as EA AntiCheat / Javelin or security policy. Try starting capture before launching the game)",
    /* EtwErrAccessDeniedNotElevated */L"Error 5: Access denied (run as Administrator with SeSystemProfilePrivilege)",
    /* EtwErrInvalidParam */           L"Error 87: Invalid ETW session parameter",
    /* EtwErrAlreadyExists */          L"Error 183: Trace session already owned by another tool (e.g. WPA, xperf, PresentMon, or Antivirus)",
    /* EtwErrNoSystemResources */      L"Error 1450: Insufficient system resources for ETW session (active ETW session or system logger slot limit reached)",
    /* EtwErrNotFound */               L"Error 1168: Required ETW provider or schema not found",
    /* EtwErrGenericFmt */             L"Error {0}",

    // Settings Dialog
    /* SettingsTitle */                L"Settings",
    /* SettingsTabGeneral */           L"General Preferences",
    /* SettingsTabDetection */         L"Kernel & System Anomaly Thresholds",
    /* SettingsTabPacing */            L"Frame Pacing & Judder Triggers",
    /* SettingsTabAlerts */            L"Alerts",
    /* SettingsTabCapture */           L"Capture",
    /* SettingsTabAdvanced */          L"Advanced Engine & Buffer Tuning",
    /* SettingsUiScale */              L"UI Scale",
    /* SettingsAutoStart */            L"Auto-start capture",
    /* SettingsMinimizeToTray */       L"Minimize to tray",
    /* SettingsStartMinimized */       L"Start minimized",
    /* SettingsPrewarmEtw */           L"Pre-warm ETW sessions on launch",
    /* SettingsPrewarmEtwHint */       L"Keeps idle ETW sessions ready so anti-cheat games do not block capture.",
    /* SettingsPreset */               L"Detection Preset",
    /* SettingsProviderTier */         L"Provider Tier",
    /* SettingsMinFps */               L"Min FPS Threshold",
    /* SettingsCooldownSec */          L"Trigger Cooldown (s)",
    /* SettingsMinSeverity */          L"Min Severity to Report",
    /* SettingsSuppressTransitions */  L"Suppress loading/transition stutters",
    /* SettingsPacingProfile */        L"Pacing Profile",
    /* SettingsSpikeMultiplier */      L"Spike Multiplier",
    /* SettingsMinDeltaMs */           L"Min Delta (ms)",
    /* SettingsMinMissedVblanks */     L"Min Missed VBlanks",
    /* SettingsAudioAlerts */          L"Audio Alert Cues",
    /* SettingsOsdEnabled */           L"Show OSD Toast",
    /* SettingsOsdDurationMs */        L"OSD Duration (ms)",
    /* SettingsOsdPosition */          L"OSD Position",
    /* SettingsReportsDir */           L"Reports Directory",
    /* SettingsAutoExportJson */       L"Auto-export JSON reports",
    /* SettingsRedactIds */            L"Redact PID/TID and paths",
    /* SettingsRedactAddresses */      L"Redact routine addresses",
    /* SettingsNdjsonDump */           L"Enable NDJSON raw dump",
    /* SettingsSavedNotice */          L"Settings saved.",
    /* SettingsRestartRequiredNotice */L"Some changes apply to the next capture session.",
    /* SettingsInvalidValueTitle */    L"Invalid Setting",

    // Benchmark View
    /* BenchTitle */                   L"Session Benchmark",
    /* BenchNoData */                  L"No benchmark data recorded yet.",
    /* BenchDuration */                L"Duration",
    /* BenchTotalTriggers */           L"Total Triggers",
    /* BenchStuttersDetected */        L"Stutters Detected",
    /* BenchMinorStutters */           L"Minor Stutters",
    /* BenchSuppressedTransitions */   L"Suppressed Transitions",
    /* BenchAvgFrametime */            L"Avg Frametime",
    /* BenchMaxFrametime */            L"Max Frametime",
    /* BenchP99Frametime */            L"P99 Frametime",
    /* BenchFgMultiplier */            L"Frame Gen Detected",
    /* BenchTopHypotheses */           L"Top Stutter Causes",
    /* BenchTopCulprits */             L"Top Culprits",
    /* BenchExportJson */              L"Export JSON",
    /* BenchExportCsv */               L"Export CSV",
    /* BenchCopySummary */             L"Copy Summary",
    /* BenchRedactToggle */            L"Redact sensitive data",
    /* BenchRefresh */                 L"Refresh",

    // Card Renderer
    /* CardTitlePrefix */              L"STUTTER REPORT",
    /* CardDurationLabel */            L"DURATION",
    /* CardThresholdLabel */           L"THRESHOLD",
    /* CardVblankLabel */              L"VBLANK",
    /* CardConfidenceLabel */          L"CONFIDENCE",
    /* CardCulpritLabel */             L"CULPRIT",
    /* CardSourceLabel */              L"SOURCE",
    /* CardReasonLabel */              L"TRIGGER",
    /* CardHypothesisLabel */          L"DIAGNOSIS",
    /* CardTimelineTitle */            L"FRAME TIMELINE",
    /* CardTriggerFrame */             L"Trigger",
    /* CardPreWindow */                L"Pre",
    /* CardPostWindow */               L"Post",
    /* CardDroppedWarningFmt */        L"Dropped: {0} events",
    /* CardFooterBrand */              L"Generated by Stuttometer",
    /* CardEvidenceTitle */            L"TOP EVIDENCE",

    // OSD Toast
    /* OsdStutterDetected */           L"STUTTER",
    /* OsdGlitchCountFmt */            L"{0} glitches",
    /* OsdConfidenceFmt */             L"{0}% CONF",
    /* OsdCulpritFmt */                L"Culprit: {0}",
    /* OsdSourceLabel */               L"Source",

    // Export Utils
    /* ExportFilterJson */             L"JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0",
    /* ExportFilterCsv */              L"CSV Files (*.csv)\0*.csv\0All Files (*.*)\0*.*\0",
    /* ExportFilterPng */              L"PNG Images (*.png)\0*.png\0All Files (*.*)\0*.*\0",
    /* ExportTitleJson */              L"Export JSON Report",
    /* ExportTitleCsv */               L"Export CSV Report",
    /* ExportTitlePng */               L"Save Diagnostic Card",

    // Controller / Log messages
    /* LogNotElevatedWarning */        L"Warning: Process is not elevated. Kernel ETW tracing may fail with Error 5.",
    /* LogPrewarmStarted */            L"ETW sessions pre-warmed.",
    /* LogPrewarmFailedFmt */          L"ETW pre-warm failed: {0}",
    /* LogSessionStarted */            L"Capture session started.",
    /* LogSessionStopped */            L"Capture session stopped.",
    /* LogSessionStartFailedFmt */     L"Failed to start capture session: {0}",
    /* LogTargetAttachedFmt */         L"Attached to target PID {0}.",
    /* LogTargetDetachedFmt */         L"Target PID {0} exited.",
    /* LogKernelDegraded */            L"Kernel ETW inactive; continuing with User ETW.",
    /* LogUserDegraded */              L"User ETW inactive; continuing with Kernel ETW.",
    /* LogConsumerFailed */            L"ETW consumer thread stopped unexpectedly.",

    // Additional UI feedback & cadence labels
    /* FeedbackCopied */               L"Copied \u2713",
    /* FeedbackExported */             L"Exported \u2713",
    /* FeedbackFailed */               L"Failed \u2715",
    /* BtnCopyCard */                  L"Copy Card",
    /* BtnBrowseShort */               L"Browse",
    /* BenchNoActiveSession */         L"No Active Capture Session",
    /* BenchCadenceTitle */            L"Presentation Cadence",
    /* BenchCadenceNoTarget */         L"Select a target process on the main dashboard to track presentation cadence.",
    /* BenchCadenceMonitorAll */       L"Cadence telemetry is tracked per-process (select a target process for pacing analysis).",
    /* BenchCadenceWaiting */          L"Waiting for frame telemetry (\u22658 frames required for baseline)...",
    /* MetricsSummaryNoAudioFmt */     L"Time: {0}  |  Events: {1}",
    /* OsdAudioGlitchFmt */            L"AUDIO GLITCH (x{0})",
    /* GlitchCountFmt */               L"Glitch (x{0})",
    /* EmptyActiveTitle */             L"Actively Monitoring for Stutters...",
    /* EmptyActiveSub */               L"Trace buffers recording. Stutter events and root-cause diagnoses will appear here when detected.",
    /* EmptyStartingTitle */           L"Starting Trace Sessions...",
    /* EmptyStartingSub */             L"Initializing kernel and user ETW event providers...",
    /* EmptyStoppingTitle */           L"Stopping Trace Sessions...",
    /* EmptyStoppingSub */             L"Flushing in-flight buffers and stopping trace sessions...",
    /* EmptyIdleTitle */               L"No Stutter Events Detected",
    /* EmptyIdleSubFmt */              L"Click 'Start' or press {0} to monitor frame drops and ETW telemetry.",
    /* AttrTitleGameEngine */          L"Game Engine",
    /* AttrTitleDwmComposition */      L"DWM Composition",
    /* AttrTitleExternalContention */  L"External Contention",
    /* AttrTitleUnknown */             L"Unknown",

    // Phase R3A: Main Window status, modes, tooltips, Inspector & dialogs
    /* StatusIdleReady */              L"IDLE",
    /* StatusIdleComplete */           L"IDLE (Session Complete)",
    /* StatusIdleCompleteDegraded */   L"IDLE (Session Complete - Degraded)",
    /* StatusIdleReadyDegraded */      L"IDLE (Ready - Last session degraded)",
    /* StatusIdleStartFailed */        L"IDLE (Start Failed)",
    /* StatusWaitingArmedFmt */        L"WAITING (Armed for {0})",
    /* StatusWaitingArmedDegradedFmt */L"WAITING (Armed for {0}) [DEGRADED]",
    /* ModeStaticAuto */               L"Trigger Mode: Static (Auto Floor)",
    /* ModeStaticFpsFmt */             L"Trigger Mode: Static ({0} FPS Floor)",
    /* ModeDetBalanced */              L"Detection: Balanced",
    /* ModeDetCompetitive */           L"Detection: Competitive",
    /* ModeDetConservative */          L"Detection: Conservative",
    /* ModeDetForensic */              L"Detection: Forensic",
    /* ModeDetCustom */                L"Detection: Custom",
    /* SevTooltipBase */               L"Filters which captured reports are displayed in the list. Detection sensitivity and minor-event capture are controlled by the Detection Preset in Settings.",
    /* SevTooltipNoteFmt */            L"\nNote: The active preset gates out {0} before reporting; switch to Forensic in Settings to capture all events.",
    /* SevTooltipBelowSevere */        L"events below Severe",
    /* SevTooltipBelowNoticeable */    L"events below Noticeable",
    /* InspectorHeaderTitle */         L"Diagnostic Report Inspector",
    /* InspectorEventTitleFmt */       L"Event #{0} - {1}",
    /* InspectorConfBadgeFmt */        L"{0}% Conf",
    /* InspectorFramesBadgeFmt */      L"{0} Frames",
    /* InspectorNoSelection */         L"No stutter event selected.",
    /* InspectorSelectHint */          L"Select an entry from the list above to inspect root-cause analysis, confidence factors, and supporting evidence timeline.",
    /* InspectorLogsHeader */          L"ENGINE LOGS & DIAGNOSTIC MESSAGES:",
    /* InspectorBannerFmt */           L"[DIAGNOSTIC REPORT INSPECTOR] Event #{0} | {1}",
    /* InspectorLblTargetProcess */    L"TARGET PROCESS:",
    /* InspectorLblAudioOrigin */      L"AUDIO ORIGIN:",
    /* InspectorLblAttribution */      L"ATTRIBUTION:",
    /* InspectorLblRetainedFrames */   L"RETAINED FRAMES:",
    /* InspectorLblTriggerCause */     L"TRIGGER CAUSE:",
    /* InspectorLblBaselineDelivery */ L"BASELINE DELIVERY:",
    /* InspectorLblJudderSpan */       L"JUDDER EPISODE SPAN:",
    /* InspectorLblAudioGlitch */      L"AUDIO GLITCH:",
    /* InspectorLblStutterDuration */  L"STUTTER DURATION:",
    /* InspectorLblStallDuration */    L"STALL DURATION:",
    /* InspectorLblCaptureWindow */    L"CAPTURE WINDOW:",
    /* InspectorLblProviderTier */     L"PROVIDER TIER:",
    /* InspectorLblEventContext */     L"EVENT CONTEXT:",
    /* InspectorNoAnomalies */         L"ROOT-CAUSE DIAGNOSIS: No anomalies detected exceeding thresholds.",
    /* InspectorRankedDiagnoses */     L"RANKED ROOT-CAUSE DIAGNOSES:",
    /* InspectorRankFmt */             L"Rank #{0}: {1}",
    /* InspectorConfidenceFmt */       L"Confidence: {0}%",
    /* InspectorSummaryLbl */          L"Summary:",
    /* InspectorEvidenceHeaderFmt */   L"Supporting Evidence Timeline ({0} items):",
    /* InspectorMetricsHeader */       L"FLIGHT RECORDER METRICS:",
    /* InspectorTotalEventsFmt */      L"Total Events: {0}",
    /* InspectorInactiveTag */         L"(inactive)",
    /* MsgCaptureAlreadyActive */      L"Capture session is already active or starting.",
    /* MsgCaptureNoticeTitle */        L"Capture Notice",
    /* BrowseExeFilter */              L"Executable files (*.exe)",
    /* BrowseAllFilter */              L"All files (*.*)",
    /* BrowseTargetTitle */            L"Select Target Executable",

    // Phase R3A: Card Renderer & OSD Toast
    /* CardStallDuration */            L"Stall Duration",
    /* CardJudderSpan */               L"Judder Span",
    /* CardEffectiveFramerate */       L"Effective Framerate",
    /* CardTriggerLabel */             L"Trigger",
    /* CardExecutionThread */          L"Execution Thread",
    /* CardUnconfirmed */              L"Unconfirmed",
    /* CardConfidencePctFmt */         L"{0}% Confidence",
    /* CardNoConclusiveDiag */         L"No conclusive diagnosis available for this event.",
    /* CardWarnDegradedAndLossFmt */   L"[!] Degraded Capture: Kernel ETW inactive | Telemetry Loss: {0} event(s)",
    /* CardWarnLossFmt */              L"[!] Telemetry Loss: {0} event(s) dropped upstream",
    /* CardWarnDegradedFull */         L"[!] Degraded Capture: Kernel ETW inactive (DPC/ISR, Disk, CSwitch, Page Fault unavailable)",
    /* CardWarnDegradedStd */          L"[!] Degraded Capture: Kernel ETW inactive (DPC/ISR, Disk, Page Fault unavailable)",
    /* CardAudioUnderrunSub */         L"Audio buffer underrun",
    /* CardJudderSubFmt */             L"{0} alternations \u00B7 {1}% swing",
    /* CardRatioOverBaseFmt */         L"{0}x over {1} ms baseline",
    /* CardSpikeRatioFmt */            L"{0}x spike ratio",
    /* CardSingleFrameStall */         L"Single-frame stall",
    /* CardAudioOnlyEvent */           L"Audio-only event",
    /* CardNoTimelineSamples */        L"No frame timeline samples",
    /* CardZeroFrameDuration */        L"Zero frame duration",
    /* CardBaselineUnavailable */      L"Baseline framerate unavailable",
    /* CardDropDuringStallFmt */       L"-{0}% drop during stall",
    /* CardWithinBaseline */           L"Within baseline",
    /* CardLoadingScreen */            L"Loading Screen",
    /* CardStateTransition */          L"State Transition",
    /* CardCpuCoreFmt */               L"CPU Core {0}",
    /* CardAudioTimelineTitle */       L"Audio Underrun Timeline",
    /* CardFrameTimelineTitle */       L"Frame Pacing Timeline",
    /* CardAudioCapturedVia */         L"Audio buffer underrun captured via Microsoft-Windows-Audio",
    /* CardNoTimelinePoints */         L"No frame timeline points recorded in retained window",
    /* CardTriggerAxisMs */            L"Trigger (0 ms)",
    /* CardTriggerAxisSec */           L"Trigger (0.0 s)",
    /* CardFooterDesc */               L"Stuttometer - Real-Time Windows ETW Stutter & Glitch Diagnostic Utility",
    /* CardMetaFramesFmt */            L"{0} frames",
    /* CardMetaWindowFmt */            L"{0} window",
    /* CardMetaAvgFmt */               L"avg {0} ms",
    /* OsdNoDiagnosis */               L"No diagnosis hypothesis",

    // Phase R3A: Controller logs
    /* LogWatcherAttachedFmt */        L"[WATCHER] Attached to {0} (PID {1})",
    /* LogWatcherDetachedFmt */        L"[WATCHER] Target closed - session complete ({0})",
    /* LogAutoSaveDirFailedFmt */      L"[STUTTOMETER] Error: Failed to create auto-save directory: {0}",
    /* LogAutoSaveBundleEnabled */     L"[STUTTOMETER] Auto-saving session bundle enabled.",
    /* LogAutoSaveBundleFailed */      L"[STUTTOMETER] Warning: Failed to open session bundle file.",
    /* LogAutoSaveReportsEnabled */    L"[STUTTOMETER] Auto-saving reports to directory enabled.",
    /* LogAllConsumersStopped */       L"[STUTTOMETER] Error: All active ETW trace consumers terminated unexpectedly.",
    /* LogKeepAwakeFailed */           L"[STUTTOMETER] Warning: The PC may go to sleep during this session.",

    // Phase R3B: Benchmark View
    /* BenchResetBtn */                L"Reset",
    /* BenchKpiAvgFps */               L"Avg FPS",
    /* BenchKpi1PctLow */              L"1% Low",
    /* BenchKpi01PctLow */             L"0.1% Low",
    /* BenchKpiTotalStall */           L"Total Stall",
    /* BenchKpiWorstStutter */         L"Worst Stutter",
    /* BenchKpiMinorFiltered */        L"Minor (Filtered)",
    /* BenchColHypothesis */           L"HYPOTHESIS",
    /* BenchColTopDriver */            L"TOP DRIVER",
    /* BenchColCount */                L"COUNT",
    /* BenchColTotalStall */           L"TOTAL STALL",
    /* BenchColStallPct */             L"STALL %",
    /* BenchSubMonitorAllAudioFmt */   L"Monitor-All  |  Stutters: {0}  |  Audio: {1}",
    /* BenchSubMonitorAllFmt */        L"Monitor-All  |  Stutters Detected: {0}",
    /* BenchSubWaitingTargetFmt */     L"Waiting for {0}...",
    /* BenchSubActiveSystemWide */     L"Session active - monitoring system-wide",
    /* BenchSubActiveWaitingFrames */  L"Session active - waiting for frames...",
    /* BenchSubIdleStart */            L"Session idle - click Start to begin monitoring",
    /* BenchSubMetricsAudioFmt */      L"Duration: {0}  |  Total Frames: {1}  |  Stutters: {2}  |  Audio: {3}",
    /* BenchSubMetricsFmt */           L"Duration: {0}  |  Total Frames: {1}  |  Stutters Detected: {2}",
    /* BenchCadenceBaseline */         L"Baseline Cadence",
    /* BenchCadenceDynTrigger */       L"Dynamic Trigger",
    /* BenchCadenceStaticThresh */     L"Static Threshold",
    /* BenchCadenceActiveProfile */    L"Active Profile",
    /* BenchCadenceBindingFloor */     L"Binding Floor",
    /* BenchCadenceUnfocusedSkip */    L"Unfocused Skip",
    /* BenchCadencePendingWarmup */    L"Pending warmup (\u22658 frames)",
    /* BenchCadenceDynamic */          L"Dynamic",
    /* BenchCadenceStatic */           L"Static",
    /* BenchCadenceMarginFmt */        L"\u2265 {0} ms ({1} ms + 5% margin)",
    /* BenchCadenceFramesFmt */        L"{0} frames",
    /* BenchProfAutoAdaptive */        L"Auto-Adaptive",
    /* BenchProfHighRefresh */         L"High-Refresh / Low-Latency",
    /* BenchProfConservative */        L"Standard Presentation (Console Parity)",
    /* BenchProfCustom */              L"Custom",
    /* BenchEmptyNoTelemetry */        L"No session telemetry recorded yet.",
    /* BenchEmptySmooth */             L"No stutters recorded in current session. Frame pacing is smooth.",
    /* BenchResetConfirmTitle */       L"Reset Session Benchmark",
    /* BenchResetConfirmBody */        L"This will permanently clear all session benchmark data, including frame pacing statistics and cumulative root-cause attribution.\n\nContinue?",
    /* BenchMetaJudderPeriodicFmt */   L"Judder: {0} ep ({1} ms)  |  Periodic: {2}/{3} every ~{4}s (\u00B1{5}s)",
    /* BenchMetaJudderFmt */           L"Judder: {0} episode(s), {1} ms total span (worst {2} ms)",
    /* BenchMetaPeriodicFmt */         L"Periodic: {0}/{1} every ~{2}s (\u00B1{3}s)",

    // Phase R3B: Settings Dialog
    /* SettingsWindowTitle */          L"Stuttometer Settings",
    /* SettingsUnlockAdvanced */       L"Unlock Advanced Settings",
    /* SettingsComboScaleSmall */      L"Small (100%)",
    /* SettingsComboScaleMedium */     L"Medium (125%)",
    /* SettingsComboScaleLarge */      L"Large (150%)",
    /* SettingsLblHotkey */            L"Capture Hotkey:",
    /* SettingsLblScale */             L"Scale:",
    /* SettingsChkSoundCues */         L"Enable Sound Cues",
    /* SettingsChkRedactPii */         L"Redact Personal Info (usernames & paths)",
    /* SettingsChkAudioGlitch */       L"Enable Audio Glitch Trigger",
    /* SettingsChkAutoSave */          L"Auto-save Reports",
    /* SettingsLblFormat */            L"Format:",
    /* SettingsLblOutputFolder */      L"Output Folder:",
    /* SettingsChkOsdToast */          L"Enable In-Game OSD Toast",
    /* SettingsLblPosition */          L"Position:",
    /* SettingsLblProviderTier */      L"Provider Tier:",
    /* SettingsLblBufferCapacity */    L"Buffer Capacity:",
    /* SettingsSubCaptureWindows */    L"Event Capture Windows",
    /* SettingsLblPreWindow */         L"Pre-Event Window:",
    /* SettingsLblPostWindow */        L"Post-Event Window:",
    /* SettingsLblCooldown */          L"Trigger Cooldown:",
    /* SettingsLblDetPreset */         L"Detection Preset:",
    /* SettingsLblTrigMode */          L"Trigger Mode:",
    /* SettingsLblSensProfile */       L"Sensitivity Profile:",
    /* SettingsLblTargetFps */         L"Target FPS Floor:",
    /* SettingsLblSpikeMult */         L"Spike Multiplier:",
    /* SettingsLblMinDelta */          L"Min Spike Delta:",
    /* SettingsChkJudder */            L"Enable Judder Detection",
    /* SettingsLblMinAlt */            L"Min Alternations:",
    /* SettingsChkSuppressTrans */     L"Suppress Loading / Transition Stutters (OSD & Benchmark)",
    /* SettingsChkSystemStall */       L"Detect system stalls",
    /* SettingsChkOnlySystemStalls */  L"Only report whole-PC freezes",
    /* SettingsChkCoreHeartbeat */     L"Use core heartbeat and CPU samples",
    /* SettingsSubCpuGpu */            L"CPU & GPU Pipeline",
    /* SettingsSubMemStorage */        L"Memory & Storage",
    /* SettingsLblDpcSpike */          L"Driver DPC Spike:",
    /* SettingsLblIsrSpike */          L"Driver ISR Spike:",
    /* SettingsLblCswitchPreempt */    L"Thread Preempt:",
    /* SettingsLblSmiGap */            L"BIOS SMI Gap:",
    /* SettingsLblD3d12Pso */          L"D3D12 PSO Compile:",
    /* SettingsLblDiskIo */            L"Disk I/O Stall:",
    /* SettingsLblVirtualAlloc */      L"VirtualAlloc:",
    /* SettingsLblWsTrim */            L"Working Set Trim:",
    /* SettingsLblPhysMem */           L"Physical Alloc:",
    /* SettingsLblVramEviction */      L"VRAM Eviction:",
    /* SettingsHintStaticNa */         L"(N/A in Static Only mode)",
    /* SettingsHintCustomLocked */     L"Custom profile active - click 'Unlock Advanced Settings' below to edit",
    /* SettingsHintPresetLocked */     L"Preset locked - select Custom to edit (manual edits demote preset to Custom)",
    /* SettingsHintTargetDisplayFmt */ L"Auto (Target display: {0} Hz)",
    /* SettingsHintPrimaryDisplayFmt */L"Auto (Primary display: {0} Hz)",
    /* SettingsHintHighFpsFloor */     L"10 \u2013 500 FPS (High floor: high sensitivity)",
    /* SettingsHintManualFpsFloor */   L"10 \u2013 500 FPS (Manual floor)",
    /* SettingsSafeguardTitle */       L"Advanced Settings Safeguard",
    /* SettingsSafeguardUnlockBody */  L"Modifying ETW provider tiers, buffer capacities, frame pacing triggers, or anomaly thresholds can impact diagnostic accuracy, memory consumption, or ETW tracing overhead.\n\nAre you sure you want to unlock advanced settings?",
    /* SettingsSafeguardCustomPresetBody */ L"Custom preset allows modifying frame pacing multipliers and minimum spike deltas, which directly affect stutter detection sensitivity.\n\nAre you sure you want to unlock advanced settings?",
    /* SettingsSafeguardCustomProfileBody */L"Custom profile allows modifying frame pacing multipliers and minimum spike deltas, which directly affect stutter detection sensitivity.\n\nAre you sure you want to unlock advanced settings?",
    /* SettingsInvalidTargetFps */     L"Please enter a valid Target FPS Floor between 10 and 500, or 'Auto'.",
    /* SettingsInvalidSpikeMult */     L"Please enter a valid Spike Multiplier between 1.2 and 10.0.",
    /* SettingsInvalidMinDelta */      L"Please enter a valid Min Spike Delta between 1.0 and 50.0 ms.",
    /* SettingsInvalidJudderAlt */     L"Please enter a valid Judder Min Alternations integer between 1 and 50.",
    /* SettingsHotkeyConflictTitle */  L"Hotkey Conflict",
    /* SettingsHotkeyConflictBodyFmt */L"Warning: The shortcut {0} is currently in use by another application. Shortcut toggle capture will not be active until a different key is selected.",
    /* SettingsBrowseAutoSaveTitle */  L"Select Stuttometer Auto-Save Reports Folder",
    /* SettingsComboPresetBalanced */  L"Balanced (General Gaming)",
    /* SettingsComboPresetCompetitive */L"Competitive (High Refresh / Esports)",
    /* SettingsComboPresetConservative */L"Conservative (High Floor / Minimal Alerts)",
    /* SettingsComboPresetForensic */  L"Forensic (Full Micro-Stutter Analysis)",
    /* SettingsComboPresetCustom */    L"Custom",
    /* SettingsComboModeHybrid */      L"Hybrid (Relative + Judder) [Default]",
    /* SettingsComboModeDynamic */     L"Dynamic Only (Relative & Judder)",
    /* SettingsComboModeStatic */      L"Static FPS Floor Only",
    /* SettingsComboProfAuto */        L"Auto-Adaptive (Dynamic Baseline)",
    /* SettingsComboProfHighRefreshFmt */L"High-Refresh / Low-Latency ({0}x / {1}ms)",
    /* SettingsComboProfConservativeFmt */L"Standard Presentation (Console Parity: {0}x / {1}ms)",
    /* SettingsComboProfCustom */      L"Custom",
    /* SettingsComboTierStandard */    L"Standard (DPC/ISR + Disk + DXGI)",
    /* SettingsComboTierFull */        L"Full (+ Context Switch + D3D12 + Memory)",
    /* SettingsComboTierMinimal */     L"Minimal (DXGI Present Only)",
    /* SettingsComboAutoSavePerTrigger */L"Per-Trigger JSON",
    /* SettingsComboAutoSaveBundle */  L"Session Bundle",
    /* SettingsComboOsdTopRight */     L"Top Right",
    /* SettingsComboOsdBottomRight */  L"Bottom Right",
    /* SettingsComboOsdTopLeft */      L"Top Left",
    /* SettingsComboOsdBottomLeft */   L"Bottom Left",
    /* SettingsTipBuffer */            L"Number of event slots in the flight recorder ring. Higher = more history retained, more RAM used.",
    /* SettingsTipTier */              L"Standard covers DPC/ISR/Disk I/O. Full adds Context Switch. Minimal is DXGI Present only.",
    /* SettingsTipDpc */               L"Duration above which a driver DPC routine is flagged as an anomaly.",
    /* SettingsTipIsr */               L"Duration above which a driver ISR routine is flagged as an anomaly.",
    /* SettingsTipDisk */              L"Duration above which a disk I/O request is flagged as an anomaly stall.",
    /* SettingsTipCswitch */           L"Duration above which thread preemption is flagged as scheduling contention.",
    /* SettingsTipSmi */               L"Execution gap above which firmware System Management Interrupts (SMI) are flagged.",
    /* SettingsTipMemAlloc */          L"Minimum VirtualAlloc size that flags an allocation stall (MB).",
    /* SettingsTipMemTrim */           L"Minimum working set trim size that flags an OS memory pressure stall (MB).",
    /* SettingsTipMemPhys */           L"Duration above which physical memory locking is flagged as high latency.",
    /* SettingsTipD3d12Pso */          L"Duration above which runtime D3D12 pipeline state object (PSO) compilation is flagged.",
    /* SettingsTipVramDemoted */       L"Amount of VRAM demoted to system RAM that flags a paging stall (MB).",
    /* SettingsTipSpikeMult */         L"Frame time ratio relative to rolling baseline that flags a pacing spike.",
    /* SettingsTipMinDelta */          L"Minimum absolute millisecond spike difference required above baseline.",
    /* SettingsTipJudderAlt */         L"Minimum consecutive short/long frame alternations to constitute a judder episode.",
    /* SettingsTipSound */             L"Plays audible synthesized cue when capture starts or stops.",
    /* SettingsTipRedact */            L"Redacts user paths and identifiable details in exported reports.",
    /* SettingsTipAudio */             L"Enables audio buffer underrun glitch capture and correlation.",
    /* SettingsTipOsd */               L"Displays in-game toast notifications when stutters occur. May be suppressed by some games in exclusive fullscreen (borderless windowed mode ensures visibility)."
}};

consteval bool validate_table() {
    for (const auto sv : kTable) {
        if (sv.empty()) {
            return false;
        }
        for (wchar_t ch : sv) {
            if (ch == static_cast<wchar_t>(0x2014)) {
                return false;
            }
        }
    }
    return true;
}

static_assert(kTable.size() == kStrCount, "kTable size must match StrId::COUNT");
static_assert(validate_table(), "Every StrId must be non-empty and contain no U+2014 em dashes");

std::wstring utf8_to_wide_local(std::string_view sv) {
    if (sv.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, sv.data(), static_cast<int>(sv.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, sv.data(), static_cast<int>(sv.size()), out.data(), needed);
    return out;
}

} // namespace

const wchar_t* ui_font_family() noexcept {
    return L"Segoe UI";
}

std::wstring_view tr(StrId id) noexcept {
    const std::size_t idx = static_cast<std::size_t>(id);
    if (idx >= kStrCount) {
        return L"";
    }
    return kTable[idx];
}

std::wstring tr_fmt(StrId id, std::initializer_list<std::wstring_view> args) {
    const std::wstring_view tmpl = tr(id);
    std::wstring out;
    out.reserve(tmpl.size() + args.size() * 16);

    const auto* arg_data = args.begin();
    const std::size_t arg_count = args.size();

    for (std::size_t i = 0; i < tmpl.size(); ++i) {
        if (tmpl[i] == L'{' && i + 2 < tmpl.size()) {
            std::size_t pos = i + 1;
            std::size_t index = 0;
            bool has_digit = false;
            while (pos < tmpl.size() && tmpl[pos] >= L'0' && tmpl[pos] <= L'9') {
                has_digit = true;
                index = index * 10 + static_cast<std::size_t>(tmpl[pos] - L'0');
                ++pos;
            }
            if (has_digit && pos < tmpl.size() && tmpl[pos] == L'}' && index < arg_count) {
                out.append(arg_data[index]);
                i = pos;
                continue;
            }
        }
        out.push_back(tmpl[i]);
    }
    return out;
}

std::wstring_view tr_display_reason(std::string_view raw) noexcept {
    if (raw == "STATIC_THRESHOLD" || raw == "Static Threshold")             return tr(StrId::ReasonStaticThreshold);
    if (raw == "RELATIVE_SPIKE" || raw == "Relative Spike")                 return tr(StrId::ReasonRelativeSpike);
    if (raw == "STATISTICAL_OUTLIER" || raw == "Statistical Outlier")       return tr(StrId::ReasonStatisticalOutlier);
    if (raw == "CADENCE_JUDDER" || raw == "Cadence Judder")                 return tr(StrId::ReasonCadenceJudder);
    if (raw == "AUDIO_BUFFER_UNDERRUN" || raw == "Audio Underrun")          return tr(StrId::ReasonAudioUnderrun);
    if (raw == "DWM_COMPOSITOR_GLITCH" || raw == "DWM Compositor Glitch")   return tr(StrId::ReasonDwmCompositorGlitch);
    if (raw == "SYSTEM_STALL" || raw == "Response gap")                     return tr(StrId::ReasonSystemStall);
    if (raw == "NONE" || raw == "None" || raw.empty())                      return tr(StrId::None);
    return {};
}

std::wstring_view tr_display_source(std::string_view raw) noexcept {
    if (raw == "DXGI_PRESENT_STUTTER" || raw == "DXGI Present")             return tr(StrId::SourceDxgiPresent);
    if (raw == "AUDIO_GLITCH" || raw == "Audio Glitch")                     return tr(StrId::SourceAudioGlitch);
    if (raw == "MANUAL" || raw == "Manual")                                 return tr(StrId::SourceManual);
    if (raw == "KERNEL_FRAME_STALL" || raw == "Kernel Frame Stall")         return tr(StrId::SourceKernelFrameStall);
    if (raw == "DWM_GLITCH" || raw == "DWM Glitch")                         return tr(StrId::SourceDwmGlitch);
    if (raw == "FRAME_PACING_JUDDER" || raw == "Pacing Judder")             return tr(StrId::SourcePacingJudder);
    if (raw == "SYSTEM_STALL" || raw == "System stall")                     return tr(StrId::SourceSystemStall);
    if (raw == "NONE" || raw == "None" || raw.empty())                      return tr(StrId::None);
    return {};
}

std::wstring_view tr_display_hypothesis(std::string_view raw) noexcept {
    if (raw == "dpc_isr_spike")                                             return tr(StrId::HypDpcIsrSpike);
    if (raw == "disk_io_stall")                                             return tr(StrId::HypDiskIoStall);
    if (raw == "context_switch_interference")                               return tr(StrId::HypContextSwitchInterference);
    if (raw == "gpu_pipeline_stall")                                        return tr(StrId::HypGpuPipelineStall);
    if (raw == "dwm_compositor_stall")                                      return tr(StrId::HypDwmCompositorStall);
    if (raw == "page_fault_stall")                                          return tr(StrId::HypPageFaultStall);
    if (raw == "thermal_throttle")                                          return tr(StrId::HypThermalThrottle);
    if (raw == "antimalware_interference")                                  return tr(StrId::HypAntimalwareInterference);
    if (raw == "d3d12_shader_pso_compilation_stall")                        return tr(StrId::HypD3d12ShaderCompile);
    if (raw == "vram_exhaustion_paging_stall")                              return tr(StrId::HypVramExhaustion);
    if (raw == "virtual_memory_allocation_stall")                           return tr(StrId::HypVirtualAllocStall);
    if (raw == "low_memory_working_set_trim_stall")                         return tr(StrId::HypWorkingSetTrimStall);
    if (raw == "physical_memory_allocation_latency")                        return tr(StrId::HypPhysicalAllocStall);
    if (raw == "frame_pacing_judder")                                       return tr(StrId::HypFramePacingJudder);
    if (raw == "unprofiled_hardware_or_smi_stall")                          return tr(StrId::HypUnprofiledHardwareSmi);
    if (raw == "system_wide_execution_blackout")                            return tr(StrId::HypSystemWideBlackout);
    if (raw == "system_stall_unexplained")                                  return tr(StrId::HypSystemStallUnexplained);
    if (raw == "insufficient_evidence")                                     return tr(StrId::HypInsufficientEvidence);
    if (raw == "unattributed")                                              return tr(StrId::HypUnattributed);
    if (raw == "none" || raw == "None" || raw.empty())                      return tr(StrId::None);
    if (raw == "Other")                                                     return tr(StrId::Other);
    return {};
}

std::wstring_view tr_attribution(std::uint8_t tag_value) noexcept {
    switch (tag_value) {
        case 0:  return tr(StrId::AttrGameEngine);
        case 1:  return tr(StrId::AttrDwmComposition);
        case 2:  return tr(StrId::AttrExternalContention);
        case 3:
        default: return tr(StrId::AttrUnknown);
    }
}

std::wstring_view tr_attribution_title(std::uint8_t tag_value) noexcept {
    switch (tag_value) {
        case 0:  return tr(StrId::AttrTitleGameEngine);
        case 1:  return tr(StrId::AttrTitleDwmComposition);
        case 2:  return tr(StrId::AttrTitleExternalContention);
        case 3:
        default: return tr(StrId::AttrTitleUnknown);
    }
}

std::wstring_view tr_severity(std::uint8_t sev_value) noexcept {
    switch (sev_value) {
        case 1:  return tr(StrId::SevWarning);
        case 2:  return tr(StrId::SevDanger);
        case 0:
        default: return tr(StrId::SevNormal);
    }
}

std::wstring format_etw_error_localized(
    std::uint32_t win32_err,
    bool is_elevated,
    std::string_view anticheat_driver_hint) {
    std::wstring msg;
    switch (win32_err) {
        case ERROR_SUCCESS:
            msg = std::wstring(tr(StrId::EtwErrSuccess));
            break;
        case ERROR_ACCESS_DENIED:
            msg = std::wstring(tr(is_elevated
                ? StrId::EtwErrAccessDeniedElevated
                : StrId::EtwErrAccessDeniedNotElevated));
            break;
        case ERROR_INVALID_PARAMETER:
            msg = std::wstring(tr(StrId::EtwErrInvalidParam));
            break;
        case ERROR_ALREADY_EXISTS:
            msg = std::wstring(tr(StrId::EtwErrAlreadyExists));
            break;
        case ERROR_NO_SYSTEM_RESOURCES:
            msg = std::wstring(tr(StrId::EtwErrNoSystemResources));
            break;
        case ERROR_NOT_FOUND:
            msg = std::wstring(tr(StrId::EtwErrNotFound));
            break;
        default:
            msg = tr_fmt(StrId::EtwErrGenericFmt, {std::to_wstring(win32_err)});
            break;
    }

    if (!anticheat_driver_hint.empty()) {
        const std::wstring hint_w = utf8_to_wide_local(anticheat_driver_hint);
        if (!hint_w.empty()) {
            msg += tr_fmt(StrId::BannerDriverHintFmt, {hint_w});
        }
    }
    return msg;
}

} // namespace stuttometer::gui::i18n
