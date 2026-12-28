# AGENTS.md — rules for agents working on Local WisperFlow

Local WisperFlow is local-first voice dictation for Windows and Ubuntu (press-to-talk,
VAD gating, whisper STT, optional local LLM cleanup, text injection) with an
opt-in cloud STT path behind a consent gate. Reconstructed rule sheet: the
original was lost with the dev-environment reset; the paragraphs below are
recovered verbatim from the S9 documentation patch where noted.

## Two platforms, one core (read before changing anything)

One repository, one `main`, no per-OS branches or forks of `src/core`.

**Status.** Ubuntu 24.04 is the production target. The Windows app is the
Dear ImGui tree (`src/ui/`), revived 2026-12-28 behind `LWF_GUI` (KINK-10:
it compiles under MSVC in CI and the pages are wired into MainWindow, but
runtime/visual verification is still unclaimed - G-W). The earlier web GUI
experiment (`gui/`) is **untested on Windows** and has no C++ WebView2 host
in `src/`. CI compiling or passing tests is not proof that the Windows app
runs. Never write "works on Windows" without a recorded manual run
(docs/MANUAL_TEST_WINDOWS.md). The repo-topology decision record is
docs/PLATFORM_REPO_STRATEGY.md (one repository, five required CI legs).

**Core is the union.** `src/core` may hold more than any one OS uses: it serves
the union of what Windows and Ubuntu need.
- Do not remove, rename or change the signature of a core API because one OS
  does not use it. Search both OS layers and the tests first.
- A platform may leave a core feature unused. That is not dead code.
- Union does not mean speculative: add to core only what a platform needs now.

**Core is change-averse.** Default to solving the task in the OS layer
(`src/os/`, the platform UI, the platform entry code). Change `src/core` only if:
1. the behavior is wrong on both platforms because of core; or
2. the task cannot be done outside core through an existing interface; or
3. the only alternative is copying the same logic into both OS layers.

"Cleaner", "simpler" and "while I am here" are not reasons.

When a core change is needed:
- State in the PR and docs/PROGRESS.md which condition (1-3) applies.
- Prefer additive changes (new method, new optional field with a default) over
  changing existing behavior.
- Write the test first. Keep OS headers and `_WIN32` / `__linux__` branches out
  of new core code; put the difference behind an interface.
- All Linux and Windows CI jobs must pass before merge.
- If it changes behavior on the other OS, say so explicitly.

**OS tasks stay in their lane.** A Ubuntu task does not edit Windows files, and
the reverse, unless a needed core change forces it.

