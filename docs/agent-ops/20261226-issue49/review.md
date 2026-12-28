# Issue #49 fix — wave 4 review record (2026-12-26)

Coder -> senior reviewer APPROVE (P2 trivia: double-Stop-on-failing-Stop in the harness
destructor; Separated() over-refuses on spiky noise — conservative-safe). Threshold
heuristic directionality + clamps verified; live-apply mutex discipline verified
end-to-end (SIGHUP -> engine -> provider, no torn reads); bounded wait pinned (304 waits).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 717 cases / 14,512 assertions (baseline 690/14,078; +27 cases).
Surface: `local-wisper-flow calibrate` CLI (one-click; TUI slider = web GUI's existing
0.3-0.9 control, documented); light build refuses honestly (E-01).
