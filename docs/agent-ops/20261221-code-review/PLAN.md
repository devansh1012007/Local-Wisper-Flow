# Repo-wide Code Review & Fix Plan — 2026-12-21

## Mission
Full-repository review with 30 parallel review agents (R01–R30), then fix every
confirmed P0/P1/P2 finding through parallel fixer + reviewer cycles until all
are fixed or explicitly deferred with reasons. Production deliverable:
Ubuntu 24.04 .deb (TUI enabled) — that path must stay green and get stronger.

## Method
- **Phase 1 — Review**: 30 agents, module × concern slices, read-only,
  structured P0–P3 output. COMPLETE: ~110 distinct findings.
- **Phase 2 — This plan**: findings deduped, clustered into 13 file-disjoint
  fix clusters (CL-A … CL-M). Within a wave no two agents own the same file.
- **Phase 3 — Fix waves**: Wave 1 = CL-A…CL-M except CL-K (12 parallel
  fixers) → single orchestrator build + ctest → per-cluster commits →
  parallel reviewer agents (approve / reject-with-feedback) → Wave 2 =
  reworks + CL-K (build/CI/packaging/scripts/docs) → re-review until clean.
- **Phase 4 — Final bar**: `scripts/light-gates.sh` green locally, CI green on
  `linux/ubuntu-24.04` (core + TSan + windows legs), ledger updated.

## Severity roll-up (confirmed findings)
- P0: 5 (engine shutdown UAF; VAD chunk-size crash; Windows full build
  broken at HEAD; release.yml publishes no Linux .deb; engine live-settings
  API missing + orphan test masking it)
- P1: 26 · P2: 47 · P3: ~35

## Fix clusters (Wave 1)

