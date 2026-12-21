# W01 core engine — post-fix review (2026-12-21)

Scope: src/core engine + FSM + hotkey tracker/binding + streaming + queues + tone/gain/VAD
models, read in full, with call paths traced into src/main.cpp (daemon + GUI wiring),
src/stt/LocalWhisperProvider, src/core/SttRouter, src/audio/{MiniaudioCapture,TonePlayer},
src/os/{LinuxHotkeyListener,LinuxHotkeyEvdev,WindowsHotkeyListener} and the engine tests.
Known-item exclusions (D-2/3/4/9/10/12, N-5, PROGRESS.md DONE rows) were checked first and
are not re-reported; the N-5 "Quit-then-Start restart gap" latent nit and the D-2 RT-thread
mutex blocking are excluded as documented.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W01-1 | P1 | bug | src/core/DictationEngine.cpp:151-156 (callers src/main.cpp:614, 1210, 1242) | Escape/`--trigger cancel` during the synchronous transcribe→inject window is queued behind the busy worker and only runs after the text was already injected — the engine's mid-transcription cancel machinery is unreachable from every production caller |
| W01-2 | P1 | bug | src/core/DictationEngine.cpp:573 (schema src/core/SettingsStore.cpp:62) | `command_timeout_ms` is a dead setting: documented in README, clamped 500–60000 in the schema, editable in the TUI, but the engine hardcodes `command_->Run(raw, 8000)` and `EngineSettings` has no field for it |
| W01-3 | P2 | edge | src/core/DictationEngine.cpp:430-442 and 508 | `min_hold_ms` is only used to pick the ARMED discard message; a CAPTURING release is never checked against it (the real gate is `min_tap_samples`), so "shortest hold treated as dictation" is not enforced |
| W01-4 | P2 | ux | src/main.cpp (daemon engine wiring; TUI src/ui/tui/SettingsMenuModel.cpp:37) | The Linux daemon never calls `engine.SetToneFeedback` — `sound_enabled`/`sound_volume` are faithfully plumbed into `EngineSettings` but `tones_` stays null, so the README/TUI-documented tone feedback is silently inert on Ubuntu |
| W01-5 | P3 | edge | src/os/WindowsHotkeyListener.cpp:124 + src/core/HotkeyTracker.cpp:117-124 | Windows hotkey timestamps are `KBDLLHOOKSTRUCT::time` (GetTickCount DWORD, wraps at 2^32 ms ≈ 49.7 days); at each uptime wrap one double-tap is silently missed (Linux adapters use steady_clock — unaffected) |

## Detail

### W01-1 Cancel during TRANSCRIBING/POSTPROCESSING is a silent no-op in production
**What.** Every production Cancel source funnels through `engine.PostEvent(EngineEventType::Cancel)`
into the single worker queue: the Windows GUI loop (src/main.cpp:614), the daemon hotkey loop
(src/main.cpp:1210) and the trigger socket (`--trigger cancel`, src/main.cpp:1242 — the comment
at 1215-1217 states "commands join the same event stream the hotkey feeds"). But TRANSCRIBING,
POSTPROCESSING and EMITTING exist only inside the worker's synchronous
`StopAndTranscribe()` call (src/core/DictationEngine.cpp:485-637), which runs
`stt_.Transcribe` (full clip when streaming falls back / non-streaming), the
`streamer_->Finish()` drain wait (DictationEngine.cpp:536; unbounded without a cancel —
StreamingDictation.cpp:104-108), the cleanup LLM (cleanup_timeout_ms, default 2000) and, in
command mode, `command_->Run(raw, 8000)` plus its 3s cancel grace (CommandModeController.cpp:111-117).
The worker cannot pop the queued Cancel until that whole chain — including
`injector_.InjectText` — has finished; `HandleCancel` then sees State::IDLE and returns
(DictationEngine.cpp:685-688). The engine's mid-flight cancel support (`cancel_requested_`
checks at DictationEngine.cpp:541, 556, 590; the public, thread-safe `RequestCancel()` at
158-163; `streamer_->Cancel()`; provider abort plumbing) is exercised only by tests that
re-entrantly call `engine->RequestCancel()` from inside the fake STT
(tests/test_engine.cpp:194, 295) — no production caller ever invokes it.

**Why it matters.** README documents `hotkey_cancel` as "cancel the running dictation"; the
daemon arms the Cancel binding exactly for CAPTURING‖TRANSCRIBING
(src/main.cpp:618, 1258), i.e. the "Thinking" phase is an armed, advertised cancel moment.
On a slow CPU (or a command-mode LLM stall, up to 8s+3s) the user presses Escape, nothing
happens, and the unwanted text is still injected into the focused app — the opposite of the
feature's promise.

**Suggested fix.** Make `DictationEngine::PostEvent` (DictationEngine.cpp:151-156) call
`RequestCancel()` when `type == EngineEventType::Cancel` — that instantly flips
`cancel_requested_`, cancels the streamer and prods the provider abort from the posting
thread while the queued event still does the state cleanup, and every existing caller on
both platforms becomes effective. Caveat to handle in the same change: a Cancel posted
during the blocked window must not cancel a *newly started* session (queue it behind a
"session epoch" or drain pending Cancels at `BeginCapture`), otherwise the stale event
could kill the next dictation after `HandleCancel`'s IDLE early-return stops discarding it.

