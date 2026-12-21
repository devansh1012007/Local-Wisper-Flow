# W08 CLI + LLM/audio/VAD — post-fix review (2026-12-21)

Scope read in full: src/cli/{Autostart,Doctor,ModelCommand,SetupFlow,StatusCommand,TriggerSocket}.{h,cpp},
src/cli/Mains.cpp, src/main.cpp, src/llm/{LocalLlamaProvider,OpenRouterContract,OpenRouterModels,OpenRouterProvider}.{h,cpp},
src/audio/{MiniaudioCapture.h,.cpp,PreRollBuffer.h,TonePlayer.h,.cpp,miniaudio_impl.cpp},
src/vad/{SileroVadProvider.h,.cpp}. Runtime checks used the shipped light binary at
build/local-wisper-flow with an isolated home (`HOME=/tmp/lwf-w08-home`, XDG_* under it);
only non-mutating commands were run. Known-item exclusions honored (D-2/D-3/D-4/D-9/D-10/D-12
waived; N-3 OpenRouter behavior pinning not re-reported).

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W08-1 | P2 | ux | src/main.cpp:500 + CMakeLists.txt:88-154/572-578 + src/ui/tui/SettingsMenuModel.cpp:34-37 + README.md:165-166 | `sound_enabled`/`sound_volume` are advertised (README, TUI "Dictation behavior", default on) and `mic_device` is offered in the TUI "Speech & STT" group, but the Linux daemon wires no tone feedback (SetToneFeedback is Windows-only) and `mic_device` has zero consumers — inert settings, unlike the R17-3 `use_remote`/`remote_endpoint` hiding precedent |
| W08-2 | P2 | edge | src/main.cpp:951 vs 960-974/1000-1012/1074-1083; src/audio/MiniaudioCapture.cpp:30-33; packaging/localwisperflow.service:34 | Full-build `--daemon` hard-dies with "Fatal:" when MiniaudioCapture init fails (no capture device / audio server down) — every other provider degrades, the engine already handles MicUnavailable at runtime, and the unit's Restart=on-failure then restart-loops it every 2 s |
| W08-3 | P3 | ux | src/main.cpp:1340-1353 | `report --out=FILE` (equals form) is silently ignored — the report goes to the default path, exit 0; stray positionals after `report` are also silently dropped |
| W08-4 | P3 | doc | src/main.cpp:1365-1372 vs 1446-1447; README.md:78 | `model install --yes` exists but is absent from `--help` and README, and `model install --yes NAME` (flag before name) misparses: "unknown model: --yes" |
| W08-5 | P3 | ux | src/main.cpp:1300-1307; src/ui/tui/TuiApp.cpp:73 | The TUI gate is `isatty(stdin)` only — no TERM capability check; on a TERM ncurses cannot init the user gets ncurses' own error/exit with no app guidance, and TERM=dumb starts a degenerate TUI (probed: initscr succeeds for dumb, fails for unknown TERM) |
| W08-6 | P3 | doc | src/cli/SetupFlow.h:5-7 vs src/cli/Mains.cpp:522-557/584-614 | SetupFlow's documented contract "Enter keeps the current value … re-run resumes" is false for the hotkey step: Enter defaults to option 1 and rewrites the key to Right Alt even when a different current key is displayed; the model step's Enter likewise selects catalog row 1 |
| W08-7 | P3 | nit | src/cli/SetupFlow.cpp:5-19; src/cli/Mains.cpp:532 | `ParseChoice` uses `std::stoi`, so "1abc"/" 2 "/"+3" are accepted as valid menu answers (no re-prompt), and the re-prompt says "enter 1-3" even when only options 1-2 are offered (no current key) |
| W08-8 | P3 | ux | src/main.cpp:1384-1396; src/cli/Autostart.cpp:222-227/257-273 | `autostart enable|disable` returns exit 0 on `Kind::NotSupported` (systemctl missing / user manager unreachable), so a script sees "success" for partially-completed enablement |

## Detail

### W08-1 — Advertised but unwired settings on Linux: `sound_enabled`, `sound_volume`, `mic_device`; TonePlayer orphaned
**What (verified):**
- README.md:165-166 documents `sound_enabled` (default true, "tone feedback") and `sound_volume`;
  the Linux TUI offers both under "Dictation behavior" (src/ui/tui/SettingsMenuModel.cpp:36-37)
  and `mic_device` under "Speech & STT" (:34); the schema carries all three
  (src/core/SettingsStore.cpp:74-76).
