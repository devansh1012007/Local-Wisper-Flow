# Issue #43 fix — wave 3 review record (2026-12-26)

Coder -> senior reviewer APPROVE (P2: first-vs-longest marker asymmetry -> fixed in 0ede22d).
Inline/repeated/glued square markers stripped anywhere with whitespace collapse + punctuation
reattachment; whole-marker runs count as only-hallucination; existing behavior byte-identical
for non-marker paths; parentheticals and "..." never inline-stripped (dictatable).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 648 cases / 13,804 assertions (baseline 646/13,739).
Residual (accepted, documented): a user literally dictating a known marker token loses it.
