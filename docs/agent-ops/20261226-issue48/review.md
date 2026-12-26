# Issue #48 fix — wave 4 review record (2026-12-26)

Coder -> senior reviewer APPROVE with one MERGE-TIME P1 flag (not an in-branch defect):
wt47's rolling capture (merged after this branch) invalidates the "device stopped at
BeginCapture" premise for the mic switch — the orchestrator must re-site the switch
before BeginRolling/rolling teardown when merging #47+#48 together.
In-branch verification: hot-switch path mutex-guarded + pinned; CaptureDevices seam
resource-safe; TUI picker pinned (7 cases); web GUI meter only from real host events.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 703 cases / 14,164 assertions (baseline 690/14,078; +13/+86) + gui verify.