- The Linux daemon wires no tone feedback: `engine.SetToneFeedback(...)` is called only in the
  dead `#ifdef _WIN32` half of src/main.cpp (line 500; the Linux `RunDaemon` never calls it), and
  `DictationEngine::PlayTone` is a no-op when `tones_ == nullptr` (src/core/DictationEngine.cpp:275-281,
  reached from :269-272, :471-473, :497-499). So start/stop/error tones never play on Linux, and the
  TUI marks the keys `[restart]` even though no restart can help.
- The only `IToneFeedback` implementation is not even compiled at HEAD: `src/audio/TonePlayer.cpp`
  appears in no CMake target (absent from the lwf_core list, CMakeLists.txt:88-154, and from the
  full-build sources, CMakeLists.txt:572-578). TonePlayer is dead source at HEAD.
- `mic_device` has zero consumers anywhere in src/ (grep: only SettingsStore.cpp:74 and the TUI
  group listing) — no code path reads it; MiniaudioCapture never sets `config.capture.pDeviceID`
  (src/audio/MiniaudioCapture.cpp:22-29).
**Why it matters:** the repo's own convention (R17-3, SettingsMenuModel.cpp:49-55) hides
unwired keys (`use_remote`/`remote_endpoint`) from the TUI "so the menu must not offer them as
editable settings" — these three were missed. A user enabling/disabling sound or picking a mic
device in the shipped TUI gets a persisted no-op with a `[restart]` label that can never take
effect. (Same class, lower stakes: `hotkey_code`, `reduce_motion`, `mini_x`, `mini_y` are
Windows-only keys that land in the TUI "Advanced" catch-all per SettingsMenuModel.cpp:19-22.)
**Suggested fix:** either wire tone feedback in `RunDaemon` (instantiate a TonePlayer — it needs
to be re-added to a target — or degrade `sound_*` to hidden), and add `mic_device` to
`IsReservedUnwiredKey` until a capture-device selector exists; README's sound rows should note
"Linux: not yet wired" if deferred.
**Confidence:** high (code + grep verified end-to-end; no runtime path exists that could play a
tone on Linux).

