# Post-fix review wave (Wave 6) — Operation Summary (2026-12-21)

## Pipeline
- **Trigger**: the post-fix review the operation called for after wave 4
  ("use 5-10 sub-agents after fixes for review and finding more nits and
  ux improvements").
- **Review phase**: 12 parallel read-only agents, file-disjoint by module
  and concern (W01 core-engine, W02 core-stores, W03 core-services, W04
  os-linux, W05 windows+imgui, W06 tui, W07 stt, W08 cli/ux, W09 tests,
  W10 build/ci, W11 docs, W12 end-to-end UX walkthrough with live CLI
  runs). 105 findings: 1 P0, 6 P1, ~28 P2, ~70 P3. Reports in `reports/`;
  triage decisions in `TRIAGE.md`.
- **Fix waves A + B**: 10 parallel fixer clusters on file-disjoint scopes
  (A: FA report/CLI P0, FI docs, FB engine wiring, FC stores, FD os-linux,
  FE tui, FH main/CMake; B: FF windows, FG stt, FJ ci/scripts, FD2 X11
  trap-guard, FT tests). Three wave-B fixers (FG/FD2/FT) hit their context
  limits after completing code + tests but before writing reports — the
  orchestrator verified the integrated tree and wrote their records from
  the diffs (`fixes/FG.md`, `FD2.md`, `FT.md`).
- **Review phases**: 7 parallel reviewers for wave A (RV-FA/FI/FB/FH/FC/
  FD/FE) and 5 for wave B (RV-FF/FG/FJ/FD2/FT) — **12/12 APPROVE**, zero
  blocking findings, ~35 non-blocking nits triaged in two rework commits.

## The P0
`report` destroyed the user's history and neutered its own redaction:
`HistoryStore`'s ctor compacted unconditionally, so the report's read-only
construction with `max_entries=0, max_age_days=0` erased every entry
(cutoff = now) and rewrote history.jsonl empty — and the emptied in-memory
list made the FR-14 redaction phrase collection dead. Fixed at both layers
(enabled-gated compaction: a disabled store is read-only; degenerate
retention args mean unlimited, never wipe), live-reproduced by fixer AND
reviewer (byte-identical history after two reports, transcripts
`[redacted]`).

## What landed (highlights)
| Cluster | Fixes |
|---|---|
| FA | P0 report wipe + dead redaction; real data-dir mode checks; quarantine-aware status/doctor; honest autostart exit codes; `report --out=`/`model install --yes` parsers; E-code decode; 23 regression cases |
| FI | docs match code truth: .deb-only releases (Windows parked), phantom gnani_smoke/sample.wav refs removed, env-only key storage, post-port architecture, gate descriptions |
| FB/FH | cancel reaches a busy engine (post-transcribe AND mid-command-LLM checkpoints + LocalProviderStack::RequestCancel); command_timeout_ms / dictionary_fuzzy / debug_log_transcripts / quiet_speech_boost live end-to-end; hallucination filter rewired (WhisperText now core); min_hold_ms enforced on capturing release; tone feedback + mic_device wired (TonePlayer compile defect + volume race fixed); daemon degrades on capture-init failure instead of the 2s restart loop; TUI TERM gate; llama+grpc fetch pins |
| FC | PersonalDictionary self-containing pair can no longer hang the engine (load rejection + pass cap); corrupt dictionary/snippets quarantine like siblings; .bak refreshed per save; v2 shape loads; one shared word-boundary rule |
| FD + FD2 | stale focused-window XID no longer kills the daemon (Xvfb-verified, both sides); XKB CapsLock/group-aware typed injection with clipboard fallback; shared serialized X11 trap guard (RV-FD N1/N2/N3) |
| FE | overlay F10 dirty-confirm; 80-column row layout; full-consumption parsing; capped drafts; honest reload; SIGINT/SIGTERM terminal restore; Windows-only keys hidden from the Linux TUI |
| FF | CF_UNICODETEXT null termination; tray balloon/readd after explorer restart; 200-after-Range resume defense; full clipboard-format snapshots (refuses instead of destroying images); paste-chord vocabulary; per-monitor overlay; 17 findings, dead injector deleted |
| FG | in-flight cloud POSTs cancellable (R19-2 token seam, all 3 providers); CRLF key validation parity; attempt stats to the Log sink; per-utterance cloud latch (README's fallback promise now true in code) |
| FJ | ps1 tar-integrity cache gate (the RV-FR2 residual); .deb libcurl build dep; CI concurrency + timeouts; full-log G1 gate; real -O1 TSan; prerelease handling; SOURCE_DATE_EPOCH; pinned model URLs |
| FT | suite-wide pid-scoped fixtures (concurrent runs proven collision-free); per-key TUI group pins (would have caught FR-1 at -O0); .sh/.ps1 manifest cross-check (FR-2 drift class now offline-detectable) |

## Verification bar
- Integrated tree at every phase: 0-warning build, full ctest, and
  `scripts/light-gates.sh` ALL GREEN — suite grew **540 → 603 cases
  (13,558 assertions)**, green in Release.
- Live evidence: the P0 repro, X11 fixes on a real Xvfb server (fixer AND
  reviewer, both sides of the commit), CLI/UX walkthroughs with isolated
  homes, scratch harnesses for every pure seam.
- 12/12 reviewer APPROVE (original findings as checklists, APPROVE/REJECT
  protocol); rework commits closed every actionable nit; the rest are
  recorded waivers in the fix/review files.

## Honest limits / waivers (recorded)
- No CI leg compiles the Windows app/UI TUs at HEAD (MSVC leg builds
  lwf_tests only) — FF is verified by reading + scratch harnesses until
  the KINK-10 GUI revival adds an LWF_GUI=ON compile.
- FG's SafeSingleLine triplication, name-hiding latents, per-clip thread
  spawn; FD2's OOM-only push_back leak; FF's empty-clipboard-keeps-text
  shape and type-based refusal misses; FT's /tmp litter and the two
  cosmetic comment imprecisions — all P3/nano, waived with reasons in the
  review files.
- The wave-B manifest for fetch_build_deps.ps1 remains unpinned (hashes
  cannot be computed offline; fabricating them violates the repo rule) —
  tar-integrity gates landed instead; documented follow-up.

## State after this wave
All 105 findings are fixed or waived with recorded reasons; the two
for-the-record nits from wave 4 are closed (FR-1/FR-2 confirmed by live
reviewers); the ps1 Test-Path residual is closed (FJ). 603 cases green,
light-gates ALL GREEN, every cluster reviewer-approved.
