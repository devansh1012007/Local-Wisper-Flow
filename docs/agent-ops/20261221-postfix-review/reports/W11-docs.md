# W11 docs accuracy — post-fix review (2026-12-21)

Scope: user-facing docs vs code, branch `linux/ubuntu-24.04`, clean tree. Exclusions
honored: waived D-2/D-3/D-4/D-9/D-10/D-12 (e.g. the README Windows-GUI description and
its two-phase VS build block are KINK-10/D-4 scope and are NOT reported; noted under
Verified-clean), nothing from docs/PROGRESS.md's DONE ledger. Read-only: no tracked file
modified; the only write is this report.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W11-1 | P1 | doc | CHANGELOG.md:6, RELEASE.md:12, DEPLOYMENT.md:3-10, SECURITY.md:43-44, docs/RELEASE.md:3-5,50-78 | Four user-facing docs promise Windows installers/ZIP/latest.json releases; release.yml publishes only the Ubuntu .deb (Windows packaging parked, KINK-10) |
| W11-2 | P2 | doc | DEPLOYMENT.md:23-30 | "Current Linux CI test blocker (2026-12-09)" is resolved — neither cited test exists in tests/ any more and CI is green |
| W11-3 | P2 | ux | docs/STT_CLOUD.md:85-94 (also README.md:190, MANUAL_TEST_WINDOWS.md:268) | S0 verification instructions prescribe `scripts/gnani_smoke.py` + `tests/data/sample.wav`; neither file exists |
| W11-4 | P2 | ux | PRIVACY.md:21-22 (also NOTICE.md:46-47) | "How to enable … AND store a key" — the app never stores keys anywhere; keys are env-only |
| W11-5 | P2 | doc | docs/ARCHITECTURE.md:4-5,91,96-97 | Module map, the windows.h rule and the CI description all predate the Linux port |
| W11-6 | P3 | doc | docs/STT_CLOUD.md:59,74-76,114 | WindowsHttpClient cited at `src/os/` (actual: `src/stt/cloud/`), src network allowlist attributed to the wrong gate script, "(local/gnani today)" provider combo |
| W11-7 | P3 | doc | AGENTS.md:23-26 | check_no_network.sh allowlist description drifted: omits LinuxDownloader, wrong WindowsHttpClient path, cites nonexistent gnani_smoke.py |
| W11-8 | P3 | doc | docs/UBUNTU_DECISIONS.md:16-18 | `.deb` packaging listed as deferred non-goal; it has landed and is the production deliverable |
| W11-9 | P3 | doc | docs/README.md:29-35 | Docs index stale: "no changelog.md" while root CHANGELOG.md exists; six current UBUNTU_* docs + docs/RELEASE.md unindexed |
| W11-10 | P3 | nit | PRIVACY.md:30-32, SECURITY.md:37-38 | "off by default as a daily automatic check" describes a feature no code implements; "three allowlisted seams" vs the gate's own "exactly four places" |

## Detail