**Confidence.** high (traced end-to-end: event sources → queue → worker block points →
HandleCancel early-return; only RequestCancel setters are worker-context calls).

### W01-2 `command_timeout_ms` is never read — the budget is hardcoded 8000
**What.** The schema row exists with default 8000 and range 500–60000
(src/core/SettingsStore.cpp:62), README.md:153 documents it as "budget for command-mode LLM
edits", and the TUI exposes it in the Cleanup group (src/ui/tui/SettingsMenuModel.cpp:41).
But `EngineSettings` (src/core/EngineTypes.h:20-31) has no corresponding field, neither
main.cpp wiring site passes it (Windows 471-480, daemon 1059-1067), and the only consumer
call site in the tree hardcodes the constant: `command_->Run(raw, 8000)`
(src/core/DictationEngine.cpp:573). Contrast: `cleanup_timeout_ms` *is* plumbed
(src/main.cpp:1031), so a user who raises/lowers the command budget sees zero effect while
the sibling setting works.

**Why it matters.** A user-visible, validated, documented setting silently does nothing;
raising it to 60000 cannot rescue a slow LLM, lowering it to 500 does not fail faster.

**Suggested fix.** Add `int command_timeout_ms = 8000;` to `EngineSettings`
(EngineTypes.h), read it from the store in both main.cpp wiring sites, and use
`command_->Run(raw, settings.command_timeout_ms)` at DictationEngine.cpp:573 (the
`settings` snapshot is already in scope at line 496).

**Confidence.** high (repo-wide grep: schema + TUI listing + README are the only other
references; CommandModeController::Run has exactly one caller).

### W01-3 `min_hold_ms` never gates a speech-capturing release
**What.** `HandleRelease` (DictationEngine.cpp:430-442) checks
`now_ms - press_ms_ < min_hold_ms` only in the ARMED branch, and both outcomes of that
branch call the same `DiscardCapture` — the check merely selects the status string
("tap shorter than the minimum hold time" vs "no speech detected"). In State::CAPTURING
the release goes straight to `StopAndTranscribe`, whose only short-tap gate is
`full.size() < min_tap_samples` (DictationEngine.cpp:508; fixed default 1600 samples =
100 ms @16 kHz, not configurable). So a hold shorter than `min_hold_ms` that triggers VAD
speech (Silero windows are 512 samples ≈ 32 ms apart) is fully transcribed and injected —
even at the default 250 ms, and more visibly when the TUI raises `min_hold_ms` to 5000
(validated 50–5000, tests/test_settings.cpp:136).

**Why it matters.** README defines `min_hold_ms` as "shortest hold treated as dictation";
the code's actual shortest-hold gate is the invisible `min_tap_samples` floor. Setting
`min_hold_ms = 2000` to debounce accidental hotkey brushes does not debounce them as long
as any speech window catches on.

**Suggested fix.** In `StopAndTranscribe`, treat `now_ms - press_ms_ < settings.min_hold_ms`
like the `min_tap_samples` branch (discard with "tap ignored: shorter than min_hold_ms",
src/core/DictationEngine.cpp:508-513), or move the check before the CAPTURING dispatch in
`HandleRelease`; keep the ARMED message logic as is.

**Confidence.** high (both code paths read line-by-line; `min_hold_ms` has no other
consumer in the engine).

### W01-4 The Linux daemon has no tone feedback wired, but ships the settings
**What.** `DictationEngine::PlayTone` (DictationEngine.cpp:275-281) no-ops when `tones_`
is null, and the only `SetToneFeedback` call in the tree is the Windows GUI
(src/main.cpp:500, TonePlayer at 468). The daemon constructs its engine at
src/main.cpp:1084-1089 without any tone sink, yet still reads `sound_enabled` /
`sound_volume` from the store into `EngineSettings` (main.cpp:1063-1064), the TUI lists
both keys as editable (SettingsMenuModel.cpp:37), and README.md:165-166 documents them as
product features with no platform caveat. On Ubuntu the settings round-trip, reload and
persist while producing no sound — ever. (The `TonePlayer` itself is daemon-buildable:
miniaudio is present in LWF_BUILD_FULL, and its no-device path is well-behaved — a failed
`ma_device_init` drops that tone and retries on the next one, src/audio/TonePlayer.cpp:82-107.)

