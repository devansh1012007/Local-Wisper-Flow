# FT fix record — test-suite hardening (wave B, 2026-12-21)

> Orchestrator note: the FT fixer agent completed the code but hit its
> context deadline before writing this report; this record is the
> orchestrator's summary from the landed diff. Deep verification is the
> reviewer wave's job (RV-FT).

Scope: the fixture pid-scoping sweep across the existing test files, group
membership pins in `tests/test_tui_model.cpp`, new
`tests/test_fix_ft.cpp` (registered by FJ in CMakeLists).

| Finding | Fix (from the diff) |
|---|---|
| W09-3 (P2, reproduced 3/6 concurrent runs failing) | fixture paths pid-scoped across the suite: apppaths_test, test_cli_autostart, test_atomicfile, test_crash, test_dictionary, test_env.h (shared helper), test_history, test_history_page, test_model_command, test_privacy, test_report_redaction, test_resilience, test_settings, test_statsstore, test_transformstore — every fixed /tmp or home-dir path the sweep touched is pid-scoped (RV-FT found one in-scope straggler, test_dictionary.cpp:29, closed in the rework; test_fix_fb/test_fix_fg pid-scoped in the same rework; test_log.cpp was also in the sweep) |
| W09-1 (P2) no per-key group membership pins | test_tui_model.cpp extended (+91 lines): per-key group membership for a representative schema slice, catch-all Advanced fallback, schema_version handling, and the platform-hiding behavior (windows-only keys absent from groups but present in schema) |
| W09-2 (P2) hand-duplicated .sh/.ps1 pin manifests | new tests/test_fix_ft.cpp parses BOTH fetch_deps scripts as text (D-9 source-as-text convention, LWF_SOURCE_DIR) and pins: the grpc/llama scalars + default URLs (substituted), and the full name->sha256 manifest sets — an entry may not exist in only one script, every shared entry must match exactly (the FR-2 drift class is now offline-detectable) |
| W09-4 (P3) duplicate orphan-wired pairs | no deletions landed (the near-duplicate pairs carry diverged content; renames are churn per triage) — waived with reason; the reviewer wave double-checks |

Integration evidence: 603 cases / 13,558 assertions green (Release,
orchestrator run), light-gates ALL GREEN.