| Cluster | Files (exclusive) | Key findings |
|---|---|---|
| CL-A engine-core (critical) | src/core/DictationEngine.*, src/core/StreamingDictation.*, src/vad/SileroVadProvider.*, src/audio/MiniaudioCapture.* (optional), tests/test_streaming.cpp | R06-1 P0 shutdown UAF; R20-1+R06-2 P0 VAD 512-chunk contract + throw-in-callback; R06-3/R01-3 atomics; R06-4 unbounded wait; R01-1, R01-2, R01-4, R20-8; CR-005 engine `SetSettings`; R21-1 serialize streaming commit + regression test |
| CL-B main wiring | src/main.cpp | R16-1 trigger gate; R16-2 corrupt-reload silence; R13-1 SIGHUP hotkey retry; CR-005 wire `engine.SetSettings`; R06-1-part shutdown order; R16-3/4 CLI edges; call `local_stt->SetLanguage()` |
| CL-C autostart/unit | src/cli/Autostart.*, packaging/localwisperflow.service, tests/test_cli_autostart.cpp | R14-1/2 disable/status lie on .deb; R14-4; R14-8 quoting; R13-1 unit session ordering; R30-3 unit hardening |
| CL-D CLI + trigger socket | src/cli/Mains.cpp, SetupFlow.*, Doctor.*, ModelCommand.*, StatusCommand.*, TriggerSocket.*, + their tests | R14-3 EOF hang; R14-5/6/7; R15-5 double hashing; R15-1/2/3 trigger socket protocol; R29-2/3; R22-2 |
| CL-E Linux OS services | src/os/LinuxPlatform.*, LinuxProcess.*, LinuxDownloader.*, LinuxNotifier.*, + tests | R10-1 curl timeouts; R10-2 notifier lifetime; R10-4 EINTR; R10-6; R12-1 stale-pid SIGHUP; R12-4/R15-4; R28-2 SIGCHLD race; R13-3 pipe CLOEXEC |
| CL-F Linux input | src/os/LinuxHotkeyEvdev.*, LinuxHotkeyListener.*, SingleInstance.*, + tests | R10-3 hot-add rescan; R10-5 fd leak; R28-1 joinable terminate; R12-2 XDG ownership |
| CL-G core hotkey/cmd | src/core/HotkeyTracker.*, HotkeyBinding.*, CommandModeController.*, delete EngineEvent.h, tests/test_hotkey.cpp, tests/fsm_test.cpp | R05-1/2/3 hotkey event mapping; R05-4 unbounded join; R01-5 stale header; R21-6 |
| CL-H stores | src/core/SettingsStore.*, ConfigManager.*, AtomicFile.*, StatsStore.*, HistoryStore.*, DictionaryStore.*, TransformStore.*, SnippetStore.*, PersonalDictionary.*, CrashReporter.*, + store tests | R02-1..7; R29-1 compaction data loss; R29-6; R12-7/8; R21-2/7; R22-3; fsync + .bak recovery |
| CL-I TUI | src/ui/tui/SettingsMenuModel.*, TuiApp.*, tests/test_tui_model.cpp | R09-1 NaN; R09-2..6; hide reserved `use_remote`/`remote_endpoint` keys (R17-3) |
| CL-J providers/LLM | src/stt/LocalWhisperProvider.*, GrpcInferenceProvider.*, src/stt/cloud/{IHttpTransport.h, WindowsHttpClient.*, GnaniRequest.*, MuseProvider.*}, src/llm/*, tests/Fakes.h | R17-1 language; R17-2 cancel race; R17-4/5; R18-1..4; R19-1..5 |
| CL-K build/CI/packaging (Wave 2) | CMakeLists.txt, .github/workflows/*, scripts/*.sh, scripts/package_windows.ps1, scripts/fetch_models.ps1, scripts/build_retry.ps1, installer/lwf.iss, packaging (non-service), server/*, docs (AGENTS/SECURITY/REPOSITORY_METADATA) | R25-1 P0 Linux .deb release job; R24-1 GUI gate (LWF_GUI=OFF); R24-3/4 installer; R25-2/3; R25-4/5/6; R26-1..6; R27-1/3..9; R03-2 |
| CL-L Windows UI (Wave 1, gated-off code) | src/ui/MainWindow.*, Overlay.*, widgets/*, pages/* | R07-1 compile includes; R07-2..5; R08-2..6 page logic (prep for GUI revival) |
| CL-M test hygiene | tests/apppaths_test.cpp, test_chunked.cpp, test_worker.cpp, test_log.cpp, test_cleanup.cpp | R22-1 wire orphan; R23-2..5; R21-3 |

## Cross-cluster API contracts (defined here, implemented in Wave 1)
1. `void DictationEngine::SetSettings(const EngineSettings&)` — CL-A
   implements (mutex-guarded), CL-B calls in ApplySettings.
2. `void LocalWhisperProvider::SetLanguage(const std::string&)` — CL-J
   implements (""/"auto" → whisper auto-detect), CL-B calls after
   construction with `config.Store().GetString("whisper_language")`.
3. `Autostart::SystemUnitInstalled()` made public — CL-C exposes, CL-D uses
   in doctor/status rows.
4. `IHttpTransport::Get()` default restored + optional cancel-token param on
   `Post` — CL-J only; fakes in tests/Fakes.h stay compatible via defaults.

## Deferred / waived (with reasons) — D-1 … D-12
- **D-1** R24-5 `-Wall/-Wextra` burn-down: flags exist nowhere; enabling
  without burning down the existing warning set would turn the G1 gate red.
  Dedicated follow-up.
- **D-2** R20-2/R20-4 miniaudio RT-thread architecture (lock-free queue, VAD
  off the audio thread): contained mitigations land (512 framing, exception
  guard, atomics); full refactor deferred.
- **D-3** R17-3/R30-2 wiring the gRPC remote provider: feature wiring on the
  offline-first path without dedicated coverage = regression risk. The lying
  TUI keys are hidden instead; provider is hardened for future wiring.
- **D-4** R24-1/R08-1 full GUI API re-port (14 removed store APIs): KINK-10
  continuation. `LWF_GUI` option (default OFF) gates the block; include-fix
  and page-logic fixes land as revival prep.
- **D-5** R24-6 transforms.json dead weight: harmless data file.
- **D-6** R24-8 app.manifest version templating: cosmetic.
- **D-7** R26-1 full sha256 manifest for 9 fetch_deps tarballs: partial fix
  (atomic .part downloads, commit-pin grpc); hash manifest is a follow-up.
- **D-8** R27-9 Docker base digest pinning: exact requirement versions land;
  digest pinning follow-up.
- **D-9** R23-6 source-as-text tests: intentional repo convention (style
  pins); kept.
- **D-10** R12-4/R12-8 NFS flock semantics + fcntl: single-user product edge.
- **D-11** R15-6 download resume + disk preflight: nice-to-have.
- **D-12** R18-5 WinHTTP session reuse: perf only.

## Reviewer cycle rule
Each cluster's committed diff is reviewed by a dedicated reviewer agent with
the original findings as the checklist. Verdict: APPROVE, or REJECT with
specific, actionable defects. Rejected clusters get a rework round (same
owner files). Cycle repeats until every cluster is approved. P3s may be
dropped only with a one-line reason in the ledger.
