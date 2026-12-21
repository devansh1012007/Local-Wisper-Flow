# FC fix report — text stores cluster (post-fix wave, 2026-12-21)

Agent: FC (fixer, cluster "text stores"). Input: `docs/agent-ops/20261221-postfix-review/reports/W02-core-stores.md`
(findings W02-1, W02-3, W02-4, W02-6, W02-7). Files touched, all within the assigned ownership:
`src/core/PersonalDictionary.h` (untouched — no interface change), `src/core/PersonalDictionary.cpp`,
`src/core/SnippetStore.h` (untouched), `src/core/SnippetStore.cpp`, `src/core/DictionaryStore.h`,
`src/core/DictionaryStore.cpp`, plus the new `tests/test_fix_fc.cpp` (pinned name; FH registers it in
CMakeLists). Nothing committed; tree left dirty for the orchestrator. W02-2 and W02-5 were NOT mine
(SettingsStore/TextPipeline/main.cpp — clusters FB/FH).

Verification performed WITHOUT touching the shared build tree (concurrent agents own it): every
edited TU plus the new test compiled standalone with `g++ -std=c++17 -Wall -Wextra -fsyntax-only`
(0 warnings) using the repo's `build/_deps` include paths, and a scratch doctest binary was linked in
`/tmp` from ONLY this cluster's objects (`DictionaryStore.cpp`, `PersonalDictionary.cpp`,
`SnippetStore.cpp`, `Log.cpp`, `AtomicFile.cpp`, `tests/main.cpp`) plus `test_fix_fc.cpp`,
`test_dictionary.cpp`, `test_snippets.cpp`:

```
fc_tests      (test_fix_fc.cpp)                          11 cases / 134 assertions  PASS
regress_tests (test_dictionary.cpp + test_snippets.cpp)  17 cases /  71 assertions  PASS
combined (all three TUs, run twice for temp-reuse/order)  28 cases / 205 assertions  PASS
```

The orchestrator's full `cmake --build` + `ctest` run is the final gate (not run here per the brief).

## W02-1 (P1) — Enforce rewrite loop grows the string forever

Root cause exactly as briefed: `Enforce`'s inner loop restarted its whole-word search at position 0
after every rewrite, so a replacement whose `to` whole-word-contains its own `from` re-found the
phrase inside the just-inserted expansion and grew the text by `|to|-|from|` forever (unbounded
memory + hung engine thread on the first matching transcript). The only loop guards were
"phrase not found" and `result == out` (identity only).

Fix — three layers, all in `src/core/PersonalDictionary.cpp`:

1. **Load-path rejection** (`PersonalDictionary.cpp:223-242`): `Load` now mirrors
   `DictionaryStore::Add/Update/ImportJson`'s rule — any pair whose `to` contains its own `from` as
   a whole word (checked with the same ASCII-case-insensitive matcher, `WholeWordFindInsensitive`) is
   skipped with `lwf::Log::Warning("personal dictionary: replacement '<to>' cannot contain the
   phrase '<from>' - pair skipped")`, naming the pair and matching the store's existing wording
   ("replacement cannot contain the phrase"). Applies to pairs parsed from BOTH the legacy and the
   new v2 shape.
2. **Resume-after-expansion** (`PersonalDictionary.cpp:343-350, 378`): the search resumes at
   `begin + to.size()` (the idiom `SnippetStore::Expand` already uses at SnippetStore.cpp:200), so
   an inserted expansion is never re-scanned. Every original occurrence is rewritten exactly once.
3. **Defense in depth — pass cap** (`PersonalDictionary.cpp:351-366`): per pair, a hard cap of
   `out.size() + 1` passes at the moment the pair starts (each pass provably consumes ≥1 character
   of the remaining search region, so a correct matcher can NEVER reach it). If it fires anyway
   (future load-path/matcher bug — `SetReplacements` injects pairs without load validation), Enforce
   logs a warning and returns the text with rewrites dropped — bounded and alive instead of hung.

