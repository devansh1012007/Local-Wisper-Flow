# RV-FH — wiring half (src/main.cpp, CMakeLists.txt, src/audio, packaging) review

Reviewer: RV-FH (read-only). Commit under review: `7c679ff` (current HEAD `1ce8c5c`; wiring
files byte-identical since `7c679ff` — verified `git diff 7c679ff HEAD -- src/main.cpp
CMakeLists.txt src/audio packaging` is empty). No builds/tests run (orchestrator already
verified 589/589 + light-gates green; shared `build/` only inspected, never invoked).
Fix report read: fixes/FH.md incl. the integration-notes section. Checklist sources read:
reports/W08-cli-ux.md, W01-core-engine.md, W07-stt.md, W10-build-ci.md, fixes/FA.md.

## Item 1 — W08-1/W01-4 tone feedback wiring — VERIFIED

- Daemon constructs `ToneGenerator::TonePlayer` when `settings.sound_enabled`
  (src/main.cpp:1156-1159), declared BEFORE the engine (engine at :1177/:1180) so
  reverse-order destruction kills `~DictationEngine` — the holder of the raw `tones_`
  pointer — while the player is still alive. `engine.SetToneFeedback(tone_player.get())`
  at src/main.cpp:1183-1187, before `engine.Start()` (:1191). Explicit
  `tone_player->Shutdown()` right after `engine.Stop()` (src/main.cpp:1391-1398) — the
  engine worker is joined by `Stop()`, so no `Play` can race the join; mirrors the Windows
  loop (src/main.cpp:695-697).
- Volume is not frozen at construction: `DictationEngine::PlayTone` passes the live
  snapshot's `sound_volume` per play (src/core/DictationEngine.cpp:291-295), same as Windows.
- CMake: `src/audio/TonePlayer.cpp` added inside the `LWF_BUILD_FULL`
  `target_sources(local-wisper-flow ...)` block next to `MiniaudioCapture.cpp`
  (CMakeLists.txt:610-625); it is in NO other target (grep: only occurrence). The shared
  light `build/` was inspected (read-only): `build/CMakeFiles/local-wisper-flow.dir/src/`
  has no `audio/` dir and no TonePlayer object — the light build genuinely compiles no
  audio TU, exactly as claimed.
- Gating pattern is the whisper precedent: `#include "audio/TonePlayer.h"` inside
  `#ifdef LWF_BUILD_FULL` (src/main.cpp:712-715), all wiring inside the same guard
  (:994-1018, :1142-1160, :1183-1187, :1392-1399) — the same shape as
  LocalWhisperProvider/LocalLlamaProvider (:739-742, :1022-1045). No new glue needed:
  `miniaudio_impl.cpp` is the single `MINIAUDIO_IMPLEMENTATION` TU (CMakeLists.txt:611)
  and the target already links `miniaudio` (CMakeLists.txt:625).
- Light-build story when `sound_enabled=true` (schema default is TRUE,
  src/core/SettingsStore.cpp:75): the `#ifdef` blocks compile out, `SetToneFeedback` is
  never called, `tones_` stays null and `DictationEngine::PlayTone` no-ops
  (src/core/DictationEngine.cpp:291-295). It is a graceful skip — no crash, no error
  path — but it is SILENT: the only startup signal is the generic
  "built with LWF_BUILD_FULL=OFF: dictation needs a full build" warning
  (src/main.cpp:1042-1043), which names dictation, not tone feedback. See NEW-NIT N2
  (light build only; the shipped .deb is the full build, where tones are live).

## Item 2 — mic_device plumbing — VERIFIED

- New defaulted 3rd ctor param `const std::string& device_name = ""`
  (src/audio/MiniaudioCapture.h:23-24); every pre-existing call site compiles unchanged.