### W08-2 — Full-build daemon exits fatally when audio capture cannot initialize
**What (verified):** `RunDaemon` constructs `MiniaudioCapture audio(kSampleRate, 1);`
(src/main.cpp:951) outside any try/catch. The constructor throws when `ma_device_init` fails
(src/audio/MiniaudioCapture.cpp:30-33), so on a machine where miniaudio cannot open any capture
device (no capture-capable hardware, or PipeWire/PulseAudio down at login) the exception
propagates to main's handler (src/main.cpp:1469-1472): "Fatal: MiniaudioCapture: device init
failed: …", exit 1. The codebase itself treats this throw as expected: setup's mic test wraps
the same constructor in try/catch (src/cli/Mains.cpp:623-649, "microphone test failed: … (E-10)"),
doctor's microphone row is advisory (src/cli/Doctor.cpp:153-173), and the engine already handles a
failing `capture_.Start()` at runtime by degrading to `ErrorCode::MicUnavailable`
(src/core/DictationEngine.cpp:469-482). Every sibling provider in `RunDaemon` degrades instead of
dying: whisper load (main.cpp:961-974), LLM load (1004-1012), VAD load (1076-1083), and the light
build's NullAudioCapture keeps the daemon up by design (792-800).
**Why it matters:** with autostart enabled, `Restart=on-failure` + `RestartSec=2`
(packaging/localwisperflow.service:34-35, and the CLI-generated unit, src/cli/Autostart.cpp:117-118)
turn a persistently failing audio init into a 2-second restart loop at every login, instead of the
honest "daemon degraded, dictation unavailable until a mic appears" story the rest of the design
tells.
**Suggested fix:** wrap the construction at src/main.cpp:951 in try/catch; on failure log a
warning, notify `ErrorCode::MicUnavailable`, and fall back to a NullAudioCapture-equivalent
(mirroring the light build), keeping the trigger socket/hotkey loop alive.
**Confidence:** high on the code path (propagation verified by reading; the throwability of the
ctor is proven by Mains.cpp:647's own catch). The "no capture device ⇒ init fails" premise is
standard miniaudio behavior and is the premise setup's E-10 message is written for.

### W08-3 — `report` argument parsing silently misdirects the output file
**What (verified, ran):**
- `local-wisper-flow report --out=/tmp/lwf-w08-home/r2.txt` → "report written to
  /tmp/lwf-w08-home/.local/share/LocalWisperFlow/report.txt", exit 0; r2.txt was NOT created.
  The loop at src/main.cpp:1341-1345 only matches the exact token `--out`, so the common
  `--key=value` form is silently ignored and the report lands on the default path.
- `local-wisper-flow report garbage-positional` → same default-path write, exit 0, no complaint
  (stray positionals are never validated).
- Repeated `--out A --out B` silently takes the last one (loop overwrites `out_path`).
The trailing-`--out` case is handled (main.cpp:1348-1352, R16-3), which makes the remaining
silent-ignore paths stand out.
**Why it matters:** the user believes the redacted report went to the file they named; it did
not, and nothing told them.
**Suggested fix:** accept `--out=FILE` (strip the prefix at the same loop) and reject unknown
extra arguments with the same usage line + exit 2 used for the trailing `--out`.
**Confidence:** high (both behaviors reproduced with the shipped binary, isolated home).

### W08-4 — `model install --yes` is undocumented and position-fragile
**What (verified, ran):**
- `--help` (src/main.cpp:1446-1447) and README.md:78 show only
  `model install|list|remove [NAME]`; the `--yes` consent-bypass flag exists and works
  (src/main.cpp:1366-1372) but is undiscoverable.
- Because the flag scan starts at argv[4] and the NAME is taken positionally at argv[3]
  (src/main.cpp:1365), `model install --yes some-model` treats `--yes` as the model name:
  observed output "unknown model: --yes" + catalog list, exit 2. Only the NAME-first form
  (`model install NAME --yes`) works.
**Why it matters:** an automation-friendly flag that scripts would want is invisible, and the
natural `--yes`-first spelling fails confusingly (the error names the flag, not the fix).
**Suggested fix:** document `--yes` in the `--help` model line and README row; scan all args
after `install` so both positions work (or explicitly reject flag-first with a usage message).
**Confidence:** high (misparse reproduced end-to-end; help text read from the binary).

### W08-5 — Bare invocation's only TUI gate is `isatty(stdin)`, not terminal capability
**What (verified):** `RunInteractive` opens the TUI whenever stdin is a tty
(src/main.cpp:1300-1304) — TERM is never inspected, and `TuiApp::Run()` calls `initscr()`
unconditionally (src/ui/tui/TuiApp.cpp:73). Probes against the system ncurses on a real pty
(same runtime library the TUI links; the shipped binary here is the light build, which printed
the honest "(built without ncurses: …)" fallback, main.cpp:1308-1313):
- `TERM=dumb`: `initscr()` succeeds (dumb terminfo exists) → the TUI would start on a terminal
  with no cursor addressing — a degenerate UI with no app-level notice.
- `TERM=xyznotaterm`: setupterm fails ("could not find terminal") → in C the process dies inside
  ncurses' own error path with ncurses' message and no pointer to `--help`, `status`, or the
  config file.
**Why it matters:** on a terminal that cannot do ncurses the user gets either a broken UI or an
opaque exit, not the product's usual honest-degradation message.
**Suggested fix:** before `TuiApp::Run()`, check `std::getenv("TERM")` against
`terminfo`-availability (or catch the failure mode) and print the same style of fallback as the
non-tty path ("no usable terminal for the TUI - edit <config> directly, or run
local-wisper-flow status").
**Confidence:** medium-high — code paths verified; the ncurses behaviors were probed via
python3-curses on a pty (not the shipped curses binary, since build/ is the light build and
compiling is out of scope).

### W08-6 — SetupFlow's "Enter keeps the current value" contract is not what the wizard does
**What (verified):** src/cli/SetupFlow.h:5-7 states "Every step is skippable (Enter keeps the
current value, which makes a re-run resume instead of restart)". In the wizard:
- Hotkey step (src/cli/Mains.cpp:509-557): on a re-run it prints "current: <key>", but the prompt
  default is `[1]`; pressing plain Enter selects option 1 and rewrites `hotkey_keysym` to Right
  Alt (0xffea) even when the current key is Caps Lock — "keep the current key" is only option 3,
  never the default.
- Model step (Mains.cpp:584-614): empty answer → `ModelChoiceIndex` default 1 → catalog row 1 →
  `InstallRow` (download prompt) and, on success, `whisper_model_path` is repointed at row 1's
  model (Mains.cpp:452-462) — again not "keep the current value".
**Why it matters:** the documented resume semantic is the re-run story for the wizard; a user
racing through a re-run with Enters silently swaps their dictation key (no confirmation — the
model step at least has the y/N consent gate).
**Suggested fix:** make the hotkey prompt's default be "keep current" when a current key exists
(default option 3, `[3]`), and either make the model step's Enter default to "skip/keep current"
when a configured model exists, or fix the header comment to match the actual behavior.
**Confidence:** high (code-verified; `ParseChoice("",1,3)==1` and
`EffectiveHotkeyChoice(1,anything)==1` are pinned by tests/test_setup_flow.cpp:13, 38).

### W08-7 — Setup menu input validation is lax (stoi trailing garbage; off-by-one prompt)
**What (verified):** `ParseChoice` (src/cli/SetupFlow.cpp:5-19) parses with `std::stoi`, which
discards trailing non-digits: "1abc" → 1, " 2 " → 2, "+3" → 3 — all accepted as valid choices
with no re-prompt, contrary to the documented "anything else -> nullopt" (SetupFlow.h:27-28); no
test pins this (test_setup_flow.cpp:13-20 covers only clean inputs). Separately, the re-prompt
"enter 1-3: " (src/cli/Mains.cpp:532) is printed even when only options 1-2 are offered (no
current key), and entering 3 then quietly maps to the default via `EffectiveHotkeyChoice`
(Mains.cpp:535-544) — consistent behavior, misleading prompt text.
**Suggested fix:** in `ParseChoice`, reject answers with trailing garbage (parse with
`std::from_chars` over the whole string); compute the re-prompt range from what the menu actually
offered.
**Confidence:** high (std::stoi semantics are standard-defined; menu logic read in full).

### W08-8 — `autostart enable|disable` exits 0 when it could not actually enable/disable
**What (verified):** main maps only `Kind::Error` to exit 1
(src/main.cpp:1384-1396). `Enable`/`Disable` return `Kind::NotSupported` with an honest detail
when systemctl is missing or the user manager is unreachable (src/cli/Autostart.cpp:222-227,
257-273, 301-313) — e.g. "unit file written … but systemctl was not found" — but the process
still exits 0, identical to a successful enable. For scripts (`autostart enable && …`) partial
enablement is indistinguishable from done. `autostart status` likewise exits 0 both for
"disabled (no unit file)" (observed in the sandbox) and for the NotSupported "cannot query"
states.
**Suggested fix:** exit non-zero (e.g. 3) on `Kind::NotSupported` for enable/disable so the
detail string carries the nuance and the exit code carries the outcome; keep `status` exit 0 for
"determinable state", non-zero only for unqueryable.
**Confidence:** high for the code path (mapping read; NotSupported branches cited); the mutating
enable/disable commands were not executed per the read-only rule (the sandbox's systemd user
manager is offline, which is exactly the NotSupported case).

## Verified-clean areas

- **`--help` vs the README command table (README.md:72-82):** every documented command is shown
  (`setup`, `doctor`, `status`, `report [--out FILE]`, `model install|list|remove [NAME]`,
  `autostart enable|disable|status`, `--daemon`, `--trigger toggle|cancel|paste-last`, bare =
  TUI, plus `--smoke`/`--version`); ran `--help` on the shipped binary — only gap is W08-4's
  `--yes`.
- **Exit codes:** verified by running — usage errors exit 2 (`model`, `model install`,
  `model remove`, `model badsub`, `autostart badsub`, unknown flag, valueless/bad `--trigger`,
  trailing `report --out`); `model remove` of a missing model exits 1 with "not installed: …";
  unknown model exits 2 with the catalog listed; `--trigger` failure exits 1; doctor exits 1 iff
  a required row fails (E-01 engine is required by design, so the light build always fails
  doctor — intended per the honest-E-01 design); `status` exits 0.
- **Error messages, actionable:** `--trigger` with no daemon prints
  "daemon not reachable (<socket path>): No such file or directory - is the daemon running?
  (local-wisper-flow --daemon)" (verified for all three commands); missing model: doctor prints
  the path + "fix: local-wisper-flow model install" (ran); unknown flag points to `--help`.
- **Doctor completeness vs known failure modes (src/cli/Doctor.cpp):** covers engine build
  (E-01, required), model presence + sha pin (E-02/E-03, required in full builds), hotkey backend
  per session (E-04/E-05), evdev input group (E-06, advisory), microphone (E-10, advisory —
  `/proc/asound/cards` proxy, setup holds the live test), VAD model, clipboard tool (E-09),
  notifications, data dir permissions (0700/0600, required, with exact chmod fixes), config
  parseability (E-14, required), systemd/autostart unit presence (R14-2 system-unit aware), and
  daemon state (informational). Exit contract documented in Doctor.h:6-8 and honored.
- **`status` one-screen claim:** verified — 10 lines (9 + per-reason rows) with a clean layout
  (ran it; engine/model/hotkey/today counters/config/data all present).
- **SetupFlow skip/EOF discipline:** every prompt treats closed stdin as skip, never as a silent
  default-accept (R14-3/R14-7 handled: hotkey Mains.cpp:525-528, model :587-592, autostart
  :660-664); empty-catalog step is skipped instead of spinning (:575-579); each completed choice
  persists immediately (`config.Save()` per step), so Ctrl-C mid-wizard (default SIGINT, no
  handler in the CLI path) leaves completed steps saved and a re-run shows "current:" values; an
  interrupted download resumes via the D-11 .part path.
- **TriggerSocket:** client/server share the same `SocketPath()`; multi-user safety is real —
  `$XDG_RUNTIME_DIR` is per-user and validated for absolute-path/dir/owner (N-4,
  TriggerSocket.cpp:91-114), fallback socket lives in the 0700 data dir, socket is chmod 0600
  (TriggerSocket.cpp:151), foreign uids are refused via SO_PEERCRED with fail-closed handling
  (:234-252), queue/busy/abuse guards all present. Daemon-absent client behavior verified live.
- **ModelCommand:** list with no catalog prints the models.json-not-found warning plus "(no
  models in the catalog - see models.json)" exit 0 (ran); remove-nonexistent exits 1 with a
  clear message (ran); install refuses unpinned entries naming FR-03 and the manual-download
  alternative (Mains.cpp:392-396); hash-mismatch messaging exists at every layer (install
  failure text, doctor "sha256 MISMATCH (E-03)", status/model-list "sha mismatch"/"unverified").
