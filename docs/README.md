# Docs index

What lives under `docs/`, and what to trust. Swept 2026-11-10 (T16,
`ops/ui-redesign-v2`); re-swept for the Ubuntu production line (the
UBUNTU_* docs, `RELEASE.md` and the root `CHANGELOG.md` pointer are now
indexed).

## Current — keep accurate when the code changes

| File | What it is |
|---|---|
| `design/DESIGN.md` | **Hairline design specification — the source of truth for the UI identity** (Graphite/Paper palettes, type scale, metrics, contrast policy). Signed off 2026-11-09. |
| `ARCHITECTURE.md` | Module map and the fixed pipeline (core / os / ui+tui / cli / stt / llm / audio / vad), build variants, CI legs and the release artifact. |
| `STT_CLOUD.md` | Cloud STT stack S0-S8: consent gate, providers, vendor contracts, the S5 in-app surface. |
| `RELEASE.md` | The release process: version source, pre-tag gates, what `release.yml` publishes today (the Ubuntu `.deb` + `SHA256SUMS.txt`) and the parked Windows packaging sequence (KINK-10). The root `RELEASE.md` is the short pointer to it. |
| `UBUNTU_DECISIONS.md` | The agreed Linux-port decisions (D1-D7) and the deferred/non-goal list, with the `.deb` resolution. |
| `UBUNTU_DEPS.md` | Ubuntu 24.04 dependency recipe (apt list, ONNX/silero pins), session behavior, the full-build steps and the `.deb` packaging layout (P2-8). |
| `UBUNTU_PROD_SPEC.md` | The owner-drafted Ubuntu 24.04 production & polish spec (dated point-in-time record, 2026-11-29). |
| `UBUNTU_PROD_PLAN.md` | The execution plan for the spec: verified baseline, work lanes, gates, sub-agent assignments (point-in-time record). |
| `UBUNTU_TEST_MATRIX.md` | The Ubuntu human test matrix (T01-T14) with per-row evidence links. |
| `MANUAL_TEST_WINDOWS.md` | Real-hardware manual checklists (A / C / D / E / F / S / R / R2 / MIC / OR / **V2** sections). Section V2 consolidates the ui-redesign-v2 checks and owed items. |
| `UI_AUDIT.md` | The D0 audit baseline, defect register D1-D14, and the dated status updates (§5.1 R1, §7 Ph2, §8 Hairline). |
| `BENCHMARKS.md` | `lwf-bench` / `lwf-cloud-bench` numbers and how to read them. |
| `QUESTIONS.md` | Open questions for Devansh, including the G3 (zig) ledger. |
| `PROGRESS.md` | Append-only task ledger — one row per task with gates run. New work records itself here. |

## Historical — do not edit, do not use for new work

| Path | What it is |
|---|---|
| `design/mockup.html` | Pre-Hairline mockup ("Ivory and Brass" phase). Superseded by `DESIGN.md`; carries a legacy banner under the title. |
| `STUDIO_PLAN.md` | The 2026-11-07 studio-pages plan (F0). Visual system superseded by Hairline; banner at the top. |
| `STUDIO_CHECKLIST.md` | The F9 sweep checklist for the studio visual system. Superseded; banner at the top. |
| `plans/` | Dated plan documents. The three `2026-11-08-full-ui-redesign*` files carry SUPERSEDED banners (the v2 plan lives outside the repo: `C:\Users\devan\.opencode\plan\ui-redesign-v2-draft.md`); the remaining files are completed feature plans kept for reference. |
| `agent-ops/` | Point-in-time multi-agent operation records (briefs, reports, gates, screenshots, capture scripts). Never rewritten. |

## Absent on purpose

This repo has no `adr/`, `runbooks/`, `operations.md` or `tech-debt.md`;
the changelog is the root [`CHANGELOG.md`](../CHANGELOG.md) (there is no
`docs/changelog.md`). Design decisions are recorded in `DESIGN.md` (incl.
§12 open decisions), agent working rules and ops knowledge in `AGENTS.md`,
per-task history in `PROGRESS.md`, and the gate ledger in `QUESTIONS.md`.
Create such directories/files only if a future task explicitly calls for them.
