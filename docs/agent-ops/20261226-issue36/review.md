# Issue #36 fix — wave 3 review record (2026-12-26)

Coder -> senior reviewer APPROVE (P2: Muse exact-fit test missing -> added in ef98d16).
ClipBudgetExceeded is the one client-side category; budget stop returns failure + counts-only
warning; router falls back to local (pinned); docs updated (client-side framing).

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 651 cases / 13,815 assertions (baseline 646/13,739).
Trade-off (documented): budget-hit utterance re-transcribes the full audio locally after the
cloud clips were spent - full local text preferred over partial cloud text.
