# Issue #38 fix — final wave review record (2026-12-26)

Coder -> senior reviewer APPROVE (P2s: budget-exhausted-mid-backoff edge documented;
Windows TU G3-verified only). Retryable categories verified (Network + 429/5xx only;
4xx/Timeout/cancel never); budget math verified; BeginUtterance default no-op safe;
Cancelled-through-wrapper preserved; merge-order flag vs PR #144 (Linux wiring) recorded.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 829 cases / 15,122 assertions (baseline 808/15,059).
G3: all 7 Windows TUs clean.
