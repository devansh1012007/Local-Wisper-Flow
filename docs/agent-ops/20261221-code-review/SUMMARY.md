# Repo-wide Code Review — Operation Summary (2026-12-21)

## Pipeline
- **Review phase**: 30 parallel review agents (R01–R30), module × concern
  slices, read-only, structured P0–P3 output → ~110 confirmed findings
  (5 P0, 26 P1, 47 P2, ~35 P3). Plan: `PLAN.md`.
- **Wave 1 (code)**: 12 parallel fixers CL-A…CL-M on file-disjoint clusters
  → orchestrator build + 481-case suite (3 consecutive runs) → 13
  per-cluster commits → 12 parallel reviewers (RV-A…RV-M).
- **Wave 2 (build/ops)**: CL-K1 (CMake/CI/installer/packaging) + CL-K2
  (scripts/server/docs) in parallel with the reviewer wave → 2 reviewers
  (RV-K1/RV-K2).
- **Result**: ALL 14 reviewers APPROVED; zero rejections. One MSVC-leg
  regression (`_commit` on a read-only fd) was caught by RV-H, fixed in
  `66a4b50` the same wave; RV-K2 caught a compose/server loopback conflict,
  fixed in `8bdf37f`.

## Verification bar (local, at every wave)
- `scripts/light-gates.sh`: G1 build 0 new warnings, G2 ctest 481/481,
  G4 hygiene, privacy no-network, `--smoke` banner, headless daemon
  start/SIGHUP/SIGTERM-exit-0.
- Dedicated ncurses build (`build-tui`, extracted headers): TuiApp.cpp
  compiled + linked.
- Suite run 3× consecutively (rerun-flake hardening: V0ConfigFixture
  CWD/exe-dir config.json interference stashed by apppaths_test).
- Local `cpack -G DEB` sanity: icon + component files present.
- CI: TSan leg green on wave-1 push; the wave-1 windows-2022 failure was
  the `_commit` bug (run predates the fix); wave-2 run carries the fix.

## Cluster → commit map
| Cluster | Commit | Subject |
|---|---|---|
| plan | bc518f4 | review plan, clusters, contracts, waivers D-1..D-12 |
| CL-A | 2323586 | engine lifecycle/audio-thread safety (shutdown UAF, VAD framing, atomics, commit race, SetSettings) |
| CL-B | 17b51b5 | daemon wiring (trigger gate, corrupt reload, SIGHUP hotkey retry, live settings, SetLanguage) |
| CL-C | dee0d3f | autostart/systemd truthfulness + hardening |
| CL-D | d0ea38f | CLI EOF-safety + trigger-socket protocol |
| CL-E | 4baa746 | Linux OS services (curl timeouts, notifier, SIGCHLD, pid identity) |
| CL-F | e8ae1a9 | Linux input (evdev hot-add, joins, XDG ownership) |
| CL-G | 37bb9ea | hotkey event mapping (double-tap, F1-F24, HandsFreeToggle) |
| CL-H | 1714e39 | stores durability (fsync, .bak, unique tmp, compaction guard) |
| CL-I | 6e42489 | TUI (NaN, ERR-quit, editor F-keys, escdelay, reserved keys hidden) |
| CL-J | f7e53e7 | providers (whisper language, cancel, deadlines, OpenRouter revived compile-clean) |
| CL-L | 95be114 | Windows UI revival prep (MSVC includes, wizard, page logic) |
| CL-M | 3c12bd7 | orphan tests wired + hardened |
| ORCH | b370766 | CMake orphan wiring, ApiKeyStore perms, hygiene allowlist |
| CL-K1 | a2625ac | release.yml Ubuntu .deb job, LWF_GUI gate, installer fixes |
| CL-K2 | 6f99e2f | fetch_deps integrity (grpc@4e9357b), gates anchored, loopback gRPC, docs truthful |
| ORCH | 66a4b50, 8bdf37f | reviewer follow-ups (_commit write fd, compose bind, apppaths stash) |

## Deferred (waivers, from PLAN.md)
D-1 `-Wall/-Wextra` burn-down · D-2 miniaudio RT-thread architecture ·
D-3 gRPC remote provider wiring (keys hidden in TUI instead) · D-4 full GUI
API re-port (KINK-10; `LWF_GUI` option OFF) · D-5 transforms.json dead
weight · D-6 manifest version templating · D-7 full sha256 dep manifest ·
D-8 Docker base digest pin · D-9 source-as-text tests (intentional) ·
D-10 NFS flock · D-11 download resume · D-12 WinHTTP session reuse.

## Reviewer follow-up nits accepted as-is (documented)
- Engine: audio callback may briefly block on commit_mutex_ during the
  streaming commit copy (architectural, D-2); Quit-then-Start restart gap
  (latent; no caller).
- Evdev: device-count cap enforced per-scan, not cumulative (pathological).
- TriggerSocket/Autostart still trust $XDG_RUNTIME_DIR paths (SingleInstance
  validates; these derive after it).
- OpenRouter provider: cancel/finish_reason paths compile-clean but lack a
  wired test (feature activation is D-3).
- StatsStore non-object-root corrupt path not test-pinned.
