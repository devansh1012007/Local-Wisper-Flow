# Issue #27 fix — wave 2 review record (2026-12-26)

Coder (tests-first, red reproduced) -> senior reviewer APPROVE (P2-only: boundary race
documented as follow-up; cue is log-only in production sinks) -> P2 fixer extended the
busy-cue to Toggle/CommandMode (same bug class) + PasteLast deliberately unmarked
(delayed paste re-injects the freshest text) + 3 new tests -> orchestrator re-read the
delta and verified.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 623 cases / 13,670 assertions (baseline 616/13,613 on branch point 9e759dd).
