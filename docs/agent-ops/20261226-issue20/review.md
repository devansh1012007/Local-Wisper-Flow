# Issue #20 fix — wave 1 review record (2026-12-26)

Coders: initial agent + continuation agent; reviewer; fixer; re-reviewer.

Reviewer verdict: APPROVE AFTER P1 FIXES (silent never-cloud after mid-run re-grant when the
cloud instance was not constructed at startup — UI claim inaccurate).
P1 applied in d3b3e10 (restart banner only on consent GRANT; provider combo skips flag for
"local"; SttRouter.h comment typo fixed). Re-review verdict: fixes correctly applied,
no new findings.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 616 cases / 13,613 assertions (baseline 605/13,567; +11 cases / +46 assertions).

Honest limits: Windows main.cpp wiring unverifiable locally (windows-2022 CI leg);
a mid-run switch to a DIFFERENT cloud vendor stays local until restart (cloud client built
once at startup — documented in code/UI/tests).
