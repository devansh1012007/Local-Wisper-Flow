# Post-fix review wave (Wave 5) — Plan (2026-12-21)

## Context
Wave 4 (`docs/agent-ops/20261221-final-residuals/`) closed the two
for-the-record residuals (FR-1 `BuildGroups` strcmp fix, FR-2
`fetch_deps.ps1` commit-archive alignment), both reviewer-approved,
CI green at `33c377d`. This wave is the post-fix sweep the operation
called for: a fresh file-disjoint 12-agent review for remaining nits
and UX improvements, then triage, fix clusters, and reviewer
verification until clean.

## Phase 1 — review (12 parallel read-only agents)
| Agent | Scope |
|---|---|
| W01 | src/core engine + FSM + hotkey + streaming + tone/overlay |
| W02 | src/core settings and data stores |
| W03 | src/core text pipeline + services + utils |
| W04 | src/os Linux platform layer |
| W05 | src/os Windows layer + src/ui ImGui pages (LWF_GUI) |
| W06 | src/ui/tui ncurses settings TUI (+ UX) |
| W07 | src/stt local whisper + cloud providers |
| W08 | src/cli + main.cpp + llm/audio/vad (CLI UX focus) |
| W09 | tests/ (quality, gaps, fresh build + live ctest) |
| W10 | scripts/ + CMake + workflows + packaging |
| W11 | user-facing docs vs code accuracy |
| W12 | end-to-end UX walkthrough (isolated HOME, live CLI) |

Protocol: reports to `reports/WXX-*.md`. Exclusions: waived D-2/3/4/9/
10/12, all DONE ledger rows, waves 1-4 knowns. Severity P0-P3;
categories bug/edge/ux/nit/doc/build.

## Phase 2 — triage + fix clusters
Orchestrator merges findings, drops duplicates/waivers, groups into
file-disjoint clusters, runs parallel fixer agents; `scripts/
light-gates.sh` ALL GREEN before every push; commits authored as
`devansh1012007`.

## Phase 3 — reviewer verification
5-10 reviewer agents on the landed fixes; APPROVE/REJECT protocol;
rework loop until every cluster APPROVES.

## Phase 4 — landing
Push per cluster, CI green, sync `linux/ubuntu-24.04-prod`, PR to
`main`, PROGRESS ledger row, progress report + git bundle saved to
`/home/z/my-project/download/`.
