# Issue #33 fix — wave 2 review record (2026-12-26)

Coder agent -> senior reviewer APPROVE (P2: arm the window before capture start ->
applied in c2f5bd1; P2: masked-chunk bookkeeping comment -> applied) -> orchestrator
re-read the delta. R21-1 regression sizes updated (justified: trim arithmetic).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 623 cases / 13,651 assertions (baseline 616/13,613).
Limitation: the mask is time-based; a smeared beep tail can survive (~ms); echo
cancellation out of scope.
