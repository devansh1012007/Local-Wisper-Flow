# Final residuals wave (Wave 4) — Operation Plan (2026-12-21)

## Context

Waves 1–3 closed the 2026-12-21 repo-wide review: ~110 findings fixed across
13 + 7 fixer clusters, 22 reviewer verdicts (all APPROVE after rework), CI
green at `5890aff`. The wave-3 SUMMARY listed two concrete, fixable
residuals. This wave closes both and ends the burndown.

## Residuals → fixer clusters

### FR-1 — test_tui_model fails in unoptimized (-O0) builds (4 cases)

**Reproduced locally** (Debug + -O0, ninja, 540-case suite): 535 pass / 4
fail, all in `tests/test_tui_model.cpp`:

- `navigation moves the cursor and stays in range` — line 71
  `REQUIRE(groups > 1)` fails: the model sees exactly ONE group
  ("Advanced").
- `mark saved: success paths name what actually happened (FR-16/UP-N12)` —
  line 253: `CommitEditor()` returns "invalid value for schema_version".
- `mark saved: a failed save keeps the unsaved flag and says so (UP-N12)` —
  line 314, same error.
- `quit with unsaved changes asks first, then goes through (FR-17)` — line
  338, same error.

**Root cause (orchestrator, standalone repro `repro-o0.cpp`)**:
`SettingsMenuModel::BuildGroups()` (src/ui/tui/SettingsMenuModel.cpp:107)
compares `schema[i].key == key` where BOTH sides are `const char*` — a
POINTER comparison between string literals defined in two different
translation units (SettingsStore.cpp `BuildSchema()` vs SettingsMenuModel.cpp
`kGroupSpecs`). Release builds pass only by accident: GCC emits literals
into mergeable `.rodata.str1.1` sections and the linker pools identical
literals across TUs, so the pointers coincide. At -O0 the literals are not
pooled, no group key ever matches a schema entry, `claimed[]` stays false,
every key falls into the catch-all "Advanced" group, and the editor opens
on `schema_version` (Int) where `"ctrl+shift+d"` throws → "invalid value".
A Debug TUI build would show a flat Advanced-only menu to real users — this
is a genuine latent bug, not a test artifact.

Sibling audit done (no other instance): SettingsMenuModel.cpp lines 53
(`std::string == literal`), 141 and 235 (`const char* == std::string`) all
resolve to content comparison via std::string overloads. The only pointer
comparison is line 107.

**Fix (CL-FR1)**: replace line 107 with a content comparison
(`std::strcmp(schema[i].key, key) == 0`, include `<cstring>`), plus the
comment explaining why pointer comparison is wrong (it only works when the
linker pools identical literals). Verify: rebuild the -O0 tree → 540/540
green; Release build → still 540/540; light-gates ALL GREEN.

**Reviewer (RV-FR1)**: original residual as checklist; confirm the
comparison is content-based, no other `const char* == const char*` key
compares exist tree-wide (`rg` sweep), -O0 suite green.

### FR-2 — fetch_deps.ps1 fetches grpc from the tag URL; .sh uses the commit archive

**State**: `scripts/fetch_deps.sh` fetches
`https://github.com/grpc/grpc/archive/4e9357bca1408596663a218c0c608a4c0560a867.tar.gz`
(hash `f82a9a85bb28ebb552c3418efcdb2cc5e85850e3e8c4883303debe08348d3d55`,
from the R26-1 verified-atomic-dep-fetches work). `scripts/fetch_deps.ps1`
still fetches `archive/refs/tags/v1.71.0.tar.gz` (hash `0d631419e5…363f91`).
Both are hash-pinned and self-consistent, but the two scripts download
DIFFERENT bytes for the same release (tag archive top-level dir
`grpc-1.71.0/` vs commit archive `grpc-<sha>/`), and the divergence note in
both files says alignment "needs a windows CI run" — which now exists: the
CI windows-2022 job runs `pwsh scripts/fetch_deps.ps1` on every push
(ci.yml:298), and release.yml does too (release.yml:69).

**Fix (CL-FR2)**: point `$grpcUrl` in fetch_deps.ps1 at the SAME commit
archive URL the .sh uses (same GRPC_COMMIT 4e9357bca1408596663a218c0c608a4c0560a867),
verify the commit archive's sha256 by actually downloading it once (same
convention as CL-W2's "hashes computed from real downloads") and set the
ps1 manifest entry to the verified hash (expected f82a9a85…, matching the
.sh manifest). Update the divergence NOTE comments in BOTH scripts to
state the single shared source. Check the ps1 extraction path handles the
`grpc-<sha>/` top-level dir the same way the .sh's `-full.tar.gz` dance
does. Keep the cache filename `grpc-v1.71.0.tar.gz` (both scripts already
name the cache entry by tag).

**Reviewer (RV-FR2)**: confirm both scripts reference the identical URL +
hash, comments no longer claim a divergence, ps1 extraction logic matches
the commit-archive layout, and note that CI windows leg is the runtime
verification.

## Contracts

- File-disjoint clusters: CL-FR1 touches src/ui/tui/SettingsMenuModel.cpp
  only; CL-FR2 touches scripts/fetch_deps.ps1 + scripts/fetch_deps.sh
  (comment block) only. Orchestrator commits each cluster separately, runs
  the -O0 suite (FR-1 gate) and light-gates between phases, pushes once
  after the reviewer wave so CI verifies both fixes in one run.
- Reviewer verdicts: APPROVE / REJECT with blocking findings; rework loop
  until APPROVE, same protocol as waves 1–3.
- Closure: this file's SUMMARY section + the wave-3 SUMMARY "Honest limits"
  bullet edits + a PROGRESS.md ledger row.

## Deliberately NOT reopened (re-affirmed waivers, from PLAN.md 9023d3f)

D-2 miniaudio RT-thread refactor (architectural; dedicated RT/TSan harness),
D-3 gRPC remote provider wiring (product decision, offline-first), D-4 full
GUI API re-port (KINK-10; LWF_GUI gate), D-9 source-as-text tests
(intentional convention — the test_history_page -O0 "failure" seen from a
wrong CWD is this convention, not a defect; ctest sets the source dir),
D-10 NFS flock (no NFS test surface), D-12 WinHTTP session reuse (no MSVC
toolchain locally; CI covers it).
