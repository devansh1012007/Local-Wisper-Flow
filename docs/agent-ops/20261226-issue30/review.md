# Issue #30 fix — wave 2 review record (2026-12-26)

Coder (3 commits, doctor rows + setup FAIL lines tests) -> senior reviewer APPROVE
(P2-1: misleading Doctor.h comment about light builds -> fixed in c546dbd; P2-2:
device_name_ staleness across #26's Reinitialize -> handled at merge time by the
orchestrator; P2-4: rows.size()==16 hardcode = intentional pin).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 621 cases / 13,669 assertions (baseline 616/13,613).
Limitations: FULL-build glue (Mains step 4, EnumerateCaptureDevices, MiniaudioCapture
DeviceName) syntax-checked against the pinned miniaudio 0.11.25 header; runtime
verification on CI full leg; light-build doctor smoke run unchanged.
