# Issue #31 fix — wave 6 review record (2026-12-26)

Coder (two passes: ring first, then the rework; continuation after an infra timeout) ->
senior reviewer APPROVE (P2s: one stale comment; docs/ARCHITECTURE.md lags the new path;
rolling-tail one-callback window by design). The RT-path claim verified by reading:
DataCallback->AppendFrames = level atomics + ring TryWrite only; SPSC ordering verified
correct (release/acquire placement, wraparound, all-or-nothing writes); drain cadence covers
Run/ProcessOne/Tick + EndSessionCapture (single consumer via drain_mutex_); GetRecordedAudio
deleted with zero callers; 13 test adaptations each justified (drain-point turns).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 814 cases / 15,099 assertions (baseline 808/15,059).