## Build and gates

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build
```

- `LWF_BUILD_FULL=ON` (forced on Windows) builds whisper/llama/miniaudio
  and links the real providers. Windows always builds full.
- Windows-only sources (`src/os/*`, `src/ui/*`, `_WIN32` main) are type-checked with
  `zig c++ -fsyntax-only -target x86_64-windows-gnu -Isrc <file>` where zig exists.
- Gates beyond the build: `scripts/check_hygiene.sh` (comment/OS-header/TODO lint;
  `--self-test` plants offenders and verifies they are caught) and
  `scripts/check_no_network.sh` (network APIs only in src/os/WindowsDownloader.*,
  src/os/LinuxDownloader.*, src/stt/cloud/WindowsHttpClient.* and
  src/stt/cloud/CurlHttpClient.* — the gRPC inference client allowlist entry went
  with the removed client, issue #42; file-write APIs banned in
  src/audio|stt|vad|llm and most of core; cloud endpoint names only in
  src/stt/cloud/*). CI (.github/workflows/ci.yml) legs include (see the file for the full list,
  which also has ubuntu-26.04 and a windows-2022 `LWF_GUI=ON` compile job):
  ubuntu-24.04 core + linux-port (G1 warning gate, G2 ctest, G4 hygiene,
  privacy, smoke + daemon headless smoke, then the full two-phase
  LWF_BUILD_FULL build - phase 1 llama_ext bootstrap with the expected
  ggml-closure link failure, phase 2 re-configure + build + ctest), an
  ubuntu-24.04 ThreadSanitizer matrix leg (G2 under TSan + daemon smoke
  under TSan, fails on any collected race report), and a windows-2022
  MSVC portable core + tests leg (fetch_deps pins, VS 2022 configure,
  lwf_tests build, ctest -R lwf-tests, hygiene + privacy).
- Gate ledger: G1 build -j4 zero new warnings, G2 ctest green, G3 zig type-check of
  Windows sources, G4 scripts/check_hygiene.sh, G5 config_v0 backward-compat test.
  Update 2026-12-20: G3 is RUNNABLE here - `scripts/g3-zig-check.sh` (resolves zig
  from $ZIG, PATH, or `pip install ziglang`; 0.13 and 0.17.1 both verified green on
  the adapter layer - evidence docs/agent-ops/20261219-ubuntu-prod-m4/kink2-g3-zig.txt
  and docs/agent-ops/20261220-g3-recheck/g3-zig-0.17.1.txt). The studio GUI tree
  stays G3-red pending the KINK-10 decision (docs/QUESTIONS.md #12). MSVC has a CI
  box since kink 5: the windows-2022 leg gates the portable core under VS 2022
  (configure, lwf_tests build, ctest -R lwf-tests, hygiene + privacy). G-W (the
  full Windows GUI configure+build+link) stays "pending" - the GUI-tree revival
  is recorded per task in docs/QUESTIONS.md (KINK-10).

## Dependencies (offline recipe)

- Offline dependency tarballs are NOT in git anymore (`_deps-cache/` ignored).
  `scripts/fetch_deps.sh` / `fetch_deps.ps1` rebuild the llama tag tarball,
  passed via `-DLLAMA_URL=file://...`. The scripts also still rebuild the grpc
  tag + submodule tarball set from before issue #42 removed the gRPC client:
  CMake no longer declares `GRPC_URL`, so that artifact is unused by the build,
  and `tests/test_fix_ft.cpp` (W09-2) pins the .sh/.ps1 parity that keeps it.
- **whisper needs a patch**: `patches/whisper-v1.9.3-ggml-alias.patch` guards its
  unconditional `ggml::ggml` ALIAS so llama's installed package can define that
  namespace first. Applied by idempotent `patches/apply_vendor_patch.cmake`
  (-DPATCH_FILE=...); with FETCHCONTENT_SOURCE_DIR overrides the patch step is skipped,
  so apply it manually to the cached source once.
- ONNX Runtime is prebuilt rather than fetched by CMake. The pinned
  `scripts/install_ubuntu_deps.sh` installer downloads/verifies ONNX Runtime
  v1.20.1 and Silero VAD v6.3 into `third_party/onnxruntime` and
  `models/silero_vad.onnx`. Developer builds may omit it and skip VAD;
  production CI/release runs set `LWF_REQUIRE_VAD=ON` so missing headers,
  shared libraries or model fail configuration. The Linux .deb installs
  `libonnxruntime.so*` and the model beside the daemon, with `$ORIGIN`
  runtime lookup and generated Debian shared-library dependencies.
- **gRPC was REMOVED (issue #42)**: the never-constructed
  `src/stt/GrpcInferenceProvider.*` client, its FetchContent fetch, the
  protoc/grpc_cpp_plugin stub generation into `build/generated/` and the
  `lwf_proto` library are gone — the client used insecure credentials,
  exceeded gRPC's 4 MB default receive limit on long dictation clips and
  collapsed every failure into "gRPC failed". `proto/inference.proto` and
  `server/` stay as the wire contract for a future TLS-based remote engine;
  `use_remote`/`remote_endpoint` stay reserved config keys.

## Config and data

- Config keys (`config.json`): `hotkey_code`, `whisper_model_path`, `vad_threshold` are
  required; `llm_model_path`, `use_remote` (default false) and `remote_endpoint`
  (default `localhost:50051`) optional. The full schema with defaults lives in
  `SettingsStore::BuildSchema()` (src/core/SettingsStore.cpp); keys are additive-only
  across releases and unknown keys are preserved on save. Cloud STT is opt-in:
  `stt_provider` (`local` default; `gnani` | `elevenlabs` | `muse`) needs
  `stt_consent_accepted=true` plus the provider's key from the environment only
  (`GNANI_API_KEY` / `ELEVENLABS_API_KEY` / `META_MODEL_API_KEY`, single source in
  `src/core/ConsentGate.cpp`), never logs transcripts or keys, and only ever falls back
  cloud -> local (see `docs/STT_CLOUD.md`). The in-app consent surface is Settings >
  Cloud (S5); failed attempts keep a redacted error `detail` (lwf::RedactSecret/
  RedactAuthValues, src/core/Redact.h) in the attempt stats. Data files live under
  `%APPDATA%\LocalWisperFlow` (LWF_HOME overrides): config.json, dictionary.json,
  snippets.json, app_profiles.json, history.jsonl, models.json, logs/, models/.
- Streaming STT (E1): the engine commits a committed-samples slice on VAD pauses
  (>= `streaming_pause_ms` after >= `streaming_min_segment_ms`) into `StreamingDictator`
  (single worker, strict FIFO, rolling 200-char context passed via the additive
  `IInferenceProvider::TranscribeWithPrompt`); any segment failure falls back to one-shot
  full-buffer transcription; cancel discards in-flight work. LocalWhisperProvider merges
  the dictionary prompt prefix with the rolling context under a 600-char cap and honors
  `RequestCancel()` via whisper's ggml abort callback (verified against vendored
  whisper.h v1.9.3).

## Cloud STT stack (S0-S8)

`SttRouter` (core) picks cloud vs local via `ConsentGate` and owns the one-way fallback;
providers live in `src/stt/cloud/` behind `ISttProvider` and share
WavEncoder/MultipartBuilder/ClipSplitter (`MultipartBuilder::AddJsonField` renders a
content-typed, filename-less part for Muse's `request` part). Every provider loop aborts
on first failure, honors the cancel check between clips, and redacts
`SttAttemptStats::detail`. `stt_language` is provider-neutral:
`sttlang::ElevenLabsLanguageCode` picks the first valid ISO token,
`sttlang::MuseLanguageBias` maps codes to the vendor's language names (indic-auto -> the
Indic subset of Muse's 25 documented languages). `lwf-cloud-bench` benchmarks the offline
cloud path with a loopback transport (docs/BENCHMARKS.md); contracts were verified from
vendor docs on 2026-11-04, NOT yet against the live APIs. Both production transports carry
the same cancel contract (R19-2: WindowsHttpClient closes its WinHTTP handle,
CurlHttpClient aborts via the libcurl progress callback returning non-zero); the Linux
daemon wires the three providers with the same consent gate (issue #55).

## Crash handling and resilience

- Crash handling (E3): `os/CrashHandler` installs SetUnhandledExceptionFilter and writes
  `crash-<ts>.txt` through the portable `lwf::CrashReporter` (version from
  `LWF_APP_VERSION` compile definition set from project VERSION; FSM state mirrored from
  the FSM transition listener into an atomic; log tail via the Log ring buffer). Next
  launch surfaces a one-time notice and renames the file to `.seen.txt`.
- Resilience (E2): model load failures at startup are caught in main (bad_alloc ->
  ModelLoadFailed with smaller-model advice; other -> ModelMissing + UnavailableStt
  placeholder, cleanup auto-disabled without an LLM, VAD failure degrades to no gating);
  notices surface through EngineBridge after wiring. Mic loss is detected via miniaudio's
  stopCallback (only while capturing) -> `IAudioCapture::DeviceLost()` -> engine discards
  with MicLost.

## Working rules for agents

- Read docs/PROGRESS.md before starting; record what you did there (one row per task
  with gates run). Honest limits: Windows-only behavior (hook, tray, overlay, injector,
  downloader, installer, crash filter) is adapter code with manual checklists in
  docs/MANUAL_TEST_WINDOWS.md — not claimed as verified.
- Tests first when touching portable logic; the suite is doctest (tests/), hermetic via
  tests/V0ConfigFixture.h (seeds the untracked v0 config data).
- Never invent model URLs, SHA-256 values, vendor prices or API shapes: contracts come
  from vendor documentation pages and are recorded in src/stt/cloud/*Contract.h and
  docs/STT_CLOUD.md with the date they were checked.
- Secrets (API keys) only ever cross the process boundary via the environment; they are
  redacted from every stored log line (lwf::RedactSecret / RedactAuthValues).