### W11-1 (P1, doc) — Release-artifact claims contradict release.yml reality
**What**: CHANGELOG.md:6 — "Existing Windows release automation continues to publish
the portable package, installers, checksums, and update manifest when a version tag is
pushed." RELEASE.md:12 — release.yml "builds and tests the Windows application, packages
release assets, and creates a GitHub Release." DEPLOYMENT.md:3-10 — "Its deployment path
is the Windows installer or portable ZIP attached to a GitHub Release" + a Release
channels list (online installer, full/offline installer, portable ZIP, `latest.json`).
SECURITY.md:43-44 — "Every tagged release publishes a `SHA256SUMS.txt` covering the
installer and the portable zip." docs/RELEASE.md:3-5,50-78 — "The release workflow …
automates steps 4-9 on every `v*` tag", §"4-9. What release.yml does (windows-latest)"
listing the portable zip, `iscc` installers, signing, SHA256SUMS over installer+zip,
`latest.json`, and a draft release.
**Why false at HEAD**: `.github/workflows/release.yml` was rewritten by a2625ac
(2026-12-21). `windows-release` runs on windows-2022 (release.yml:52) and builds ONLY
`lwf_tests` — "Build lwf_tests (portable core under MSVC)" (release.yml:80-84) with
`ctest -R lwf-tests` (:96-97); the header states the Windows GUI does not compile and
"the Windows packaging … is PARKED with the GUI" and "latest.json is not emitted while
there is no Windows app to update" (release.yml:11-24). The production deliverable is
`ubuntu-release` — "the production .deb" (release.yml:99-104) — which packages
`local-wisper-flow_*_amd64.deb` with `cpack -G DEB`, writes `SHA256SUMS.txt` over the
.deb only (release.yml:183), and publishes via `gh release create` (:203-204, not a
draft). A user following these docs looks for a Windows installer that a `v*` tag can
no longer produce, and "verifies" it against a SHA256SUMS.txt that covers only the .deb.
**Suggested fix**: update all five files to the two-job reality (MSVC core-validation
leg + Ubuntu .deb + .deb-only SHA256SUMS), mark the Windows zip/installer/signing/
latest.json sequence as dormant pending the KINK-10 revival (it already lives in
release.yml's header comment and in `scripts/package_windows.ps1` + `installer/lwf.iss`),
and correct docs/RELEASE.md:50's "(windows-latest)" to windows-2022.
**Confidence**: high (every claim checkable against release.yml lines cited; drift
introduced by commit a2625ac; DEPLOYMENT/RELEASE root last touched at a400435, before it).

### W11-2 (P2, doc) — DEPLOYMENT.md "Current Linux CI test blocker (2026-12-09)" is stale
**What**: DEPLOYMENT.md:23-30 claims the Linux test executable still fails: "The
source-scan test expects the removed `ProgressPill` and `CategoryRowsFor` UI to be
absent, while `InsightsPage.cpp` still references them", "The shared layout-token test
flags numeric spacing in `InsightsPage.cpp`", and "The remaining source/test mismatch is
not resolved yet … then require both Linux and Windows CI to pass before publishing".
**Why false**: no test in `tests/` references `ProgressPill`, `CategoryRowsFor` or
`InsightsPage` any more (rg over tests/ → zero matches; the only remaining references
are `src/ui/pages/InsightsPage.cpp:99,114`, compiled only under the parked LWF_GUI,
CMakeLists.txt:615), and no layout/spacing-token test exists in the tree. The suite is
green (540/540, docs/agent-ops/20261221-final-residuals/SUMMARY.md:24; branch CI green).
A release operator reading DEPLOYMENT.md would believe CI is red and a reconciliation
task is open.
**Suggested fix**: delete or replace DEPLOYMENT.md:23-30 with a dated one-liner
("resolved 2026-12-1x: the Insights source-scan tests were removed/reworked; suite
green"), and fold the "CI must pass before release" requirement into the operator
checklist above it.
**Confidence**: high.

### W11-3 (P2, ux) — S0 smoke-check instructions reference files that do not exist
**What**: STT_CLOUD.md:85-94 instructs: "Before relying on cloud mode, run the smoke
test with a real key: `GNANI_API_KEY=... python3 scripts/gnani_smoke.py --file
tests/data/sample.wav` … Use `--dry-run` to inspect the exact multipart layout".
README.md:190-191 sends users there ("Before trusting a cloud path, run the S0 smoke
check … (docs/STT_CLOUD.md)"); MANUAL_TEST_WINDOWS.md:268-269 repeats it with
`--dry-run`; QUESTIONS.md:31-32 prescribes it to the owner; STT_CLOUD.md:74-76 also
cites the script as an allowlisted endpoint location.
**Why it cannot work**: `scripts/` contains no `gnani_smoke.py` (verified by ls), and
`tests/data/` contains only `config_v0.json` — no `sample.wav`, no "tests/data guide"
(STT_CLOUD.md:224's own S0 ledger row). docs/PROGRESS.md:163-164 records the script "was
lost with the base and is not rebuilt here". Not covered by any waiver (D-9 is
source-as-text tests; this is a missing tool the current docs prescribe as the live-API
verification step).
**Suggested fix**: either rebuild the S0 smoke script + sample WAV (its contract is
fully specified by GnaniContract.h and the multipart builder), or rewrite
STT_CLOUD.md:78-94 (and the README/MANUAL_TEST/QUESTIONS pointers) to describe the
actual substitute (e.g. a first live dictation checked against GnaniContract.h, as the
ElevenLabs/Muse rows already do).
**Confidence**: high.

### W11-4 (P2, ux) — PRIVACY.md tells users to "store a key"; no key storage exists
**What**: PRIVACY.md:21-22, "How to enable": "Settings > Cloud: accept the consent
notice AND **store a key**" and "Settings > Cleanup: choose OpenRouter, accept consent,
**store a key**". NOTICE.md:46-47 repeats "nothing is sent until the user enables a
provider and stores an API key".
**Why misleading**: keys are environment-only by design: ConsentGate.cpp:13-15 maps
gnani/elevenlabs/muse to `GNANI_API_KEY`/`ELEVENLABS_API_KEY`/`META_MODEL_API_KEY`;
OpenRouterContract.h:10 uses `OPENROUTER_API_KEY`; the Cloud UI itself says "Cloud is
active only while the provider API key is present in [the environment]" /
"The API key is read from the environment and is never written"
(src/ui/MainWindow.cpp:770-772); ApiKeyStore has no production caller (rg: only its own
cpp/h + tests), as SECURITY.md:21-29 correctly documents. A user following PRIVACY.md
hunts for a key-storage field that does not exist on any platform.
**Suggested fix**: PRIVACY.md:21-22 and NOTICE.md:46-47: "store a key" → "set the
provider's key in the environment (`GNANI_API_KEY` / `ELEVENLABS_API_KEY` /
`META_MODEL_API_KEY` / `OPENROUTER_API_KEY`)" — matching SECURITY.md's accurate wording.
**Confidence**: high.

### W11-5 (P2, doc) — ARCHITECTURE.md predates the Linux port
**What/Why**:
- ARCHITECTURE.md:4-5: "`src/os/` holds thin Windows adapters; `src/ui/` the GLFW/ImGui
  windows (built only under WIN32)". src/os/ now holds eight Linux adapter pairs
  (LinuxDownloader, LinuxHotkeyEvdev, LinuxHotkeyListener, LinuxTextInjector,
  LinuxKeysym, LinuxNotifier, LinuxPlatform, LinuxProcess — see src/os/ listing), and
  src/ui/ additionally contains `tui/` (the ncurses settings TUI built on Linux,
  src/ui/tui/TuiApp.cpp).
- ARCHITECTURE.md:5-6: "`<windows.h>` never appears outside `src/os/*.cpp`" — false:
  src/stt/cloud/WindowsHttpClient.cpp:3, src/ui/MainWindow.cpp:24, src/ui/Overlay.cpp:17
  include it; check_hygiene.sh:38-48 explicitly allowlists exactly those three files
  ("windows.h outside src/os/ and the cloud HTTP client").
- ARCHITECTURE.md:91: Linux default build is "`local-wisper-flow` stub" — it is the
  full CLI/daemon/TUI binary (src/main.cpp:1319-1468).
- ARCHITECTURE.md:96-97: "CI …: Linux core job … and Windows full job (cached tarballs,
  two-phase configure, MSVC, ctest)". ci.yml has three jobs — linux-ubuntu-24 (core +
  full two-phase build, ci.yml:17,97-127), tsan-ubuntu-24 (ci.yml:145-146), and
  windows-2022 "MSVC portable core + tests" (ci.yml:279-280) — no Windows *full* job
  exists (GUI parked; CMakeLists.txt:46-54: "local-wisper-flow does not build on
  Windows until the revival").
**Suggested fix**: one edit pass over ARCHITECTURE.md: os/ = platform adapters
(Windows + Linux), ui/ = parked WIN32 GUI + Linux TUI, drop or qualify the windows.h
sentence to cite the hygiene allowlist, fix the CI paragraph to the three legs, and
delete "stub".
**Confidence**: high.

### W11-6 (P3, doc) — STT_CLOUD.md stale paths, wrong gate script, stale combo
**What/Why**:
- STT_CLOUD.md:59 and :74-75 locate `WindowsHttpClient` at `src/os/WindowsHttpClient.*`;
  the file is `src/stt/cloud/WindowsHttpClient.{cpp,h}` (src/stt/cloud/ listing;
  check_no_network.sh:20 allowlist path).
- STT_CLOUD.md:74 says the "Network allowlist" is `scripts/check_hygiene.sh` — the src
  network-API allowlist lives in check_no_network.sh:20-23 (check_hygiene.sh only checks
  endpoint names in scripts/ and server/, check_hygiene.sh:73).
- STT_CLOUD.md:45, in the all-providers Configuration section: "The API key is read
  **only** from `GNANI_API_KEY`" — true for Gnani but wrong to state in the shared
  section (line 17 and ConsentGate.cpp:13-15 list the other two).
- STT_CLOUD.md:113-114: "a provider combo (local/gnani today)" — the combo is
  {"local","gnani","elevenlabs","muse"} (MainWindow.cpp:735; MANUAL_TEST_WINDOWS.md:262
  agrees).
**Suggested fix**: correct the two path citations, attribute the src allowlist to
check_no_network.sh, generalize the key sentence, update the combo list.
**Confidence**: high.

### W11-7 (P3, doc) — AGENTS.md gate-allowlist description drifted
**What/Why**: AGENTS.md:23-26 describes check_no_network.sh as "network APIs only in
src/stt/GrpcInferenceProvider.*, src/os/WindowsDownloader.* and
src/os/WindowsHttpClient.*; … cloud endpoint names only in src/stt/cloud/* and
scripts/gnani_smoke.py". The actual allowlist (check_no_network.sh:20) is four files:
GrpcInferenceProvider, src/os/WindowsDownloader, **src/os/LinuxDownloader**, and
**src/stt/cloud/**WindowsHttpClient; and scripts/gnani_smoke.py does not exist (its
carve-out in check_hygiene.sh:73 is for a phantom file). An agent trusting this line
would expect LinuxDownloader to fail the gate and look for WindowsHttpClient in the
wrong directory.
**Suggested fix**: mirror the script's own header ("exactly four places": gRPC client,
the two model downloaders, the cloud STT HTTP client — check_no_network.sh:2-4) and drop
the gnani_smoke.py mention (or the gate's dead carve-out with it).
**Confidence**: high.

### W11-8 (P3, doc) — UBUNTU_DECISIONS.md: .deb still listed as a deferred non-goal
**What/Why**: UBUNTU_DECISIONS.md:16-18: "Deferred (non-goals): `.deb`/AppImage
packaging (L8), …". The .deb has since landed and is the shipped deliverable: P2-8
(UBUNTU_DEPS.md:67-76 "Packaging (P2-8): `cpack -G DEB` … produces
local-wisper-flow_0.1.0_amd64.deb"), release.yml:103-104 ("ubuntu-release … production
.deb"), commits 7c85035/a2625ac. Only AppImage remains a non-goal.
**Suggested fix**: annotate the row "(.deb landed as P2-8 — see UBUNTU_DEPS.md;
AppImage still out of scope)" so the decision record stays a truthful history.
**Confidence**: high.

### W11-9 (P3, doc) — docs/README.md index is stale (2026-11-10 sweep)
**What/Why**: docs/README.md:30-35 asserts "This repo has no `adr/`, `runbooks/`,
`operations.md`, `changelog.md` or `tech-debt.md`" — root `CHANGELOG.md` has existed
since cd37eca (2026-12-09), and README.md:246 links it. The "Current" table (lines
8-17) also predates the Linux port and omits six current docs: UBUNTU_DECISIONS,
UBUNTU_DEPS, UBUNTU_PROD_PLAN, UBUNTU_PROD_SPEC, UBUNTU_TEST_MATRIX and docs/RELEASE.md
(all referenced from README.md:49-88). A new user's map of `docs/` misses the
deployment/deps guidance the README itself points at.
**Suggested fix**: re-sweep the index: add the UBUNTU_* row(s) + docs/RELEASE.md, and
re-word the absence list ("no docs/changelog.md; the root CHANGELOG.md is the changelog").
**Confidence**: high (staleness is certain; impact is index-only, hence P3).

### W11-10 (P3, nit) — two wording inaccuracies in PRIVACY/SECURITY
**What/Why**:
- PRIVACY.md:30-32: "an explicit 'Check for updates' (off by default as a daily
  automatic check; see Settings > General)" — no scheduler, timer, daily check or
  auto-check setting exists anywhere: VersionCheck is "manual-check path" only
  (src/core/VersionCheck.h:6), no schema key covers it (SettingsStore.cpp:33-92), and
  SECURITY.md:62-66 correctly says the check "is manual and inert by design". The
  parenthetical implies an opt-in automatic check that no build implements.
- SECURITY.md:37-38: "outside the **three** allowlisted seams (model downloader, cloud
  STT HTTP client, gRPC inference client)" vs check_no_network.sh:2-4's own count
  "exactly four places" (Windows + Linux downloaders counted separately in the
  allowlist, check_no_network.sh:20).
**Suggested fix**: PRIVACY.md: "an explicit, user-initiated 'Check for updates'
(no automatic check exists)"; SECURITY.md: "four allowlisted files (three seams)" or
match the script's wording.
**Confidence**: high on the facts, low user impact.

## Verified-clean areas

- **README settings table (focus 1)**: all 31 rows match `SettingsStore::BuildSchema()`
  exactly — every key, every default (hotkey_code 165, double_tap_window_ms 400,
  min_hold_ms 250, max_recording_ms 30000, hands_free_silence_ms 1500,
  avoid_altgr_conflict true, whisper_model_path ggml-base.en.bin, whisper_language auto,
  vad_threshold 0.6, llm_model_path empty, cleanup_* 4/2000/true, snippet_mode whole,
  command_timeout_ms 8000, use_remote false, remote_endpoint localhost:50051,
  stt_* local/false/indic-auto/15000/40, inject_delay_ms 0, streaming_* true/3000/700,
  sound_* true/0.3, history_enabled true, debug_log_transcripts false) vs
  SettingsStore.cpp:35-91. README declares itself "the important rows" and points at
  BuildSchema() for the rest — no misdirection.
- **README command table (focus 2)**: every command/flag verified in
  src/main.cpp:1319-1468 and helpers — setup:1355, doctor:1333, status:1336,
  report [--out FILE]:1339-1353, model install|list|remove:1358-1379 (`remove` exists),
  autostart enable|disable|status:1381-1401, --daemon:1407, --trigger
  toggle|cancel|paste-last:1411-1431 (paste-last parses, TriggerSocket.cpp:63), bare
  invocation = ncurses TUI:1435; help text matches the README table verbatim.
- **README hotkey table (focus 3)**: hotkey_ptt (wizard-set; legacy fallback RightAlt at
  HotkeyBinding.cpp:198-211, setup recommends Right Alt, SetupFlow.cpp:24),
  hotkey_handsfree/command/paste_last empty, hotkey_cancel "Escape" —
  SettingsStore.cpp:40-44 + HotkeyBinding.cpp:184-243.
- **README privacy claims (focus 4)**: no telemetry / offline default enforced by
  check_no_network.sh; env-only keys (ConsentGate.cpp:13-15); `report` redacts history
  text from the log tail before writing (Mains.cpp:317-336, FR-14); strace evidence file
  exists (docs/agent-ops/20261219-ubuntu-prod-le/fr03-strace.txt). "F2 saves + SIGHUPs
  the daemon" and the `[applies now]`/`[restart]` labels are real
  (TuiApp.cpp:62,176-250,446; schema hot_apply flag).
- **models.json (focus 5)**: `verify_model_hashes.sh --lint` OK on all 4 entries —
  https HF URLs pinned to 40-hex commits, 64-hex sha256, positive size_bytes — matching
  InstallMain's refusal of unpinned entries (Mains.cpp:391-393) and the catalog comment.
  NOTICE.md dependency pins all match CMakeLists.txt (whisper v1.9.3, llama b10603,
  miniaudio 0.11.25, grpc v1.71.0, glfw 3.4, imgui v1.92.9b, json v3.12.0, doctest
  v2.4.12).
- **Internal links (focus 6)**: every path referenced by the reviewed root docs exists —
  .github/REPOSITORY_METADATA.md, .github/dependabot.yml, both workflows, LICENSE,
  NOTICE, CONTRIBUTING, SECURITY, DEPLOYMENT, RELEASE, CHANGELOG, docs/UBUNTU_*,
  docs/STT_CLOUD.md, installer/lwf.iss, scripts/package_windows.ps1,
  source/app.manifest.in, patches/whisper-v1.9.3-ggml-alias.patch, the AGENTS.md
  evidence files. Only exception: the gnani_smoke.py/sample.wav pair (W11-3).
- **UBUNTU_DEPS.md vs install_ubuntu_deps.sh (focus 7)**: apt list identical
  (11 packages, script:112-120); ONNX pin 67db4dc1…a105 (script:32) and silero v6.3 pin
  f6f4407b…9b31 (script:41) match the doc; two-phase full-build recipe matches ci.yml.
- **STT_CLOUD.md provider contracts (focus 8)**: all checkable contract constants match —
  GnaniContract.h:7-23 (api.vachana.ai, /v1/asr/recognize, X-API-Key-ID, prisma-v3.0,
  keyterms 200/50/5, 29.5 s clips), ElevenLabsContract.h:7-22
  (api.elevenlabs.io/v1/speech-to-text, xi-api-key, scribe_v2), MuseContract.h:7-20
  (api.meta.ai/v1/asr/transcribe, Bearer, muse-voice-transcribe-1.0, PUSH_TO_TALK, WAV,
  kMaxClipMs 595000, keywords 200); stt_* defaults/ranges match the schema
  (SettingsStore.cpp:69-73). Fallback/cancel/empty-transcript semantics described
  consistently.
- **CHANGELOG ordering (focus 10)**: CHANGELOG.md has no dated entries to order — only
  the stale Unreleased bullet (W11-1); nothing else to check against `git log`.
- **Dated/historical docs are honestly labeled**: STUDIO_PLAN.md:3-7 and
  STUDIO_CHECKLIST.md:3-7 carry SUPERSEDED banners; UI_AUDIT.md, UBUNTU_PROD_PLAN.md,
  UBUNTU_PROD_SPEC.md are dated point-in-time records ("Draft for owner review",
  "Verified at cb0389e"); UBUNTU_TEST_MATRIX rows cite real evidence files that exist;
  BENCHMARKS.md numbers are dated and hedged. transforms.json is the live TransformManager
  seed (D-5 resolved-as-kept) — no doc makes claims it contradicts.
- **Excluded by waiver D-4 (not reported as findings, on record only)**: the README
  Windows-GUI product description and its VS2022 two-phase build block cannot produce a
  Windows app at HEAD (CMakeLists.txt:46-54, local-wisper-flow "does not build on Windows
  until the revival"); MANUAL_TEST_WINDOWS.md sections A/R assume that revival. These
  are KINK-10 re-port scope, parked by design.
