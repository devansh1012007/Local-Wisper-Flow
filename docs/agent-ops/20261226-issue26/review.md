# Issue #26 fix — wave 1 review record (2026-12-26)

Coders: three commits (engine seam, MiniaudioCapture reinit, Windows degrade) + verification
agent (docs row) + review-fix agent (comment accuracy). Reviewer APPROVE with P1
comment-accuracy finding (NullAudioCapture comments claimed per-press E-10 + Reinitialize
recovery that the null capture never performs) — applied in 79e1392/f6f95c2 (comments/wording
only). Re-review: correctly applied, no new findings.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 609 cases / 13,609 assertions (baseline 605/13,567; +4 cases / +42 assertions).

Honest limits: MiniaudioCapture.cpp/.h and the _WIN32 block are not compiled in this sandbox
(light build); verified by line-by-line mirror-reading + the CI full leg and windows-2022 leg.
Linux startup-missing-mic path keeps the pre-existing W08-2 restart design (documented).