**Why it matters.** Same honesty standard the project holds elsewhere (P0-1 "honest
readiness"): a documented, TUI-editable pair of settings that can never have an effect is
a silent dead control, indistinguishable from a broken audio stack to the user.

**Suggested fix.** Either wire a `TonePlayer` into the daemon (engine.SetToneFeedback) in
the full build, or stop pretending: gate the two rows out of the Linux TUI model and add a
"Windows only" caveat to the README settings table.

**Confidence.** high (grep: no other SetToneFeedback caller; PlayTone is the only tone
consumer).

### W01-5 Windows hotkey timestamps wrap once per ~49.7 days of uptime
**What.** `WindowsHotkeyListener::Impl::DispatchKey` stamps `RawKeyEvent::timestamp_ms`
from `KBDLLHOOKSTRUCT::time` (src/os/WindowsHotkeyListener.cpp:124) — a DWORD of
GetTickCount-style milliseconds that wraps at 2^32 ms. The tracker's double-tap window
compares raw deltas: `event.timestamp_ms - last_press_ms_ <= double_tap_window_ms`
(HotkeyTracker.cpp:117-124); across the wrap the delta is hugely negative, so the first
PTT press after a wrap is treated as a fresh tap instead of a double-tap (and the
stuck-key guard's `now_ms - chord.started_ms` similarly under-fires once). One missed
double-tap per wrap; the engine clock is unaffected because `PostEvent` re-stamps events
with the engine's steady_clock (DictationEngine.cpp:154) and the Linux adapters use
steady_clock directly (LinuxHotkeyListener.cpp:63, LinuxHotkeyEvdev.cpp:54).

**Why it matters.** Negligible in practice, but it is the only genuine ms-counter overflow
edge in the core paths; worth a one-line fix while anyone is in the file.

**Suggested fix.** Zero-extend the stamp relative to boot instead of trusting the raw
DWORD, or simply record `GetTickCount64()` in `DispatchKey` (keep tracker-internal
consistency by using the same source for `Tick`'s now_ms).

**Confidence.** high on the mechanism (DWORD semantics), med on the practical impact.

## Verified-clean areas

- DictationFSM transition table is complete and consistent per state; listener invoked outside the lock; `state_snapshot_` relaxed atomic is diagnostic-only — correct usage.
- `FailToIdle`/`CompleteToIdle` bounded loops (≤4 steps) cover exactly the states their call sites guarantee (TRANSCRIBING/POSTPROCESSING/EMITTING); no call site can reach them with CAPTURING/ARMED.
- EventQueue: mutex+cv with predicate waits (spurious-wakeup safe), no lost-wakeup, closed-flag drain semantics (pending events survive Stop/Reopen), Push-after-Close retained by design.
- WorkerQueue: drains all pending tasks before exit (no silent drop of queued work), dtor join-safe, no UAF seams.
- Engine lifecycle (N-5): Start joins leftover worker before move-assign, reopens queue, re-attaches chunk sink; Stop and worker-Quit teardown converge (capture stop before sink detach, so no post-stop audio callback).
- Streaming commit check-then-act under `commit_mutex_` (R21-1): one pause cannot commit twice, tail and segments stay disjoint; recording-size invariants hold because MiniaudioCapture appends to the recording before invoking the sink, so `committed`/`silence_start` can never exceed `all.size()` (no OOB in `MaybeCommitStreamingSegment`/`TakeTail`).
- StreamingDictator: generation token prevents a stale in-flight segment from leaking into the next session after Cancel→Begin; Finish's drain loop escapes on cancel/stop and prods the provider; destructor order (stopped→notify→RequestCancel→join) is correct.
- LocalWhisperProvider: `whisper_mutex_` serializes one-shot and streaming transcription on the shared context; the cancel-generation token (R17-2) makes a pre-call cancel non-sticky for the next call; prompt merge caps at 600 chars.
- HotkeyTracker stress behavior: auto-repeat downs deduplicated via `down_keys`, missed key-up covered by the 35s stuck guard, double-tap window inclusive at exactly `double_tap_window_ms` measured press-to-press, R05-1 toggle-release suppression and REV-2 chord_reset correct for all roles, AltGr guard only bypasses single-key RightAlt PTT.
- HotkeyBinding parse/serialize round-trips (F1–F24 one-or-two-digit fix, duplicate-key rejection, hex ≤ 0xFF, whitespace trim); unparseable stored settings warn instead of silently dropping.
- VAD framing: fixed 512-sample windows with guarded leftover carry (R20-1); provider exceptions contained inside the audio callback (no escape through the C boundary).
- ToneGenerator core is pure synthesis with input guards; TonePlayer's no-device path drops the tone and retries next play without crash or leak.
- AudioGain: empty/ratio-floor/noise-floor/gain-cap/clamp guards all present; peak computed but intentionally unused.
- IClock seam: steady_clock (monotonic) everywhere the engine compares; Linux event timestamps share the steady epoch, and `PostEvent` re-stamps with the engine clock so no cross-epoch arithmetic exists in the shipped paths.
- OverlayModel/InsightsModel are pure functions with no engine-restart state to lose (`Wpm` guards <60s and negatives; `CalendarLevel` guards non-positive; WaveformRing only constructed with capacity 64).
- int64 sample/ms arithmetic: 30 s @16 kHz ≈ 4.8e5 samples ×1000 fits trivially; no overflow found in engine, tracker, queues or models.
- CommandModeController: clipboard restored and selection cleared on every exit path (timeout, throw, preamble reject, inject failure, success); the detached-stalled-worker leak is the explicitly documented R05-4 tradeoff and never touches the controller.
