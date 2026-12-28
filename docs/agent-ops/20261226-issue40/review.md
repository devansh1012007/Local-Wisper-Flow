# Issue #40 fix — wave 3 review record (2026-12-26)

Coder -> senior reviewer APPROVE (P2: consent wording tension when opted out -> applied in
4f25ee4; cap-constant duplication -> vendor caps named in comment + test pin, applied in
e94f05d) -> gui verify green (20/20 themes). Privacy-critical check: all three providers'
keyterm sites route through the seam; opt-out => nothing but audio leaves; no dictionary
content logged anywhere in the diff.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 653 cases / 13,809 assertions (baseline 646/13,739).
Limitations: MainWindow.cpp text edits unverifiable by compilation (KINK-10); opt-out read
at provider construction (restart to apply, like vendor switch).