Test evidence (`tests/test_fix_fc.cpp`):
- "W02-1: self-containing replacement pair is rejected at load with a warning" — the pair
  `wisper → wisper flow` is absent after Load (only the healthy `gihub` pair survives), the warning
  names the pair, and the healthy pair still enforces. Same rejection pinned for a pair arriving in
  the v2 shape.
- "W02-1: Enforce terminates on a self-containing pair injected past load" — the bad pair is
  injected via the `SetReplacements` seam; Enforce returns in bounded time/size
  (`out.size() < 64`, exactly `"i use wisper flow daily"`), multi-occurrence input rewrites each
  occurrence exactly once (`"wisper wisper" → "wisper flow wisper flow"`), and benign pairs keep
  their old whole-word/case-insensitive behavior.

Extra verification beyond the suite: a scratch run with the OLD restart-from-zero bug artificially
re-introduced (sed-patched copy compiled in /tmp) confirms layer 3 catches it — Enforce terminates
(cap fires, rewrites dropped) instead of hanging, on the same adversarial input that would
previously loop forever.

## W02-3 (P2) — silent corrupt-file contract in the daemon's two live stores

Root cause as briefed: `PersonalDictionary::Load` and `SnippetStore::Load` returned `false` on a
parse failure with no log, no quarantine and no state reset; the daemon ignored/substituted
silently, and the corrupt file was re-parsed and re-failed on every restart.

Fix — both stores now follow the repo's established contract (mirror of `DictionaryStore.cpp`'s
`MoveToBad` + warning + empty start; naming convention `<name>.bad` identical):