- **LocalLlamaProvider timeout/cancel/context paths:** cancel is honored mid-inference via
  `llama_set_abort_callback` (LocalLlamaProvider.cpp:146-152) and the timeout watcher calls
  `RequestCancel` plus a 3 s grace (src/core/DictationCleanup.cpp:193-196); a too-long cleanup
  input throws "prompt exceeds configured context size" (LocalLlamaProvider.cpp:178-181) which
  `DictationCleanup::Process` catches and degrades to raw text (DictationCleanup.cpp:199-205) —
  no crash, no hang; only nit: the skip is silent (no log line).
- **OpenRouter (N-3 pinned, not re-reported):** construction validation, cancel-aware Post,
  redaction caps and error taxonomy are behavior-pinned by the 26-case suite per the burndown;
  provider remains unwired in any main (D-3), consistent with CMakeLists.txt:102-107.
- **SileroVadProvider:** missing/corrupt/empty onnx throws a named error caught by the daemon
  ("vad model failed to load; running without silence gating", main.cpp:1076-1083); signature
  and tensor-name validation reject non-v5 models; threshold is clamped 0.0-1.0 by the schema
  (SettingsStore.cpp:53) and compared strictly (`> threshold`), so 0.0 = always speech /
  1.0 = never speech is mathematically consistent (a user-misconfig edge, not a defect).
