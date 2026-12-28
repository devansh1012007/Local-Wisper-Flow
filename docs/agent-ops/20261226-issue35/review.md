# Issue #35 fix — wave 3 review record (2026-12-26)

Coder (red/green: 4/5 failed pre-fix) -> senior reviewer APPROVE (P2 comment notes applied
in 5e6e7b4: the benign OnUtteranceBegin window + the local-path RequestCancel reliance).
Generation-token transplant of the LocalWhisperProvider R17-2 pattern to the utterance
boundary; wave-1 #20 live sources undisturbed.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 651 cases / 13,805 assertions (baseline 646/13,739).
