# Issue #22 fix — wave 2 review record (2026-12-26)

Coder (10 tests, red/green verified incl. the required 160-frame case) -> senior reviewer
APPROVE (P2: kVadAmplitudeFloor duplicate vs #32 — deduped at merge time; P3: comment
arithmetic -> fixed in 201cf26). Shared SpeechWindowRatio() helper prevents call-site drift.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 626 cases / 13,655 assertions (baseline 616/13,613).
