# Deferred-issues burn-down plan (Wave 3) — 2026-12-21

## Mission
The 2026-12-21 repo-wide review closed all ~110 confirmed findings (see
`docs/agent-ops/20261221-code-review/`). This wave attacks what that
operation deferred: waivers D-1, D-5, D-6, D-7, D-8, D-11 and the five
reviewer nits accepted as-is (N-1..N-5). Everything tractable gets fixed
through parallel fixer + reviewer cycles until done or explicitly waived
with a concrete, current reason. Production path (Ubuntu 24.04 .deb, TUI)
stays green throughout.

## Work items

| ID | Origin | Item | Verdict |
|---|---|---|---|
| D-1 | R24-5 | `-Wall/-Wextra` burn-down | FIX: sizing build shows exactly 1 warning tree-wide (deprecated `CURLINFO_CONTENT_LENGTH_DOWNLOAD`, LinuxDownloader.cpp:78). Enable the flags + fix that one site. |
| D-5 | R24-6 | transforms.json dead weight | RESOLVED-AS-KEPT: not dead weight — TransformManager loads it, installer seeds it, tests pin it (CMakeLists.txt:756 waiver note). No change. |
| D-6 | R24-8 | app.manifest version templating | FIX: template `version="0.1.0.0"` from project VERSION via configure_file. |
| D-7 | R26-1 | sha256 manifest for fetch_deps tarballs | FIX: download every artifact, compute sha256, pin + verify in fetch_deps.sh/.ps1. Hashes are computed, never invented (AGENTS.md rule). |
| D-8 | R27-9 | Docker base digest pin | FIX: resolve the live `python:3.11-slim` manifest-list digest from the Docker registry API and pin `FROM python@sha256:...`. |
| D-11 | R15-6 | download resume + disk preflight | FIX: resume partial downloads (CURLOPT_RESUME_FROM_LARGE from existing file size) + statvfs free-space preflight. |
| N-1 | RV nit | evdev device cap is per-scan, not cumulative | FIX: make the cap cumulative across periodic rescans. |
| N-2 | RV nit | StatsStore non-object-root corrupt path not test-pinned | FIX: test in test_statsstore.cpp. |
| N-3 | RV nit | OpenRouter provider lacks a wired test | FIX: tests/test_openrouter.cpp against the IHttpTransport fake. |
| N-4 | RV nit | TriggerSocket/Autostart trust $XDG_RUNTIME_DIR paths | FIX: mirror SingleInstance's ownership validation (S_ISDIR + st_uid == geteuid, SingleInstance.cpp:71) at both derive sites. |
| N-5 | RV nit | Engine Quit-then-Start restart gap (latent) | FIX: guard the restart path in DictationEngine + regression test. |

## Re-affirmed waivers (not tractable in agent cycles — concrete reasons)
- **D-2** miniaudio RT-thread refactor: architectural change on the audio
  callback path; needs dedicated RT/TSan/perf harnessing beyond this wave.
  Mitigations already landed (512 framing, exception guard, atomics).
- **D-3** gRPC remote provider wiring: product decision (offline-first
  path); feature stays hardening-only until it has a deployment.
- **D-4** full GUI API re-port: KINK-10 decision, 14 removed store APIs;
  `LWF_GUI` gate + revival prep already landed.
- **D-9** source-as-text tests: intentional repo convention.
- **D-10** NFS flock semantics: single-user desktop product edge; no NFS
  test surface in CI.
- **D-12** WinHTTP session reuse: Windows-only perf item; no MSVC
  toolchain in this sandbox to verify a change (CI windows leg compiles
  the portable core only — WinHttpClient is `src/stt/cloud`, not in the
  MSVC leg's target graph).

## Fix clusters (file-disjoint ownership)

| Cluster | Owner files | Items |
|---|---|---|
| CL-W0 (orchestrator) | CMakeLists.txt, source/app.manifest, test registration | D-1 flag enablement (scoped to project targets, not _deps), D-6 manifest templating, wire CL-W1/CL-W6 test files into lwf_tests |
| CL-W1 | src/os/LinuxDownloader.{h,cpp}, tests/test_linux_downloader.cpp (new) | D-1 deprecation fix (`CURLINFO_CONTENT_LENGTH_DOWNLOAD_T`), D-11 resume + statvfs preflight, helper tests |
| CL-W2 | scripts/fetch_deps.sh, scripts/fetch_deps.ps1, server/Dockerfile, server/docker-compose.yml | D-7 sha256 manifest, D-8 digest pin |
| CL-W3 | src/os/LinuxHotkeyEvdev.{h,cpp}, tests/test_linux_evdev.cpp | N-1 cumulative device cap |
| CL-W4 | src/cli/TriggerSocket.{h,cpp}, src/cli/Autostart.{h,cpp}, tests/test_trigger_socket.cpp, tests/test_cli_autostart.cpp | N-4 XDG_RUNTIME_DIR ownership validation |
| CL-W5 | tests/test_statsstore.cpp (test-only unless a real defect surfaces) | N-2 corrupt-root pin |
| CL-W6 | src/llm/OpenRouterProvider.{h,cpp} (seam only), tests/Fakes.h (additive), tests/test_openrouter.cpp (new) | N-3 wired test |
| CL-W7 | src/core/DictationEngine.{h,cpp}, tests/test_streaming.cpp | N-5 quit/restart guard |

Rules carried over from the code-review operation:
- Fixers edit ONLY their owned files; no git commands; no cmake builds
  (orchestrator runs the single verification build; concurrent builds are
  unsafe). Best-effort `g++ -fsyntax-only` is allowed.
- Tests first when touching portable logic (AGENTS.md). Suite is doctest.
- Hygiene gate (`scripts/check_hygiene.sh`) lints comments/TODOs — keep
  comments meaningful and factual.
- Every committed diff is reviewed by a dedicated reviewer agent with the
  original item as the checklist; verdict APPROVE or REJECT with specific
  actionable defects; rejected clusters get a rework round.

## Verification bar
- Sizing build `build-warn` (already configured with `-Wall -Wextra`,
  CMAKE_POLICY_VERSION_MINIMUM=3.5): rebuild must show 0 warnings in
  project targets.
- `scripts/light-gates.sh` ALL GREEN (G1/G2/G4/privacy/smoke/daemon).
- G2 suite run 2x consecutively (rerun-flake check).
- CI on push: core + linux-port leg, TSan leg, windows-2022 leg all green.
- PROGRESS.md row + SUMMARY.md at close.
