# PROGRESS

| id | title | status | commit | gates G1-G5 | manual-check | notes |
|----|-------|--------|--------|-------------|--------------|-------|
| A0 | Scaffolding | DONE | 4a36132 G1-G4 green, G3 zig pending | | no | |
| A1 | Test framework | DONE | a45eb7a G1-G4 green, G3 zig pending | | no | |
| A2 | Extract the engine | DONE | 4f80c5c G1-G4 green, G3 zig pending | | no | |
| A3 | Harden cleanup | DONE | ad8a493 G1-G4 green, G3 zig pending | | no | |
| A4 | Settings store | DONE | ec0a1fe G1-G4 green, G3 zig pending | | no | |
| A5 | Logging and error codes | DONE | deb8fa6 G1-G4 green, G3 zig pending | | no | |
| B1 | Hotkey bindings and chord tracker | DONE | def2d3b G1-G4 green, G3 zig pending | | no | |
| B2 | Windows hook adapter | DONE | 3a81f7e G1-G4 green, G3 zig pending | | yes | zig unavailable in this environment; type-check pending |
| B3 | Modes and cancel | DONE | 89ea811 G1-G4 green, G3 zig pending | | no | |
| C1 | Injection hardening | DONE | | | yes | |
| C2 | Spoken commands | DONE | | | no | |
| C3 | Dictionary 2.0 | DONE | | | no | |
| C4 | Snippets | DONE | | | no | |
| C5 | Context-aware tone | DONE | | | yes | |
| C6 | Languages | DONE | | | no | |
| C7 | Command mode | DONE | | | yes | |
| C8 | Paste last transcript | DONE | | | no | |
| C9 | Whisper low-volume mode | DONE | | | no | |
| D1 | UI bus and status snapshot | DONE | a7b5a59 G1-G4 green, G3 zig pending | | no | |
| D2 | Overlay pill | DONE | 94872bd G1-G4 green, G3 zig pending | | yes | |
| D3 | Tray, single instance, autostart | DONE | 94872bd G1-G4 green, G3 zig pending | | yes | |
| D4 | Settings window | DONE | 94872bd G1-G4 green, G3 zig pending | | yes | |
| D5 | History | DONE | 0906542 G1-G4 green, G3 zig pending | | no | |
| D6 | Audio feedback | DONE | 014a166 G1-G4 green, G3 zig pending | | yes | |
| D7 | Error surfacing | DONE | 21ba5e0 G1-G4 green, G3 zig pending | | no | |
| D8 | First-run onboarding | DONE | 94872bd G1-G4 green, G3 zig pending | | yes | |
| E1 | Chunked streaming transcription | DONE | (this commit) G1-G5 green, G3 zig pending | | yes | StreamingDictator strict-FIFO worker, pause>=700ms after >=3s commits, 200-char rolling context, failure falls back to one-shot full buffer, cancel discards in-flight; lwf-bench target + docs/BENCHMARKS.md (synthetic proxy numbers measured) |
| E2 | Resilience | DONE | (this commit) G1-G5 green, G3 zig pending | | yes | DeviceLost on IAudioCapture + miniaudio stopCallback; MicLost graceful stop; startup_errors surface ModelMissing/ModelLoadFailed(OOM advice)/ConfigCorrupt via bridge; cleanup auto-disabled when llm missing; vad load failure degrades to no-gating; chaos test 1000 dictations all IDLE |
| E3 | Crash handling | DONE | (this commit) G1-G5 green, G3 zig pending | | yes | portable CrashReporter writes crash-<ts>.txt (version, code, FSM state, 200-line log tail); os/CrashHandler wraps SetUnhandledExceptionFilter with FSM diag mirror; next-launch notice once (MarkSeen rename); version constant from project VERSION printed at startup and in About tab |
| E4 | Privacy guarantees | DONE | (this commit) G1-G5 green | | no | check_no_network.sh (network APIs only in GrpcInferenceProvider/WindowsDownloader; file-write APIs forbidden in audio/stt/vad/llm dirs, self-tested offender); doctest asserts zero files created in cwd across fake dictations; README states offline-by-default |
| F1 | CI | DONE | (this commit) G1-G5 green | | no | stale vision_sst workflow replaced: linux-core job (configure/build/ctest/hygiene/privacy/bench smoke) + windows-full job (cache _deps-cache, fetch_deps.ps1, two-phase configure with file:// tarball URLs, MSVC build, ctest; VAD targets skip without onnxruntime); .gitignore no longer ignores .github/ |
| F2 | Repo size | DONE | (this commit) G1-G5 green | | no | 9 tarballs (179 MB) removed from index, _deps-cache/ ignored; scripts/fetch_deps.sh|.ps1 rebuild the cache from pinned URLs; verified: full grpc tarball rebuilt from submodules has an identical file listing to the original artifact (md5 c07d90a8); history-purge question for Devansh in docs/QUESTIONS.md #4 |
| F3 | README | DONE | (this commit) G1-G5 green | | no | full README: features, requirements, build steps with two-phase configure note, model table, first run, hotkeys table, complete settings reference from the schema, troubleshooting (mic blocked, admin apps/UIPI, slow STT, AltGr, paste chords), privacy statement, model license notes; screenshot placeholder |
| F4 | Installer | DONE | (this commit) G1-G5 green | | yes | installer/lwf.iss: per-user (PrivilegesRequired=lowest, {localappdata}\Programs), bundles exe + optional onnxruntime DLLs + optional silero_vad.onnx (MIT; confirm file license) + default json files, no model weights; Start Menu + optional desktop icon + optional HKCU autostart task; uninstaller kills the exe and asks before deleting %APPDATA% data; SmartScreen/code-signing documented in the iss header and checklist |
| F5 | Docs | DONE | (this commit) G1-G5 green | | no | AGENTS.md updated (bench/CI/privacy gates, fetch_deps recipe, streaming/crash/resilience facts, stale vision_sst + smoke-harness notes fixed); docs/ARCHITECTURE.md added (pipeline diagram, thread table, data layout, error paths, build variants); MANUAL_TEST_WINDOWS.md consolidated with a checklist index |

Gates: G1 build -j4 zero new warnings, G2 ctest green, G3 zig type-check of Windows
sources, G4 scripts/check_hygiene.sh, G5 config_v0 backward-compat test.

Environment note: this dev box has no zig and no Windows; G3 is recorded as pending
per task in docs/QUESTIONS.md. Stage A/B were rebuilt from the brief after the dev
environment reset; commits a45eb7a..89ea811 re-land the foundation with the same
architecture contracts (engine extraction, settings store, logging, hotkey core). and Windows-visible behavior is listed in
docs/MANUAL_TEST_WINDOWS.md instead of claimed as verified.

## E1 plan (ledger)

Executed as planned; added generation counter so a stale in-flight segment cannot leak into the next session after Cancel -> Begin.

Files: core/IInferenceProvider.h (additive TranscribeWithPrompt/RequestCancel), core/IAudioCapture.h (additive SampleRate), core/EngineTypes.h (streaming_stt, streaming_min_segment_ms, streaming_pause_ms), core/StreamingDictation.{h,cpp} (single-thread strict FIFO, rolling 200-char context, JoinTexts spacing), core/DictationEngine.{h,cpp} (pause-commit in Tick, tail finish, one-shot fallback on failure, cancel discard), core/SettingsStore.cpp (3 schema rows), stt/LocalWhisperProvider (prompt merge under 600 cap, abort-callback cancel), src/main.cpp (two wiring sites), tests/test_streaming.cpp, bench/lwf_bench.cpp + docs/BENCHMARKS.md.
Tests first: FIFO order under reversed delays, failure fallback to full-buffer one-shot, cancel mid-flight, spacing joins, context prompt carried, short utterance never streams, engine-level long-utterance commit thresholds.

## E4 note

scripts/check_no_network.sh self-tested: planting a winhttp/WSASocket offender in src/core
fails the run; removing it restores OK. Allowlist covers GrpcInferenceProvider (optional
remote, off by default) and WindowsDownloader (explicit user click). File-write allowlist
covers the text stores; audio/stt/vad/llm dirs are write-forbidden.

## CHECKPOINT-E

Stage E (E1-E4) complete. Windows items awaiting Devansh's manual run:
streaming dictation correctness (E1), mic-unplug + model-missing + corrupt-config
behavior (E2), crash file + one-time notice + About version (E3). Linux gates
G1-G5 all green at this point: 150 doctest cases, 9536 assertions, hygiene and
privacy scripts pass, config_v0 backward-compat intact.

## FINAL

Tag v0.1.0-rc1. All plan stages complete:

| Stage | Tasks | Status |
|-------|-------|--------|
| A foundation | A0-A5 | DONE (rebuilt after dev-environment reset; ledger shas above) |
| B input | B1-B3 | DONE (checkpoint-B) |
| C output quality | C1-C9 | DONE (checkpoint-C) |
| D UI | D1-D8 | DONE (checkpoint-D) |
| E speed/reliability | E1-E4 | DONE (checkpoint-E) |
| F shipping | F1-F5 | DONE |

Final gate run (Linux core, gcc 14.2, Release):
- G1 build -j4: zero new warnings (only doctest's own deprecated-cmake notice)
- G2 ctest: 100% pass — 150 doctest cases, 9533 assertions
- G3 zig type-check of Windows-only sources: pending, no zig on this box (docs/QUESTIONS.md #1)
- G4 check_hygiene.sh: OK
- G5 config_v0 backward-compat test: green
- privacy check_no_network.sh: OK
- lwf-bench smoke: runs, prints p50/p95 (docs/BENCHMARKS.md)

Honest limits: Windows-only behavior (hook, tray, overlay, injector, downloader,
installer, crash filter) is adapter code with manual checklists in
docs/MANUAL_TEST_WINDOWS.md — not claimed as verified. models.json urls/sha256
await Devansh (docs/QUESTIONS.md #2). History purge is a manual decision
(docs/QUESTIONS.md #4).


## GUI redesign (R series)

Baseline: docs/UI_AUDIT.md (R0) audits src/ui against the pinned GLFW 3.4 /
Dear ImGui v1.92.9b contracts; docs/design/mockup.html is the color/spacing
reference. Constraint for every R step: visual/UX only - audio, STT, LLM and
injection logic are not touched.

| id | title | status | commit | gates | manual-check | notes |
|----|-------|--------|--------|-------|--------------|-------|
| R0 | UI audit + design reference | DONE | 2249b56 | n/a (docs only) | no | found D1-D12 defect register incl. shared-context blocker |
| R1 | Theme tokens, one context per window, Mini dot, Full Home/Speech/Cleanup/Privacy/About/Welcome, live-apply settings | DONE (pending Windows verification) | this change | Linux lwf_tests: 162/162 green (3 runs); UI sources syntax-checked against real v1.92.9b headers | yes | fixes audit D1-D4, D6 (fonts pending approval), D9, D10, D13, D14; SettingsWindow + OnboardingWizard absorbed into Full and deleted |

R1 notes:
- Each OS window now owns its Dear ImGui context (audit section 1 fix); the
  loop switches contexts and quits only via the tray.
- `dictation_enabled` was missing from the settings schema, so the tray
  toggle silently wrote nothing (audit D13); added, default on.
- The engine bridge no longer touches the UI from the engine thread; errors
  go through a mutex-guarded attention box drained by the main loop (D14).
- Default built-in font scaled by DPI; real fonts wait for the approval that
  D0 flagged. Display sizes use SetWindowFontScale until then.
- Windows build not run on this box (Linux CI here): MANUAL_TEST_WINDOWS.md
  section R is the gate before R2.

## STT cloud providers (S0-S9)

Opt-in cloud transcription behind the consent gate, cut from the rebase report in
repo-root BASE_DECISION.md. Stage ledger (one commit per stage):

| id | title | status | commit | gates | notes |
|----|-------|--------|--------|-------|-------|
| Phase 0 | base decision + rebase report | DONE | a1d927b..8662441 | n/a | decision B, replayed onto 8e4945a+d87fedc |
| S0 | Gnani contract smoke script | DONE | fd6fe84 | G1-G5 | offline contract tool; live run pending (QUESTIONS #5) |
| S1 | WAV / multipart / clip primitives | DONE | 5cd6f45 | G1-G5 | in-memory audio only |
| S2 | Gnani request/parse/error map | DONE | b6c5e0a | G1-G5 | SttErrorCategory taxonomy |
| S3 | SttRouter + consent gate + fallback | DONE | 91a55ed | G1-G5 | one-way cloud->local |
| S4 | WinHTTP client + app wiring | DONE | e9ee0b6 (rebased) | G1-G2/G4/G5, G3 pending | Windows build check pending |
| S5 | ConsentGate, Redact, Settings > Cloud UI | DONE | 98b0829 | G1-G5, G3 pending | consent + secrets_redaction tests |
| S6 | lwf-cloud-bench | DONE | 8928b0c | G1-G5 | loopback latency + cost model (BENCHMARKS.md) |
| S7 | ElevenLabs Scribe provider + LanguageMap | DONE | 3df580e | G1-G5 | language_map + cancel tests |
| S8 | Meta Muse Voice provider | DONE | 16b6f51 | G1-G5 | two-part JSON+audio multipart |
| S9 | documentation pass + hygiene self-test | DONE | (this commit) | G1-G5 | interface mapping in STT_CLOUD.md |
| E1 | GUI fixes: DPI-safe full window + quarter-size draggable mini | DONE | (this commit) | G1-G2/G4/G5, G3 pending | Windows build check pending |

E1 notes (2026-11 user feedback): the Full window now clamps its creation
size to the monitor work area and follows monitor scale changes live
(content-scale callback, style re-applied with the window's own ImGui
context), so text and controls can no longer render at the wrong scale. The
mini badge is a quarter of its former area (22 px dot), highly transparent
(idle 0.35 / active 0.65), shows a tiny 8.5 px status label, and can be
dragged anywhere with the mouse; the position persists in config
(mini_x/mini_y, -1 = default anchor above the taskbar). Also fixed: the
mini window geometry was DPI-scaled twice, and the attention hover message
drew below the window edge where it was invisible.

Note (re-land): the commits above name the ORIGINAL line's SHAs, which ended at
86624419 and were pruned by the dev-environment reset along with the S0-S4
base. This repo re-lands S5-S9 from the recovered bundle pack and patch set
onto the R1 GUI-redesign line; the S0-S4 files the bundle assumed (SttRouter,
ISttProvider, IHttpTransport, Gnani stack, ClipSplitter, WavEncoder,
MultipartBuilder) are reconstructions constrained by the recovered providers,
tests and docs, and the S4/S5 cloud UI was re-homed from the old
SettingsWindow tab to the R1 Full window's Cloud page. scripts/gnani_smoke.py
(S0) was lost with the base and is not rebuilt here - see QUESTIONS #5.

Final gate run at S9 (Linux core, gcc 14.2, Release): build -j4 clean, doctest
suite green (see git log for the exact case/assert counts of this re-land),
check_hygiene.sh OK (+ --self-test OK), check_no_network.sh OK, config v0
compat green, local-wisper-flow smoke exits 0. Honest limits: all cloud code
is unit-tested with fakes; the live-API smoke (Gnani/ElevenLabs/Muse), the
Windows build/UI checkpoint and the zig type-check await Devansh
(docs/QUESTIONS.md #1 and #5).
| L0 | Linux additive config keys (C09) | DONE | (this branch) | G1-G2/G4-G5 | schema round-trip tests | hotkey_keysym/evdev/daemon_toasts |
| L1 | Linux platform layer: keysym tables, subprocess runner, notifier, injector, X11+evdev hotkey, TUI model (C03-C07) | DONE | (this branch) | G1-G2/G4-G5 | keysym/process/injector/tui-model tests | Xvfb E2E: grabs + PttPress/Release |
| L2 | Linux daemon entry --daemon/--smoke/TUI + crash handler + flock single-instance (C02) | DONE | (this branch) | G1-G2/G4-G5 | headless daemon smoke: start/HUP/TERM | engine cycle verified light-build |
| L3 | Ubuntu deps script, docs, CI job, vendor patch helper (C08/C10) | DONE | (this branch) | G1-G2/G4-G5 | ci.yml linux-ubuntu-24 | full-build (whisper/llama) on CI only |
| L4 | Purge build/release/dependency artifacts from the two unpublished Ubuntu commits (history rewrite) | DONE | (this branch) | diff vs old tip = 26,208 deletions only, no source delta; build/tests skipped (no source change) | branch tree free of dist/_deps-cache/_deps-src/large binaries | older already-pushed commits still carry small cached tarballs and exe; backup ref kept locally |

## Ubuntu production plan (UP series)

Baseline for this series: docs/UBUNTU_PROD_SPEC.md (owner draft, 2026-11-29) verified against
head cb0389e by five parallel read-only verification agents plus a baseline build; execution
plan in docs/UBUNTU_PROD_PLAN.md; build/gate evidence in
docs/agent-ops/20261129-ubuntu-prod/baseline.txt.

| id | title | status | commit | gates G1-G5 | manual-check | notes |
|----|-------|--------|--------|-------------|--------------|-------|
| UP-0 | Production spec snapshot + agent-verified execution plan | DONE | (this commit) | G1-G2/G4 green, G5 green (in suite), privacy RED (see UP-B1); stand-in env: Debian trixie, -j2, sysroot headers; --daemon not run (no display) | no | all 7 P0 and 18 P1 audit claims CONFIRMED at cb0389e (P0-4/P0-5 worse than spec; anchors corrected in plan 1.4); P2 CLI surface ~90% absent; new blockers: UP-B1 privacy gate red at HEAD (7 ofstream hits outside allowlist), UP-B2 Windows release pipeline broken (OUTPUT_NAME/WIN32_EXECUTABLE dropped); plan defines lanes L0/LA-LF, milestones M0-M4, decisions D-8/D-9 |
| UP-B1 | Privacy gate write-allowlist misses the five text stores | DONE | (this commit) | G1-G2/G4-G5 green, privacy green after fix; planted-offender self-test: core-write/network/audio all FAIL, clean tree OK | no | allowlist extended to AtomicFile/ApiKeyStore/DictionaryStore/StatsStore/TransformStore with per-file justifications; network allowlist untouched; evidence docs/agent-ops/20261201-ubuntu-prod-l0/ |
| P1-14 | CI gates can pass on failure (pipefail, empty-log G1, fixed sleeps) | PARTIAL | (patch pending) | workflow-only change; hygiene+privacy green, G1/G2 unaffected (no src change); YAML parse + local poll-smoke validation with the real headless binary (ready 200ms, reload 400ms, SIGTERM exit 0) | no | ci.yml fix prepared as a committed patch (docs/agent-ops/20261201-ubuntu-prod-l0/ci-yml-p1-14.patch) but NOT pushed: PAT lacks workflow scope (QUESTIONS #8); broken-build red test deferred until the patch lands; daemon-smoke poll logic validated locally in the same evidence dir |
| UP-B2 | Windows release chain dropped from CMakeLists (OUTPUT_NAME, WIN32_EXECUTABLE, rc, static-link, NOMINMAX, 10 WIN32 sources) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green (light build re-verified after restore; EchoFlow.rc generated); G-W pending (no Windows box, QUESTIONS #9) | no | restored verbatim from origin/main (= merge-base version; main untouched CMakeLists since); windows-2022 CI leg deferred to merge time (QUESTIONS #8/#9); worse than plan stated: 10 WIN32 target sources also missing; evidence docs/agent-ops/20261201-ubuntu-prod-l0/ |
| P1-17 | Test matrix claims outrun evidence (T04-T08 unlinked "agent-verified") | DONE | (this commit) | docs-only; hygiene+privacy green (no code change) | no | T04 pending (no evidence); T05/T06 upgraded to verified WITH committed evidence links (docs/agent-ops/20261201-ubuntu-prod-l0/); T07 expected text corrected (only the log line is real today, hot-apply = P1-8) and marked pending-partial; T08 pending-impossible at HEAD (P0-4); UP-N15 folded |
| P0-2 | SIGCHLD SIG_IGN makes every subprocess report failure (audit C1) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; red->green: test-linux-process SIG_IGN case failed before fix (REQUIRE(launched)=false), passes after (6 assertions) | no | main.cpp drops SIG_IGN; LinuxProcess::Run gains SigchldReapingGuard (RAII) that holds a reaping disposition over its fork+wait window and restores the host choice, so Run is correct under any inherited SIGCHLD/SA_NOCLDWAIT state; evidence docs/agent-ops/20261201-ubuntu-prod-la/p0-2-gates.txt |
| UP-B3 | CI full leg dies in gRPC cares.cmake: auto-archive default omits third_party submodules | DONE | (this commit) | full-build configure end-to-end PASS (543.7s, exit 0, this sandbox); light G1/G2 re-verified green after the change | no | new finding (first exposed by UP-B1's run: earlier runs died at the privacy gate before reaching the full leg); GRPC_URL default now empty = git clone v1.71.0 with submodules (GIT_SHALLOW main clone); offline recipe still works via -DGRPC_URL=file://; gRPC publishes no release assets (API-verified); full CI build+ctest is the remaining M0 proof - watch the run; evidence docs/agent-ops/20261201-ubuntu-prod-l0/upb3-configure-verification.txt |
| UP-B2b | UP-B2 follow-up: OUTPUT_NAME rename broke the Linux binary path (ci.yml smoke steps + docs + matrix reference local-wisper-flow) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; T08 probe re-run OK after the rename guard | no | OUTPUT_NAME EchoFlow now WIN32-only: Windows keeps the release chain contract (build/Release/EchoFlow.exe), Linux keeps local-wisper-flow (ci.yml, UBUNTU docs, test matrix); regression introduced by UP-B2 and caught by the P0-4 daemon probe chasing a stale binary; evidence docs/agent-ops/20261201-ubuntu-prod-la/ |
| P0-4 | Crash marker effectively never created (sizeof(char*) truncation, unbounded digits, no NUL) (audit H3) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; red->green: fork-based SIGSEGV test failed before (no marker), passes after (9 assertions); T08 daemon-level probe verified: marker + one-time notice + .seen rename | no | AppendText/AppendDigits take explicit capacities; path NUL-terminated with the directory copy capped so the suffix always fits; AppendDigits renders negatives (fsm_state -1 sentinel) instead of clamping to "0"; T08 matrix row upgraded to verified with evidence docs/agent-ops/20261201-ubuntu-prod-la/p0-4-t08-daemon-probe.txt |
| P0-5 | History never written; transcripts lost on injection failure (audit H4) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; red->green: forced-injector-failure subcase failed before (0 history results), passes after (24 assertions in case incl. new success+failure subcases) | no | IEngineSink gains virtual OnDictationResult(HistoryEntry) (default no-op); engine reports the completed dictation BEFORE injection (raw/text/timestamp/duration_ms from capture_start_ms_) so a failed inject cannot lose the transcript (FR-10); DaemonBridge implements it via history_.Append (double history_enabled gate collapsed - the store is the single authority); Windows bridge gains the same override (G-W pending) |
| P0-3 | X11 auto-repeat ends holds and flips hands-free (audit C2) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; red->green: 4 new X11AutoRepeatFilter cases in test_hotkey.cpp failed to compile at HEAD (seam absent), pass after (12 assertions) | no | XkbSetDetectableAutoRepeat requested right after XOpenDisplay with checked+logged return (primary fix); keycode-keyed 50ms synthetic-release filter added as defense in depth and kept inactive while the server honors detectable auto-repeat (so real sub-50ms taps are never eaten); honest scope: the first fake release trails the ~660ms initial repeat delay so the 50ms filter alone cannot stop it - that is the documented reason the server-side mechanism is primary; Q-3 answered for this harness: Xvfb does NOT auto-repeat XTest-held keys (2.5s and 6s holds, probes=1/releases=1) so broken-vs-fixed under a repeat storm awaits a real X session (T01/T04 stay pending); daemon under Xvfb verified: detectable auto-repeat enabled log + one XTest RightAlt hold = exactly one dictation cycle; evidence docs/agent-ops/20261201-ubuntu-prod-lb/ (p0-3-red.txt, p0-3-gates.txt, probe/xtest_hold_probe.c) |
| P0-6 | evdev dead fd = 100% CPU spin after keyboard unplug (audit H8) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; red->green: 4 new EvdevDevicePoller cases in new tests/test_linux_evdev.cpp failed to compile at HEAD (seam absent), pass after (24 assertions; spin sample over 2s: iterations <100 bound, CPU <500ms bound) | no | poll step extracted into EvdevDevicePoller (constructor-injectable fd set + scanner fn); POLLERR/POLLHUP/POLLNVAL -> lwf::Log warning + close(fd) + drop from set; empty set rescans via OpenEventDevices at most once per 1s (100ms poll timeout unchanged, empty-set idle sleeps via poll(nullptr,0,100)); worker owns fds for the loop lifetime (Stop joins first); spin-bound sanity: old loop shape does >1500 iterations in <2s so the <100 bound separates spin from sleep; T05 real unplug stays pending (needs hardware); evidence docs/agent-ops/20261201-ubuntu-prod-lb/ (p0-6-red.txt, p0-6-gates.txt) |
| P0-7 | X loss = Xlib default exit(1), nothing in lwf.log; two X connections across threads with no XInitThreads (audit H6, UP-N3/N4) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; red->green: 4 new pure cases in new tests/test_linux_hotkey_x11.cpp failed to compile at HEAD (classification seam absent, 19 assertions after); daemon-level red reproduced at a57a77f: Xvfb kill -> silent exit(1), zero X-loss lines in lwf.log, no marker | no | XInitThreads once (std::call_once) at Start()/DisplayAvailable() entry points (ProbeCapabilities runs before the injector's first XOpenDisplay); XSetIOErrorHandler installed once with a pre-opened O_APPEND marker fd (<logs>/x-io-error.txt): handler = one write(2) line (async-signal-safe; lwf::Log is not) then _exit(kXIoErrorExitCode=86, distinctive vs 0/1/2/127/128+n) so systemd/autostart restart observably; listener poll classifies revents (pure ClassifyXConnectionPoll, poll-bit pin static_asserted against poll.h in .cpp and test): POLLERR/HUP/NVAL -> lwf::Log::Error + hook_installed cleared + clean break, cleanup XSync lands in Xlib's fatal path; Xvfb kill AFTER-fix probe: exit within 100ms, code 86, ERROR line in lwf.log, marker line written; honest scope: in-process reconnect with backoff is P2-11 (recorded), the 100%-CPU spin shape did not reproduce on the Xvfb path (POLLIN rides with the hangup so Xlib EOFs first) and stays covered by the pure test; T06 real-session row stays pending; evidence docs/agent-ops/20261201-ubuntu-prod-lb/ (p0-7-red.txt, p0-7-gates.txt) |
| P1-3 | No focused-window guard before injection (audit H5) | DONE | (this commit) | G1 clean rebuild 0 warnings, G2 ctest green (249 cases, 10519 assertions), G4 hygiene green, privacy green; G3 zig pending (no box) | no | Linux resolver in os/ActiveWindow.cpp: _NET_ACTIVE_WINDOW (XGetInputFocus fallback) -> _NET_WM_PID -> real uid from /proc/<pid>/status vs getuid(); injector gains SetFocusedWindowProbe seam (default = real resolver) and refuses with ErrorCode::InjectBlockedElevated before typing/clipboard (mirrors Windows ForegroundIsElevated); Unknown (headless/Wayland-native/no _NET_WM_PID) logged once and proceeds per FR-09 best-effort; red->green: elevated-probe subcase failed before (no throw, subprocess ran), passes after; evidence docs/agent-ops/20261201-ubuntu-prod-lc/{p1-3-red,p1-3-gates}.txt |
| P1-6 | Clipboard restore clobbers fresh copies and races the paste (audit H10) | DONE | (this commit) | G1 rebuild 0 warnings, G2 ctest green (254 cases, 10534 assertions), G4 hygiene green, privacy green; G3 zig pending (no box) | no | RestoreClipboardIfOurs re-reads the clipboard (same runner seam, tool via ChooseClipboardTool) and restores ONLY if it still matches the injected text; mismatch = user copied something else -> skip + log + toast; Wayland choice (recorded here): restore SKIPPED entirely (no observable "paste settled" moment) with log + "Previous clipboard left in place" toast instead of deferring past the paste window; restore thread now joinable (joined in dtor + before re-schedule) instead of detached, so it can use the injector's runner/notifier safely; SetRestoreAsync(false) test seam runs the decision inline; red->green: fresh-copy-clobber and wayland-clobber cases failed at HEAD (unconditional 150ms restore), pass after; evidence docs/agent-ops/20261201-ubuntu-prod-lc/{p1-6-red,p1-6-gates}.txt |
| P1-7 | Installer caches a predictable /tmp tarball and trusts it; VAD from a mutable master ref (audit H11 + UP-N9) | DONE (ONNX pin pending owner) | (this commit) | shell-only change; --self-test OK (planted wrong-hash aborts + deletes, correct pin passes); hygiene+privacy green; G1/G2 unaffected (no compiled code) | no | downloads via mktemp (XDG_RUNTIME_DIR-aware), verify-or-refuse SHA-256 before extract/copy, wrong hash deletes the partial; silero_vad.onnx pinned to tag v6.3 (byte-identical to master, blob f3aa68d9) with sha256 f6f4407b…9b31 computed from the official URL 2026-12-01; ONNX Runtime pin EMPTY and download refused (microsoft publishes no checksum + sandbox cannot reach github.com/microsoft/*, both verified 2026-12-01) - QUESTIONS #10 asks Devansh to fill it; evidence docs/agent-ops/20261201-ubuntu-prod-lc/p1-7-selftest-and-pins.txt |
| P0-1 | Default (light) build cannot transcribe yet claims "daemon ready"; ready toast/log unconditional (audit L3 + UP-N5) | DONE | (this commit) | G1-G2/G4-G5 green, privacy green; daemon-level red->green: light headless daemon logged "daemon ready" before (evidence: docs/agent-ops/20261201-ubuntu-prod-l0/daemon-smoke-local.txt), logs "daemon degraded: no speech engine in this build (E-01)" after with no ready claim (p0-1-gates.txt) | no | FR-12 honest readiness: new ErrorCode::EngineUnavailable (E-01 message per spec 3.4); three-way gate at the ready site: no engine -> E-01 toast+log; engine but no hotkey backend -> degraded no-hotkey toast+log; both -> the ready toast+log; scoping: TUI overlay capability line + packaging default (D-1) remain follow-ups (LE); CI daemon-smoke grep must accept the degraded line - bundled into the pending ci.yml patch ci-yml-p1-14-p0-1.patch (QUESTIONS #8) until the workflow-scope blocker clears |
| UP-B4 | CI full leg needs the two-phase llama configure: phase-1 app link fails on the ggml closure (undefined reference to ggml_rope_set_offset) | OPEN (patch pending) | (patch pending) | new finding from CI run 46741761272 (the first run to reach the full leg after UP-B1/UP-B3): gRPC configured+built via the git-with-submodules fetch (UP-B3 verified in CI), then the app link failed exactly as the CMakeLists warning predicts ("llama.cpp builds during this build - re-run cmake configure afterwards"); the Windows release pipeline does two-phase configure+build, the Linux full leg (written in C10, never previously reached) does not | no | fix bundled into the pending workflow patch ci-yml-p1-14-p0-1-upb4.patch (QUESTIONS #8): phase 1 tolerates ONLY the expected ggml-closure failure, phase 2 re-configures + builds + ctests; push remains blocked by the PAT workflow scope |
| P1-1 | Chords never match: X11 delivers only the grabbed key, the tracker never sees the other participants (audit H1, +UP-N1/N16) | DONE | (this commit) | G1 rebuild 0 warnings, G2 ctest green (274 cases, 10622 assertions), G4 hygiene green, privacy green, G5 green (in suite), G3 zig pending (no box) | yes (Xvfb chord-hold probe, red->green) | pure seam in the listener header: TranslateXKeyEvent (state-delta -> synthesized RawKeyEvent sequence; modifier-mask bits pinned + static_asserted vs X11) + X11ModifierStateTracker (prev-state per connection, corrected for the event key's own modifier, reset on PttRelease = the tracker's ResetChord marker so repeat cycles re-synthesize, also reset on stuck-guard Tick + learn-end); AddStateModifiers moved to the header (shared with learn capture); HandlePendingEvents feeds the synthesized sequence through the same translation; red->green: 8 new cases failed to compile at HEAD (seam absent), pass after; Xvfb probe (p1-1-xvfb-probe.txt): 2 Ctrl+Win holds (Win pressed first = the never-delivered-press case) -> 0 dictation cycles at HEAD (keys consumed, UP-N16), exactly 2 with the fix incl. the second hold (repeat-cycle reset); D-8 RESOLVED per plan preference: code default stays Ctrl+Win (functional now), shipped repo config.json hotkey_code:165=RightAlt already matches spec 3.3, config.json handling untouched (packaging = other lane); evidence docs/agent-ops/20261202-ubuntu-prod-lb/ (p1-1-red.txt, p1-1-gates.txt, p1-1-xvfb-probe.txt) |
| P1-2 | Escape (cancel default) grabbed unconditionally: swallowed system-wide for the whole daemon uptime (audit H2, D-6=YES) | DONE | (this commit) | G1 rebuild 0 warnings, G2 ctest green (276 cases, 10652 assertions), G4 hygiene green, privacy green, G5 green (in suite), G3 zig pending (no box) | yes (Xvfb escape-scope probe, red->green) | grab plan extracted as a pure function of (bindings, armed): PlanX11Grabs in the listener header (X11KeycodeResolver injected; daemon passes XKeysymToKeycode) drops Cancel-role bindings while idle and is byte-identical to the old plan otherwise (lock combos preserved); Impl gains cancel_armed atomic, SetCancelArmed re-grabs on CHANGES only (daemon calls it every 50ms loop pass); startup + regrab paths both take the armed flag, so Escape is held by us only while the engine can act on a cancel; red->green: 2 new pure cases (idle excludes the Cancel keycode incl. all 4 lock combos, armed includes it, non-cancel grabs identical) failed to compile at HEAD, pass after; Xvfb probe (p1-2-xvfb-probe.txt): HEAD swallowed Escape in all 3 phases (12 grabs incl. Escape at startup), fix = free while idle (2 events), consumed while recording (0), free again after (2), one dictation cycle proves the armed phase was really recording; evidence docs/agent-ops/20261202-ubuntu-prod-lb/ (p1-2-red.txt, p1-2-gates.txt, p1-2-xvfb-probe.txt) |
| P1-4 | evdev device selection: lexical sort (event10 before event2) + open-first-8 with no capability probe; mice/touchpads burn slots and real keyboards can be cut off (audit H7, +UP-N6) | DONE | (this commit) | G1 rebuild 0 warnings, G2 ctest green (281 cases, 10680 assertions), G4 hygiene green, privacy green, G5 green (in suite), G3 zig pending (no box) | no (needs a real /dev/input with >8 mixed nodes; sandbox has no readable event nodes) | pure seam: SelectEvdevDevices(paths, injected EvdevCapabilityProbe, cap) in the evdev header — natural (numeric) ordering via digit-run comparator (event2 before event10, superset of a plain numeric-suffix sort so test fake names sort too), cap counted AFTER filtering so non-key devices never burn slots, cap-reached candidates excluded unprobed with a reason; every excluded device = one log line "<path>: excluded: <reason>" (once per scan, in OpenEventDevices); daemon probe = open + EVIOCGBIT(0) must contain EV_KEY + EVIOCGBIT(EV_KEY) bitmap must expose >=1 KEY_* code below BTN_MISC (0x100) via pure EvdevKeyBitsIndicateKeyboard — mice/touchpads carry EV_KEY but only BTN_* codes so they are filtered; kMaxDevices=8 raised to documented kEvdevMaxDevices=16 in the header; EVIOCGBIT request pinned locally (asm-generic _IOC layout) with static_asserts vs linux/input.h in the test so ABI drift fails the build; DevicesAvailable now applies the same selection so a mouse-only box honestly reports evdev unavailable; red->green: 5 new cases (28 assertions) failed to compile at HEAD (seam absent), pass after; real-hardware ordering/filter check stays manual (noted above); evidence docs/agent-ops/20261202-ubuntu-prod-lb/ (p1-4-red.txt, p1-4-gates.txt) |
| P1-11 | keysym collisions: ASCII passthrough 0x20..0x5F folds VK-colliding codes, so '-' behaved as Insert, '[' as Win, arrows as `% & ' ( (audit M9) | DONE | (this commit) | G1 rebuild 0 warnings, G2 ctest green (282 cases, 10737 assertions), G4 hygiene green, privacy green, G5 green (in suite), G3 zig pending (no box) | no (pure table change; named-key behavior covered by the suite) | conservative fix per plan: kVkCollidingAsciiCodes = {0x23-0x28, 0x2D, 0x2E, 0x5B-0x5D} documented in LinuxKeysym.h and excluded from BOTH directions — KeysymToCoreVk maps those keysyms to 0 (Unknown) instead of aliasing a real VK, CoreVkToKeysym never decodes them as ASCII (VK_RWIN/VK_APPS now 0 like any unknown VK; End/Home/arrows/Insert/Delete/Win still round-trip via their named keysyms through the switch, unchanged); learn mode/X11 dispatch treats 0 as unmapped (existing vk==0 paths), so '-'/'[' keys can no longer be silently captured AS a different key - they are simply not bindable until the deferred invasive fix; INVASIVE redesign deferred as future work and recorded in the header (native keysym representation through HotkeyBinding/HotkeyTracker); red->green: new distinctness case failed at HEAD with 24 failing assertions showing the concrete collisions (p1-11-red.txt), passes after (57/57); inverse-consistency for the excluded codes asserted in the same case; evidence docs/agent-ops/20261202-ubuntu-prod-lb/ (p1-11-red.txt, p1-11-gates.txt) |
| UP-N2 | Learn mode XGrabKeyboards the whole keyboard with no cancel key and no timeout — a hesitant user has every keystroke swallowed system-wide | DONE | (this commit) | G1 rebuild 0 warnings, G2 ctest green (283 cases, 10750 assertions), G4 hygiene green, privacy green, G5 green (in suite), G3 zig pending (no box) | yes (Xvfb learn-lockup probe, red->green) | pure decision table in the listener header: LearnExit {Ignore,Capture,Cancel} + EvaluateLearnEvent(is_press,is_modifier,is_escape,now,deadline) + kLearnModeTimeoutMs=10s — Escape ALWAYS cancels (press or release, never captures; keysym 0xff1b pinned locally in the .cpp because XK_Escape is a macro, static_asserted against it), the deadline cancels with the timeout winning over a too-late capture press, non-modifier KeyPress before it captures (unchanged), modifiers alone never exit; the worker loop feeds the same predicate "nothing pressed" every <=100ms poll so an abandoned session auto-cancels with nothing pressed at all; CancelLearnMode = ungrab + synthesis reset + log line, one shared by both exits; the learn-start hint logs "Escape cancels; auto-cancels after 10 s"; probe-caught extra defect fixed in the same card: XUngrabKeyboard is a no-reply request Xlib leaves unflushed and the worker's poll(2) never flushes, so after a TIMEOUT cancel (no follow-up event to force it) the next keystroke was still routed to the learn grab — it fed the tracker a phantom modifier-down and the next chord hold synthesized a spurious double-tap Toggle; XSync(display,False) after the ungrab makes the cancel immediate (probe: 2/2 taps land, hold = exactly PttPress,PttRelease); toast on auto-cancel deliberately NOT attempted from the listener worker (LinuxNotifier::Notify blocks on the notify-send child up to ~5s while this thread holds the only ungrab) — recorded as follow-up for the engine/bridge layer that owns the notifier; red->green: the new pure case failed to compile at HEAD (seam absent, up-n2-red.txt), passes after (13 assertions); Xvfb probe (up-n2-xvfb-probe.txt): Escape cancels with no binding captured, the 10s deadline releases the keyboard (HEAD: forever), the chord grabs still work after both cancels; evidence docs/agent-ops/20261202-ubuntu-prod-lb/ (up-n2-red.txt, up-n2-gates.txt, up-n2-xvfb-probe.txt, probe/learn_lockup_probe.cpp) |
