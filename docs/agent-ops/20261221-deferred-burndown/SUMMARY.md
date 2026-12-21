# Deferred-issues burn-down (Wave 3) — Operation Summary (2026-12-21)

## Pipeline
- **Scope**: everything the 2026-12-21 code review deferred — waivers D-1,
  D-6, D-7, D-8, D-11 and the five reviewer nits accepted as-is
  (N-1..N-5). Plan: `PLAN.md` (commit 9023d3f).
- **Fix phase**: 7 parallel fixer agents (CL-W1..CL-W7) on file-disjoint
  clusters + orchestrator wiring (CL-W0: `-Wall -Wextra` on all project
  targets, app.manifest version templating, test registration, the
  `size_bytes` call site).
- **Review phase**: 8 parallel reviewer agents (RV-W0..RV-W7), one per
  commit, original item as checklist, APPROVE/REJECT protocol.
  Verdicts: 6 APPROVE (W0, W3, W4, W5, W6, W7), 2 REJECT.
- **Rework phase**: RV-W1's two blocking defects fixed (RW-A) + every
  reviewer nit closed (RW-B, RW-C) → re-review (RV-W1-R2, RV-R2):
  both APPROVE. Final comment-precision residuals (3 lines) applied by the
  orchestrator.
- **Commit hygiene**: the first commit sequence accidentally landed the
  source/app.manifest deletion (D-6 scope) inside the supply-chain commit;
  nothing had been pushed, so the sequence was re-committed with correct
  file→cluster assignment before review round two.

## What landed

| ID | Fix | Cluster / commit |
|---|---|---|
| D-1 (R24-5) | deprecated CURLINFO fix (the sizing build's only warning) + `-Wall -Wextra` on every project target (lwf_core, app, tests, benches, lwf_proto, vad-selftest; GNU/Clang only, deps untouched) | CL-W1 5431fef + CL-W0 9086f03 |
| D-6 (R24-8) | source/app.manifest → app.manifest.in, assembly version templated from project(VERSION) | CL-W0 9086f03 |
| D-7 (R26-1) | sha256 manifest for all 8 fetch_deps artifacts (hashes computed from real downloads), cache re-verification + self-heal, .part verified before promote, unpinned names refused pre-touch | CL-W2 03ae7ea |
| D-8 (R27-9) | `FROM python@sha256:d53230ba…849cf` (multi-arch OCI index, resolved via registry API 2026-12-21, re-resolve procedure recorded) | CL-W2 03ae7ea |
| D-11 (R15-6) | interrupted-download resume (.part offset → CURLOPT_RESUME_FROM_LARGE + append, 206 re-based to absolute totals) + statvfs disk preflight (strict free > remaining, 64 MiB floor for unknown sizes) + during-transfer re-check | CL-W1 5431fef |
| N-1 | evdev cumulative device-open bound (256/session, already-open devices exempt, replug-safe) | CL-W3 e7311c8 |
| N-2 | StatsStore non-object-root corrupt contract pinned (array/string/number/null → quarantine, generation 0, fresh rewrite) | CL-W5 042f38d |
| N-3 | OpenRouter provider behavior-pinned (26 cases / 232 assertions: chat template, 30s timeout, finish_reason, cancelable Post, Get seam, error taxonomy, redaction) | CL-W6 e3c07ca |
| N-4 | $XDG_RUNTIME_DIR validated at both derive sites (SingleInstance parity: absolute + ::stat + S_ISDIR + euid) | CL-W4 19d0a39 |
| N-5 | Quit performs the Stop-equivalent teardown (running_ false, queue closed, capture stopped before sink detach) and Start-after-Quit restarts; destructor-safe join | CL-W7 87f099c |
| D-5 | resolved-as-kept: transforms.json is genuinely used (TransformManager, installer seed, tests) — no change | ledger-only |

Reviewer catches fixed in the rework (26a0e4c):
- **RV-W1 blocking 1**: the disk preflight compared free space against the
  full artifact size, refusing a completable resume after an ENOSPC
  interruption; now measures the .part first and requires free >
  remaining only.
- **RV-W1 blocking 2**: on libcurl ≥ 7.75 a resume-at-EOF 416 arrives as
  CURLE_OK + http 416, so a complete .part was truncated and fully
  re-downloaded; 416-on-resume now routes to the sha256 gate (verified on
  libcurl 8.14.1 with a loopback probe; fresh 416 stays a failure).
- Nits across all clusters: fetch_deps refusal ordering + wording +
  .ps1 dead-code throws; FakeAudioCapture store ordering (release/acquire);
  evdev degradation + replug-reuse wording; XDG evaluation-order parity;
  stats comment accuracy; bounded OpenRouter busy-probe; RELEASE.md
  version-consumer bullet.

## Re-affirmed waivers (not fixed, with current reasons)
D-2 miniaudio RT-thread refactor (architectural; needs a dedicated RT/TSan
harness), D-3 gRPC remote provider wiring (product decision, offline-first),
D-4 full GUI API re-port (KINK-10; LWF_GUI gate), D-9 source-as-text tests
(intentional convention), D-10 NFS flock (no NFS test surface), D-12
WinHTTP session reuse (no MSVC toolchain to verify a change here).

## Verification bar (local, at every phase)
- Sizing/`build-warn` builds (CMAKE_CXX_FLAGS + project-wide flags):
  0 warnings tree-wide.
- `scripts/light-gates.sh`: ALL GREEN (G1 0-warning build, G2 ctest, G4
  hygiene, privacy, smoke banner, headless daemon start/SIGHUP/SIGTERM
  exit 0) — run twice across the wave.
- Suite: 540 cases (481 pre-wave + 53 wave + 6 rework), green 5
  consecutive runs across the two phases.
- Reviewer agents independently compiled and ran touched TUs out-of-tree
  (incl. a full-suite TSan run at W7 and a W6 TSan run — zero reports).

## Honest limits / residuals
- Fetch's curl-side wiring (setopt/perform → PlanResumeRecovery inputs)
  has no offline test surface (Fetch pins https; no CA to trust a loopback
  cert); the shapes the wiring feeds were verified empirically with a
  loopback probe and pinned at the helper level.
- The defensive non-206/416-success restart can cost one safe re-download
  in an exotic corner (resume-at-EOF against a range-ignoring server on
  8.14.1); correctness never depends on it (sha256 gate is the only
  acceptance authority).
- 4 pre-existing test_tui_model cases fail in unoptimized (-O0) builds and
  pass in Release — pre-existing build-type sensitivity, noted for a
  future look; CI builds Release. **CLOSED by wave 4** (FR-1, d0b4586):
  root cause was a `const char*` pointer comparison between cross-TU
  literals in BuildGroups (Release-masked literal pooling) — now a
  strcmp content compare; see docs/agent-ops/20261221-final-residuals/.
- fetch_deps.ps1 still fetches grpc from the tag URL (hash-pinned) while
  .sh uses the R26-1 commit archive — documented divergence; alignment
  needs a windows CI run. **CLOSED by wave 4** (FR-2, f6a2fa3): the ps1
  now fetches the same commit archive/hash as the .sh (and the
  hardcoded `grpc-1.71.0/` extraction dir that the alignment exposed was
  fixed too); the windows CI run exists and verifies on push.