- **MiniaudioCapture:** constructor/Start/Stop failures throw with a described ma_result; device
  loss sets `device_lost_` from the stop callback; sample-rate negotiation is delegated to
  miniaudio's built-in converter (fixed 16 kHz mono request, no manual resampler); RT-callback
  mutex behavior falls under the waived D-2.
- **PreRollBuffer:** ring math is correct (Snapshot start-at-pos when full, per-sample modulo
  wrap) and pinned by tests/preroll_test.cpp (17 cases). Notes: it has no production caller at
  HEAD (tests only), and `PreRollBuffer(0)` would divide by zero in Write (PreRollBuffer.h:14) —
  latent only, since nothing constructs it.
- **TonePlayer audio-fail behavior (as asked):** device-init failure degrades silently — the tone
  is skipped and retried on the next Play (TonePlayer.cpp:94-98, 129-131), with no log line; moot
  at HEAD because the TU is not compiled (W08-1). Latent nit if revived: `WorkerLoop` reads
  `volume_` at TonePlayer.cpp:134 without the `mutex_` that `Play` writes it under (:54) — a
  benign-on-x86-64 data race.
- **Report redaction:** phrases from the last 50 history entries are `[redacted]` from the 100-line
  log tail, output is chmod 0600 (Mains.cpp:317-352), and the console line states the redaction
  count (ran with 0 phrases).
