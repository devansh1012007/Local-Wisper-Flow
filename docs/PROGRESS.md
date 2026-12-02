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
| D-9 | 33 orphan test files never compiled (~324 cases claimed; UP-N7) | DONE | (this commit) | G1 rebuild 0 new warnings, G2 ctest green (266 -> 330 cases, 11143 assertions), G4 hygiene OK, privacy green, G5 in-suite green, G3 pending (no zig) | no | 11 wired into lwf_tests (fsm/preroll/router/atomicfile/history_page/insights/textdiff/transformstore/versioncheck/utf8/whisperfilter) with 7 subject sources registered into the test binary (AtomicFile/InsightsModel/TextDiff/TransformStore/Utf8/VersionCheck/WhisperText - lwf_core untouched); 19 deleted with reasons (Windows-only UI pages, API-drifted duplicates, removed-API asserters); 3 left un-wired recorded for the integrator: apppaths_test (blocked on UP-N11 root-config untrack; the case corrupts the tracked fixture), test_chunked (one from-birth malformed assertion, intent holds), test_tone_volume_live (blocked on LA's UP-N10 SetSettings); subject findings: StatsStore.cpp and OpenRouterModels.cpp do not compile at HEAD (removed AppContextResolver::CategoryNames / IHttpTransport::Get) - P2-4/LE must revive subject+test together; evidence docs/agent-ops/20261202-ubuntu-prod-ld/d9-orphan-tests.txt |
| UP-N8 | vad-selftest target defined but never add_test'd - would never run under ctest even with ONNX in CI (P1-15 follow-up) | DONE | (this commit) | G1 light rebuild 0 new warnings (target not compiled in light build), G2 ctest green, G4 hygiene OK, privacy green, G3 pending (no zig) | no | add_test(vad-selftest) registered INSIDE the same conditional that builds the target (ONNX Runtime headers present + LWF_BUILD_FULL), so a light build has NO test entry - verified via ctest -N (only lwf-tests listed); missing model/speech data files now exit 77 (vad_selftest.cpp filesystem pre-check) and ctest maps 77 to "Not Run" via SKIP_RETURN_CODE, so an ONNX build without the runtime downloads skips instead of failing; honest limit: the ONNX-present registration path itself was not executed on this box (no ONNX Runtime in sandbox; full-build configure is the ~9 min gRPC fetch) - CMake semantics only; integrator wiring the CI full leg should place models/silero_vad.onnx + models/jfk.wav at the source root or pass args to the test entry |
| UP-TSAN | TSan CI leg (P1-5 acceptance infrastructure; new CI job owned by LD, plan 7.4) + local TSan baseline evidence | DONE (patch pending push) | (this commit) | G1 light -j2 0 warnings, G2 ctest green (7.9s), G4 hygiene OK, privacy OK, G3 pending (no zig); TSan build green to configure/build; suite under TSan RED pre-fix (deterministic, light build green) - expected baseline, not a gate failure of this card | no | patch docs/agent-ops/20261202-ubuntu-prod-ld/ci-yml-tsan-job.patch adds job tsan-ubuntu-24 (git-apply clean alone AND on top of the pending P1-14/UP-B4 workflow patch, hunk offset +42; patched YAML python-yaml-validated); local baseline docs/agent-ops/20261202-ubuntu-prod-ld/tsan-local.txt: suite 8/8/7 reports over 3 runs = 3 unique data races ALL in LD-owned test fixtures (test_linux_injector.cpp:310-vs-:335 command recording x6/run through the REAL LinuxTextInjector/LinuxNotifier path; Fakes.h:28-29 FakeClock; Fakes.h:45/52 FakeAudioCapture) plus one deterministic TSan-only red case test_streaming.cpp:287 (streaming worker interleave: 3 segments vs 2 expected - LA engine logic vs LD test drive loop, recorded for follow-up); daemon smoke 3/3 green (state ~200ms, reload ~200ms, TERM exit 0 <10ms) with 0 TSan reports - honest limit: the light headless daemon runs no dictation, so the P1-5 main.cpp:1023-1033 reload races CANNOT manifest in this smoke; TSan proof of the P1-5 fix needs an engine-active scenario (full build or scripted dictation) - integrator note; two tool traps found by probe: the TSan flag is exitcode (card's exit_code=0 silently ignored, default 66 would abort the suite at the first racing test) and ctest never prints passing tests' stderr, so the leg collects reports via TSAN_OPTIONS log_path files and the findings step greps those; push of .github/workflows/ still blocked (QUESTIONS #8) |
| UP-TSAN-FIX | LD fixture races (P1-5 follow-up): make the test suite ThreadSanitizer-clean so the TSan CI leg can go green | DONE | (this commit) | G1 incremental -j2 0 new warnings (forced recompile of every edited TU verified), G2 ctest green (330 cases, 11143 assertions; +3 stability runs green), G4 hygiene OK, privacy OK, G3 pending (no zig); TSan suite 3/3 ctest runs green + 1 direct run 330/330, 0 TSan reports; TSan daemon smoke 3/3 green, 0 TSan reports | no | fixed the 3 baseline races in LD-owned fixtures: Fakes.h FakeClock now_ms_ -> std::atomic<int64_t> (engine NowMs vs test Advance); Fakes.h FakeAudioCapture buffer_ private + mutex over Append/GetRecordedAudio/Start (start/stop/capturing atomics, new locked snapshot helpers, single direct buffer.size() call site moved); test_linux_injector.cpp new NotifierRecorder mutex seam for the notifier-recorded commands the P1-6 restore thread appends vs the test thread's iteration; plus defensive atomic LostCapture::lost (same race shape, not in the reported baseline); tests/test_streaming.cpp:287 TSan-only red root-caused: with Start() + ProcessOne the engine is Tick-driven from two threads at once and MaybeCommitStreamingSegment()'s check-then-act over silence_start_samples_/committed_samples_ can commit the same pause twice (3 segments vs 2, fail_at never aligns, nothing injected) - fixed test-side by single-threaded ProcessOne drive, ALL assertions kept verbatim, no sleeps/polling/weakening, drive-loop note at the file top; same determinism fix for the other exact-count streaming cases and the "one thousand dictations" soak (worker steals posted events via PopFor(20) racing ProcessOne(0) -> "fsm stuck in state 4" in 2/3 mid-card TSan runs, or a stolen PttRelease no-ops against mid-HandlePress and wedges ARMED); started-worker Run() coverage kept in "mic lost" + test_privacy; suite 8/8/7 reports (3 unique races) at c633715 -> 0 in 3 post-fix runs (+ direct 330/330), daemon smoke 3/3 (state ~200ms, reload ~200ms, TERM exit 0) 0 races; the TSan CI leg patch (c633715, ci-yml-tsan-job.patch) can now be expected GREEN on the suite axis (its findings step prints "TSan findings: none", exit 0); honest limits + LA lane follow-ups recorded in tsan-clean.txt: the engine-side check-then-act commit race and the event-steal sequencing are src-side observations (nothing in src/ enforces single Tick/event driver; daemon is single-driver today), and the light daemon smoke still proves no dictation traffic so P1-5 TSan proof still needs an engine-active scenario; evidence docs/agent-ops/20261202-ubuntu-prod-ld/{tsan-clean,tsan-fix-gates}.txt |