- `src/core/PersonalDictionary.cpp:91-108, 120-133` — parse failure → close, rename to
  `<path>.bad` (with the same remove-and-retry as DictionaryStore's MoveToBad),
  `Log::Warning("personal dictionary: corrupt file renamed to .bad: <path>")`, state cleared,
  `loaded_ = false`, `return false`. Additionally (`:198-215`) a file that parses but is no known
  shape (e.g. a bare JSON string, or a `schema_version` this reader does not understand) is
  quarantined the same way with "unsupported file renamed to .bad" — mirroring `DictionaryStore`'s
  unsupported contract so the two readers of dictionary.json stay in lockstep (this is also the
  W02-6 theme).
- `src/core/SnippetStore.cpp:62-78, 102-125` — same contract for `snippets.json`: parse failure or
  non-array JSON → quarantine to `.bad`, warning, `entries_`/`warnings_` reset, `loaded_ = false`.
  The reason is also pushed into `Warnings()` (the existing per-entry warning channel), so a caller
  inspecting the store sees it even without the log.

The stores keep returning `false` on failure (callers `main.cpp:1015`/`1017-1019` and the existing
tests rely on that), and the "missing file" path is unchanged (not corrupt — nothing to quarantine).

Test evidence: "W02-3: corrupt dictionary.json is quarantined, warned and the store works" (returns
false, `<path>.bad` exists, primary gone, quarantined content preserved, empty-but-usable store:
Enforce/InitialPrompt are safe no-ops, warning visible in the log ring),
"W02-3: corrupt snippets.json is quarantined, warned and the store works" (same, plus the
`Warnings()` entry), "W02-3: an intact file still loads after the contract change" (no false
quarantine, expansion works), "W02-3: unsupported dictionary.json is quarantined like
DictionaryStore does".

## W02-4 (P3) — DictionaryStore's .bak was write-once but restored as "the last save"

Root cause as briefed: `Save` refreshed the .bak only when `migrated_ || bak_pending_` AND it did
not already exist, so after the first post-migration save the .bak was frozen at the pre-migration
file — while the corrupt-restore path logged "restored from backup" and the R02-6 note claimed "the
.bak from the last save".

Fix (`src/core/DictionaryStore.cpp:502-527`, header `DictionaryStore.h`): picked the
**refresh-on-every-save** option as instructed. After the tmp is written and fsynced and BEFORE the
rename, `Save` copies the live primary over `<path>.bak` (SettingsStore's idiom,
SettingsStore.cpp:302-308) whenever the primary exists; the copy happens before the rename so the
.bak holds the previous primary — i.e. really "the .bak from the last save". File naming unchanged
(`.bak`). On the very first save (no previous primary) no .bak is created, exactly like
SettingsStore. The corrupt-restore path (`:411-414`) and the R02-6 comment (`:379`) are now honest
and untouched. The now-meaningless `migrated_`/`bak_pending_` members and their assignments were
removed from `DictionaryStore.h` / `Load` / `Clear` / `Save` / `ImportJson` / `MarkLoadFailedLocked`
and the dead `migrated` out-parameter was dropped from the shared `ParseAny` helper (its remaining
callers updated) — otherwise the flags would be write-only state inviting the same drift back.
`Clear()` was left as-is (an explicit destructive action; the .bak keeps the last SAVE by
definition).

Test evidence: "W02-4: after two saves the .bak equals the first save's content" — save #1
(contains "gihub"), save #2 (adds "kubernets"): `.bak` is byte-identical to save #1 and does not
contain the second entry; then the primary is corrupted and `Load` restores the LAST save (2
entries, no "kubernets") instead of a stale pre-migration file — with the `.bad` quarantine in
place.

## W02-6 (P3) — PersonalDictionary could not read DictionaryStore's v2 shape

Root cause as briefed: `PersonalDictionary::Load` accepted only a bare array or an object with
`words`/`replacements`; a v2 object `{"schema_version":2,"entries":[...]}` (the exact shape
`DictionaryStore::Save` writes via `EntriesToJson`, DictionaryStore.cpp:295-315) loaded EMPTY with
`loaded_ = true` — silent no-op of dictionary enforcement.

Fix (`src/core/PersonalDictionary.cpp:144-175`): `Load` now accepts BOTH shapes. The dispatch
mirrors `DictionaryStore::ParseAny` deliberately: an object with `schema_version == 2` parses the
`entries` array (`phrase` required; `replacement` present-and-non-empty → replacement pair, absent
→ glossary word), the legacy map keeps working unchanged, and anything neither shape is quarantined
as "unsupported" — so both readers of dictionary.json accept and reject the same inputs from now on.
Malformed v2 entries are skipped (never thrown), same rule as the legacy loops (R02-2).

Test evidence: "W02-6: v2 dictionary.json loads all entries into the live reader" — a hand-written
v2 file exactly as `EntriesToJson` writes it loads 1 replacement + 1 word and enforcement is LIVE
(`"push to gihub now" → "push to GitHub now"`); plus a real round-trip: `DictionaryStore` (seed
"btw"→"by the way", Add "js"→"JavaScript", glossary-only "postgres", Save) re-read by
`PersonalDictionary` with all three entries classified correctly. "W02-6: legacy dictionary shapes
still load" pins the legacy map (words + replacements) and the bare array.

## W02-7 (P3) — snippet and dictionary boundary rules disagreed

Root cause as briefed: `SnippetStore::IsWordChar` (SnippetStore.cpp:35-38) counted every byte
>= 0x80 as a word character, so an ASCII trigger adjacent to CJK/emoji text never satisfied the
boundary check in "contains" mode; `DictionaryStore::ContainsWholeWord` and
`PersonalDictionary::WholeWordFindInsensitive` treated >= 0x80 as a boundary. Same neighbor byte,
opposite verdicts.

Fix — ONE rule, implemented once and shared:
- `src/core/DictionaryStore.h:10-32` — new `lwf::IsWordChar(char)`: ASCII alnum = word character,
  everything else (including all UTF-8 lead/continuation bytes >= 0x80) = boundary. The rule and its
  rationale (CJK users first: phrases/triggers are ASCII, so "你好sig"/"sig🎉" must match;
  non-ASCII neighbors must not block an ASCII trigger; this matches the dictionary side, which has
  used the rule all along) are documented at the definition.
- Used identically by all three matchers: `SnippetStore.cpp:50-54` (local rule deleted),
  `PersonalDictionary.cpp:79-81`, `DictionaryStore.cpp:54-57`. SnippetStore/PersonalDictionary
  include DictionaryStore.h for it (the header-ownership route the brief suggested).
- Deliberate non-change, documented in place (`PersonalDictionary.cpp:36-40`): `WordTokens`, the
  glossary tokenizer, still treats >= 0x80 as word characters — that is what lets CJK glossary
  words be recognized as tokens at all; it is a tokenizer, not a boundary matcher, and unifying it
  with the boundary rule would break CJK dictionary words.

Test evidence: "W02-7: ASCII triggers expand next to CJK and emoji in contains mode" (你好sig,
sig你好, 🎉sig, sig🎉 all expand; xsig/sigx/7sig still glued; plain ASCII expansion unchanged);
"W02-7: every store gives the same boundary verdict for the same neighbor" — for six neighbors
(CJK, emoji, ASCII letter, ASCII digit, space, punctuation) on BOTH sides of the phrase, the
verdicts of `PersonalDictionary::Enforce` (rewrite happened), `SnippetStore::Expand` (contains
mode) and `DictionaryStore::Add` (the "replacement cannot contain the phrase" rejection) are
asserted pairwise equal and equal to the documented rule (word char glues, anything else is a
boundary).

## Deviations / notes for the orchestrator

1. `CMakeLists.txt` was NOT touched — `tests/test_fix_fc.cpp` (exact pinned name) needs
   registration by FH, which owns CMakeLists. It links against `lwf_core` + doctest like the other
   store tests and uses only `core/…` includes plus standard headers.
2. PersonalDictionary/SnippetStore quarantine files that parse but are NO known shape
   ("unsupported"), not only files that fail to parse. This mirrors `DictionaryStore`'s existing
   contract (it quarantines unsupported shapes too) and is what keeps the two dictionary.json
   readers from diverging again; the user's bytes are preserved in the `.bad` file either way.
   Flagging it because it tightens behavior the brief only described for parse failures.
3. DictionaryStore: removal of the now-write-only `migrated_`/`bak_pending_` members (and
   `ParseAny`'s dead `migrated` out-param) is a small API-internal cleanup required by the
   refresh-on-save fix — leaving them would have kept dead state that invites regression. No
   public signature changed.
4. The `SnippetsPage.h/.cpp` GUI pages reference `SnippetStore::kMaxExpansionChars`, which does not
   exist in the header on this branch — those pages are not compiled here (LWF_GUI-gated); nothing
   I changed affects them beyond what already existed.
5. All comments/logs are English; test data uses hex-escaped UTF-8 (the suite's existing pattern)
   with the literal characters shown only in explanatory comments (matching e.g. test_tui_model.cpp).

## Files changed (summary)

| File | Delta | What |
|---|---|---|
| src/core/DictionaryStore.h | +24/-2 | W02-7: shared `lwf::IsWordChar` rule + rationale; drop dead `migrated_`/`bak_pending_` |
| src/core/DictionaryStore.cpp | +26/-24 | W02-4: .bak refreshed on every save; W02-7: `ContainsWholeWord` uses the shared rule; dead flag plumbing removed |
| src/core/PersonalDictionary.cpp | +125/-16 | W02-1: load rejection + resume idiom + pass cap; W02-3: corrupt/unsupported quarantine; W02-6: v2 shape; W02-7: shared boundary rule |
| src/core/SnippetStore.cpp | +42/-9 | W02-3: corrupt/unsupported quarantine (+Warnings entry); W02-7: shared boundary rule |
| tests/test_fix_fc.cpp | new, 11 cases | pins for W02-1/3/4/6/7 (134 assertions) |
