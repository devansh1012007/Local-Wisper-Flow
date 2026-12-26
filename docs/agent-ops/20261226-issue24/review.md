# Issue #24 fix — wave 3 review record (2026-12-26)

Coder -> senior reviewer APPROVE (P2s: SIGHUP quarantine-contract note (follow-up class),
dead pre-existing variable, merge-cap literal acknowledged - none blocking).
prompt_prefix_ now mutex-guarded (one-directional lock order vs whisper_mutex_); portable
DictionaryPrompt seam (200-char cap keeps >=400 for rolling context); 4 wiring sites with
fresh-dictionary reloads; source-text pins for the FULL-only wiring.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 652 cases / 13,812 assertions (baseline 646/13,739).
Limitations: LocalWhisperProvider.cpp/main.cpp verified by -fsyntax-only against stubs +
CI full leg; Enforce-side dictionary stays startup-stale (pre-existing UP-N10 gap).
