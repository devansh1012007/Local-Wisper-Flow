# Issue #50 fix — wave 6 review record (2026-12-26)

Coder (two passes; continuation landed the WIP + completions + a real wiring-bug fix) ->
senior reviewer APPROVE AFTER P1s: (P1-1) the #31 merge-order plan — the DSP stage must
re-home to the worker drain point when #31 merges (orchestrator handles; both files'
comments anticipate it); (P1-2) this evidence file + the gate captures below (done by the
orchestrator). DSP verified: steady-state allocation-free/lock-free; count-preserving
(256-sample lag drained by Flush; the rolling/silence-trim arithmetic pinned); VAD scores
processed audio; bench honest (no WER claim anywhere; negative speech-keep stated).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 829 cases / 47,520 assertions (baseline 808/15,059).
Bench: p99 36.4 us/frame (0.11% of the 32 ms budget); SNR grid in docs/BENCHMARKS.md.