- Resolution block (src/audio/MiniaudioCapture.cpp:40-79): non-empty name → temporary
  `ma_context` + `ma_context_get_devices` → exact-name match → device id copied **by
  value** into the new `selected_device_` member (header :49-51) — required and correct,
  since the enumerated ids are owned by the context that is uninitialized at :74 before
  `ma_device_init` at :81. Match logs `capture device: <name>` (:65). Every miss path
  (context init failed :42-44, enumeration failed :48-51, no match :67-71) falls back to
  the session default WITH a warning naming the requested device, the count and the
  available names — an explicit setting is never a silent no-op.
- Both platforms read it: Windows startup src/main.cpp:318, Linux daemon
  src/main.cpp:999-1002. There is NO Windows GUI device picker (grep of
  src/ui/MainWindow.cpp for device/mic/sound: no hits; the imgui settings never touch
  `mic_device`) — the setting is config-file-only on Windows, read once at startup, same
  as the daemon. The restart-only nature is honestly documented at the readiness branch
  (src/main.cpp:1224-1226: "plugging one in needs a daemon restart - mic_device and the
  capture stack are read once at startup"). The Linux TUI exposes it in "Speech & STT"
  (src/ui/tui/SettingsMenuModel.cpp:34) with the schema's `hot_apply=false`
  (src/core/SettingsStore.cpp:74) → `[restart]` label — consistent.

## Item 3 — W08-2 capture-init degrade — VERIFIED

- `MiniaudioCapture` construction wrapped in try/catch inside the `LWF_BUILD_FULL`
  branch (src/main.cpp:1000-1012): `std::bad_alloc` rethrows (OOM stays fatal),
  `std::exception` → `capture_available = false`, E-10 log with a doctor hint
  (:1007-1009), `NotifyError(ErrorCode::MicUnavailable, ...)` (:1010-1011), and
  `audio_ref` rebinds to the function-lifetime `NullAudioCapture` (:992, :1013-1015) —
  trigger socket / hotkey / status loops all stay up, same degrade shape as the
  whisper-missing path.
- Readiness honesty: new branch in the P0-1 chain (src/main.cpp:1221-1232) —
  engine available + hotkey present + capture dead → "daemon degraded: audio capture
  unavailable (E-10)" toast + log instead of the false "ready" line.
- `NullAudioCapture` membership: defined at src/main.cpp:819-824 **outside any #ifdef**
  — compiled into `local-wisper-flow` in both builds (light build compiles main.cpp:
  `build/CMakeFiles/local-wisper-flow.dir/main.cpp.o` exists); used unconditionally at
  :992 (light: `audio_ref = null_audio` directly at :1017). ✓
- systemd reasoning (FH.md Fix 3): SOUND. With the code fix the capture-init failure no
  longer exits, so the W08-2 restart-loop scenario is gone at the source. Remaining
  exit-1 paths out of `RunDaemon` are genuine failures — rethrown `bad_alloc`,
  `SingleInstance::Error` (lock cannot be opened), or an unexpected exception from the
  history/stats/engine ctors — i.e. real crashes/errors, which is exactly what
  `Restart=on-failure` + `RestartSec=2` (packaging/localwisperflow.service:34-35, and
  the CLI-generated unit, src/cli/Autostart.cpp) documents ("a crashed daemon comes back
  within the session"). No unit-file churn for installed .deb systems is the right call.
  The degraded daemon stays "active (running)" with an honest E-10 toast/log; one
  cosmetic wrinkle noted as N3 below.

## Item 4 — W08-5 TERM gate — VERIFIED

- Gate at src/main.cpp:1427-1447: AFTER the kept `isatty(STDIN_FILENO)` check (:1427),
  BEFORE `TuiApp` construction (:1448). `TERM` unset, `dumb`, or `unknown*`
  (`rfind("unknown",0)==0`) → actionable stderr message → exit 2. The message names TERM
  and its value ("(unset)" when missing), suggests `TERM=xterm-256color
  local-wisper-flow`, offers `local-wisper-flow status` as the no-TUI alternative, AND
  names the config path via `ConfigPath(data_dir)` — all four checklist elements present.
  The no-tty and built-without-ncurses fallback branches are unchanged (:1451-1459).
  `#include <cstdlib>` added in the Linux block (:769) for `std::getenv`.

## Item 5 — W07-1 LocalProviderStack::RequestCancel — VERIFIED

- BOTH copies carry the override with the finding comment:
  Windows src/main.cpp:163-169, Linux daemon src/main.cpp:843-849 —
  `void RequestCancel() override { stt_.RequestCancel(); }`.
- The router's cancel path reaches it: `SttRouter::RequestCancel`
  (src/core/SttRouter.cpp:61-64) calls `local_->RequestCancel()`, and `local_` is the
  `LocalProviderStack` instance in both wirings (Windows src/main.cpp:457-458, Linux
  src/main.cpp:1057-1058) — the stack now forwards to
  `LocalWhisperProvider::RequestCancel` (`cancel_generation_` bump,
  src/stt/LocalWhisperProvider.cpp:66-70). The producer side is live too:
  `DictationEngine::PostEvent(Cancel)` → `RequestCancel()` → `streamer_->Cancel()` →
  `StreamingDictator::Cancel` → `stt_.RequestCancel()` (src/core/StreamingDictation.cpp:126-133),
  and FB's engine-side `PostEvent` forward (src/core/DictationEngine.cpp:151-166) makes
  the posting thread prod the abort immediately. Chain complete end-to-end.

## Item 6 — W10-3 fetch pins — VERIFIED (exact manifest match)

- llama: `URL_HASH SHA256=7a319224f291d4c533e634aa861ed9407f5287d06424212830ff7444db5a578b`
  (CMakeLists.txt:432-434) == `scripts/fetch_deps.sh:39`
  (`llama-b10603.tar.gz|7a319224f291d4c533e634aa861ed9407f5287d06424212830ff7444db5a578b`),
  and the guarded URL is byte-identical to the manifest's LLAMA_URL default
  (`https://github.com/ggml-org/llama.cpp/archive/refs/tags/b10603.tar.gz`:
  fetch_deps.sh:17-18 vs CMakeLists.txt:419-421/427). Hash form `URL_HASH SHA256=<hex>`
  is the correct ExternalProject spelling; built as `LLAMA_EP_URL_ARGS` list so the hash
  is dropped (never passed empty) when the guard does not hold.
- file:// exemption: the pin is appended only `if(LLAMA_URL STREQUAL
  "${LLAMA_URL_DEFAULT}")` (CMakeLists.txt:428-435) — a local `file://` override is
  exempt, with the comment explaining why (offline recipe verifies its own cache
  tarball's hash; a rebuilt bundle is not byte-identical to the GitHub archive).
- grpc: default clone path `GIT_TAG 4e9357bca1408596663a218c0c608a4c0560a867`
  (CMakeLists.txt:577) == `GRPC_COMMIT` (fetch_deps.sh:16), `GIT_SHALLOW TRUE` kept with
  the depth-1-SHA rationale in the comment (:569-576); the `GRPC_URL` cache-string doc
  now says "the pinned v1.71.0 commit" (CMakeLists.txt:546-548). Both sites name
  `scripts/fetch_deps.sh` as the source of truth and the bump procedure.

## Item 7 — FA's three dispatcher patches — VERIFIED

- report: builds `argv[2..]`, delegates to `lwf::cli::ParseReportArgs`, non-empty
  `.error` → print + exit 2, else `ReportMain(parsed.out_path)`
  (src/main.cpp:1485-1499; helper: src/cli/StatusCommand.cpp:157-190 accepts
  `--out FILE`, `--out=FILE`, last-wins, rejects everything else).
- model install: `argc >= 3` guard (bare `model install` now reaches the helper and gets
  its usage), `argv[3..]` → `lwf::cli::model::ParseInstallArgs`, error → exit 2, else
  `InstallMain(parsed.name, parsed.assume_yes)` (src/main.cpp:1511-1527; helper:
  src/cli/ModelCommand.h:57-80 — `--yes` in any position, unknown flags/extra names
  rejected with the usage line).
- autostart: `return r.kind == lwf::cli::autostart::Kind::Ok ? 0 : 1;` x3 with the
  W08-8 rationale comment (src/main.cpp:1543-1556). Status keeps 0 for determinable
  states: `Autostart::Status` returns `Kind::Ok` for "disabled (no unit file)", enabled,
  and present-but-not-enabled, `NotSupported` only for unqueryable ones
  (src/cli/Autostart.cpp:384-447 — read). The pinned
  `tests/test_cli_autostart.cpp:214-226` (NotSupported return from `Enable`) is
  unaffected — it pins the Autostart API, not the dispatcher mapping.
- Usage/help lines updated: dispatcher usage src/main.cpp:1531-1532 and `--help` model
  line :1606 both say `model install [--yes] NAME | list | remove NAME`. No test or
  script pins the old strings (grep over the tree: only the W08 report text mentions
  the old form).

## Item 8 — FB-contract keys + quiet_speech_boost label story — VERIFIED

- Daemon startup builder reads all four (src/main.cpp:1137-1140:
  quiet_speech_boost/command_timeout_ms/dictionary_fuzzy/debug_log_transcripts);
  EngineSettings fields exist (src/core/EngineTypes.h:25, 36, 41, 47) and the engine
  consumes them (e.g. `ClampCommandTimeoutMs(settings.command_timeout_ms)` at
  src/core/DictationEngine.cpp:635 — engine side is FB's, confirmed present).
- Windows: startup builder src/main.cpp:483, 487-489; ApplySettings rebuild
  src/main.cpp:593-602 followed by `engine.SetSettings(new_settings)` (:610) —
  Windows still applies quiet_speech_boost live, as the schema comment says it may.
- Label story end-to-end: the orchestrator's flip is in the tree —
  `quiet_speech_boost` row is `hot_apply=false` with the "orchestrator integration"
  comment (src/core/SettingsStore.cpp:98-105); the TUI label comes from the schema flag
  (src/ui/tui/SettingsMenuModel.cpp:174, :560 → "[restart]"); the reload log lists all
  four keys in the NOT-applied set (src/main.cpp:1312-1320), which matches reality (the
  reload block never calls `engine.SetSettings` — read :1241-1321). The three
  sibling keys are also `hot_apply=false` (SettingsStore.cpp:60, 62, 84) — consistent.
  One stale in-code comment (NEW-NIT N1) still describes the now-resolved drift.

## Item 9 — TonePlayer pimpl ctor + volume_ race — VERIFIED REAL, no new hazards

- pimpl ctor fix: header declares `TonePlayer();` (src/audio/TonePlayer.h:23) and the
  definition `TonePlayer::TonePlayer() = default;` lives in the .cpp
  (src/audio/TonePlayer.cpp:43) where `DeviceState` is complete (:15-20). This is the
  correct standard fix for the "invalid application of 'sizeof' to incomplete type"
  compile blocker the revived TU exposed; `~TonePlayer()` was already out-of-line.
- volume_ race fix: `WorkerLoop` snapshots `volume = volume_;` while still holding the
  popped-lock (src/audio/TonePlayer.cpp:126-129, inside the `unique_lock` scope opened
  at :116); `Play` writes `volume_` under `mutex_` (:51-57). The flagged race is closed.
- No new hazards: `Shutdown()` is idempotent (early-returns on `!running_`, :65-67), so
  the explicit daemon `Shutdown()` plus the destructor's fallback cannot double-uninit;
  `device_` cleanup happens exactly once (:74-81); `EnsureDeviceLocked` is only called
  with the lock held (:133-135); the `device_ready_` read at :136 cannot race (its only
  writers are the worker itself under the lock, or `Shutdown` after `worker_.join()`).
  Volume-per-tone semantics (captured at pop time) match the previous intent.

## Item 10 — NEW-NIT sweep of the wiring diff

Checked and clean:
- Startup ordering: `tone_player` declared before the engine (:1156 vs :1177) → engine
  destroyed first; `Play` is only reachable from the engine worker, which `engine.Stop()`
  joins before `tone_player->Shutdown()` (:1391-1398); exception unwind (any throw after
  :1156 propagates to main's catch) destroys the engine before the player and the
  player's dtor `Shutdown` is the safe fallback. No early return exists between :1156
  and :1391.
- No double Shutdown hazard (idempotent — see item 9).
- Capture enumeration cost: only when `mic_device` is non-empty (default "") — zero
  startup cost for default configs (src/audio/MiniaudioCapture.cpp:40).
- Service file: `packaging/` untouched by the commit (verified via `git show --stat`);
  behavior change reasoned correctly (item 3). TimeoutStopSec=5 comfortably bounds the
  tone-worker join (tones are ≤ a few hundred ms).
- FA patch regressions: none — the dispatcher changes are pure delegation to the
  already-tested helpers; the old local loops are gone; `model remove`/`model list`
  paths untouched; exit-2 usage contract preserved.

NEW NITS (4, all minor/cosmetic, none blocking):

- **N1 (doc, P3)** — src/main.cpp:1298-1310: the reload-scope comment still says
  "with one known drift: FB (2026-12-21) restored quiet_speech_boost as hot_apply=true"
  and points to FH.md for the two open resolutions — but the schema in the same commit
  already carries the resolution (`hot_apply=false`, "orchestrator integration",
  src/core/SettingsStore.cpp:98-105). The comment now misdescribes the schema it claims
  to match; the reload LOG line itself is accurate. Update the comment to say the drift
  was resolved by flipping the flag.
- **N2 (ux, light build only, P3)** — in the light build the TUI still offers
  `sound_enabled` (default true) / `sound_volume` with `[restart]` labels
  (src/ui/tui/SettingsMenuModel.cpp:37) although no restart can ever make them work
  (TonePlayer compiled out; the daemon logs only the generic
  "built with LWF_BUILD_FULL=OFF: dictation needs a full build" — main.cpp:1042-1043 —
  which names dictation, not tones). Same honesty class as W08-1/W06-9 but confined to
  the non-shipped light artifact (the .deb is the full build). Cheap follow-up: extend
  the LWF_BUILD_FULL=OFF warning to name tone feedback, or hide `sound_*` from the TUI
  when built light.
- **N3 (cosmetic, P3)** — E-10 startup double-notification: `notifier.NotifyError(
  MicUnavailable, "no microphone - dictation offline (E-10)")` at src/main.cpp:1010-1011
  AND the readiness `notifier.Notify("Dictation daemon", "no microphone (E-10) - dictation
  offline until one appears", ...)` at :1227-1229 both fire on the same condition; the
  E-01 path (:1209-1213) toasts once. With toasts enabled the user gets two
  near-identical bubbles at login.
- **N4 (wording, P4)** — the E-10 log/toast hints "local-wisper-flow doctor lists
  devices"; doctor's microphone row is the `/proc/asound/cards` proxy (advisory) and does
  not enumerate miniaudio's device names — the names `mic_device` must match. The
  mic_device miss-warning itself lists the right names (MiniaudioCapture.cpp:67-71), so
  the hint slightly over-promises what doctor shows.

Deviations (src/audio files) — justified and documented in FH.md: the capture stack had
no device-selection seam (grep-confirmed `pDeviceID` was never set anywhere before this
commit), so mic_device plumbing could not be done from src/main.cpp alone; TonePlayer's
two defects were compile/runtime blockers for the wiring itself. Both changes are
minimal, defaulted-param/backwards-compatible, and in no other cluster's ownership.

## Verdict

**APPROVE.** All ten checklist items are VERIFIED in the current tree with file:line
evidence; no regressions found; 4 new nits, all cosmetic/doc-level with none blocking
(N1 and N3 are one-line follow-ups; N2 is light-build only; N4 is wording).
