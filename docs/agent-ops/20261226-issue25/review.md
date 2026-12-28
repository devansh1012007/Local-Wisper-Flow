# Issue #25 fix — wave 2 review record (2026-12-26)

Coder (tests-first red) + continuation agent (agent timed out mid-fix; continuation
completed + boundary-verified the split) -> senior reviewer APPROVE (P2-1: min-hold gate
widened by tail -> fixed by a284a3a clamp to release-point samples + red test 4d3aef0;
P2-2: second press inside tail window consumed by ongoing session -> documented in schema
comment) -> orchestrator re-read the delta.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 623 cases / 13,673 assertions (baseline 616/13,613).
Limitation: MiniaudioCapture::Stop reordering is FULL-build only (not compiled locally).
