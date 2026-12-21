# Final residuals wave (Wave 4) — Operation Summary (2026-12-21)

## Pipeline
- **Scope**: the two fixable residuals the wave-3 SUMMARY left open — R-1
  (4 `test_tui_model` cases failing in unoptimized builds) and R-2
  (`fetch_deps.ps1` grpc tag-vs-commit archive divergence). Plan:
  `PLAN.md` (commit 66e6692), with both root causes established by the
  orchestrator before the fixers ran.
- **Fix phase**: 2 parallel fixer agents on file-disjoint clusters
  (CL-FR1: src/ui/tui/SettingsMenuModel.cpp only; CL-FR2: the two
  fetch_deps scripts only).
- **Review phase**: 2 parallel reviewer agents (RV-FR1, RV-FR2), original
  residual as checklist, APPROVE/REJECT protocol. Verdicts: both APPROVE,
  zero blocking findings, no rework needed.

## What landed

| ID | Fix | Commit |
|---|---|---|
| R-1 / FR-1 | `BuildGroups()` compared `schema[i].key == key` — a `const char*` POINTER comparison between literals from two translation units. Release passed only because GNU ld pools identical literals (`.rodata.str1.1` merging); at -O0 nothing matched, every key fell into the catch-all "Advanced" group, the editor opened on `schema_version` (Int) and `CommitEditor("ctrl+shift+d")` threw → 4 test failures and a broken Debug TUI menu. Now `std::strcmp` content comparison (d0b4586) | CL-FR1 d0b4586 |
| R-2 / FR-2 | `fetch_deps.ps1` now fetches grpc from the SAME R26-1 commit archive as `.sh` (`4e9357bca1408596663a218c0c608a4c0560a867`), pins the SAME hash (`f82a9a85…d3d55`, verified by real download of both archives — old tag pin `0d631419…` also re-verified real), tag only names the cache entry, GRPC_URL override kept. The alignment exposed a second latent bug: the ps1 HARDCODED the `grpc-1.71.0/` top-level dir, which under the commit archive would have produced a phantom empty dir and a `-full.tar.gz` bundle with ZERO grpc source (silently persisted by the existence-only cache check). The top-level dir is now derived from the tar listing — the ps1's own DEPS-loop idiom, layout-agnostic (f6a2fa3) | CL-FR2 f6a2fa3 |

## Verification bar
- Orchestrator + CL-FR1: Debug/-O0 ctest 540/540 AND Release ctest 540/540
  (both agents ran fresh trees independently).
- `scripts/light-gates.sh`: ALL GREEN (G1 0-warning build, G2 ctest,
  G4 hygiene, privacy, smoke banner, headless daemon
  start/SIGHUP/SIGTERM exit 0) with both fixes in tree.
- RV-FR1: independent -O0 + Release trees, 540/540 both; `-Wall -Wextra`
  confirmed on the target in both build.ninja files, zero warnings; tree
  sweep confirms line 107 was the only `const char* == const char*` key
  comparison; safety argument recorded (pooled literals merge BY CONTENT,
  so strcmp can never lose a match the pointer compare had).
- RV-FR2: hash verified by download and exact string-compared across BOTH
  manifests; PowerShell expandable-string/hashtable/extraction semantics
  manually verified (pwsh unavailable in the sandbox) against the ps1's
  own proven DEPS-loop idiom; tar listing of the pinned bytes confirmed
  (`grpc-4e93…/` first line); end-to-end bundle walk confirms the old
  hardcode would have silently produced the zero-grpc bundle and the fix
  eliminates it; `.sh` diff comment-only, `bash -n` clean, CRLF/LF intact
  on both scripts.

## Honest limits / residuals for the record
- The ps1 still honors a pre-existing `-full.tar.gz` cache entry on
  `Test-Path` alone (the `.sh` runs a `tar -tzf` integrity check on its
  equivalent) — provenance hygiene, not correctness; CI cache keys include
  `hashFiles('scripts/fetch_deps.ps1')` so CI self-invalidates. Future
  residual row candidate (RV-FR2 nit).
- The `-full.tar.gz` INTERNAL layouts differ per platform (`.sh` tars at
  archive root, ps1 tars under a `grpc-<sha>/` prefix) — pre-existing,
  unchanged by this wave; downstream FetchContent handles both (RV-FR2
  checked). Out of scope here.
- pwsh is not installed in the sandbox: the ps1 was syntax-reviewed
  manually (expandable-string rules, brace balance, idiom parity) and NOT
  executed; the windows CI legs (ci.yml:298, release.yml:69) are the
  runtime verification and run on the push of these commits.
- Source-as-text tests (D-9, e.g. test_history_page) need ctest's
  WORKING_DIRECTORY; running the test binary directly from a build dir
  shows a CWD artifact failure, not a defect (re-affirmed).

## State after this wave
Every fixable finding from the 2026-12-21 review is fixed or explicitly
waived with a recorded reason (D-2/3/4/9/10/12 re-affirmed, PLAN.md
9023d3f). The two open residuals are closed; the burndown is complete.
