# Issue #29 fix — wave 1 review record (2026-12-26)

Coders: MicPreview component + wiring + docs; reviewer APPROVE AFTER P1 FIXES (per-frame
retry of a failing preview ctor at ~60 Hz — log spam + device hammering); fixer applied
c0de971 (once-per-step-entry sentinel) + P2 polish (threading contract line, NaN guard +
test pin, D8-4 wording); re-review: correctly applied, no new findings.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 611 cases / 13,598 assertions (baseline 605/13,571; +6 cases / +27 assertions).

Honest limits: src/ui/MainWindow.{h,cpp} wiring is in the frozen WIN32 tree (KINK-10) —
unverified by compilation locally; pinned by the D8-4 manual row + a throwaway probe TU that
compiled the exact wiring shape against the real MicPreview.
