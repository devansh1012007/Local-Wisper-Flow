# RV-FC — post-fix review, cluster FC (text stores)

Reviewer: RV (read-only). Commit under review: `2a59efb` (verified as present in the current tree at
HEAD `1ce8c5c`; HEAD also contains the later FB/FH/OS commits, which touch other files).
Scope: `src/core/PersonalDictionary.cpp`, `src/core/SnippetStore.cpp`, `src/core/DictionaryStore.{h,cpp}`,
`tests/test_fix_fc.cpp` (registered, CMakeLists.txt:380). Fixer's claims: fixes/FC.md. Checklist:
W02-1 (P1), W02-3, W02-4, W02-6, W02-7 from reports/W02-core-stores.md.

Method: full read of all four TUs at HEAD, line-by-line read of the `git show 2a59efb` diff,
hand-trace of the adversarial Enforce input, termination proof for the pass cap, comparison against
DictionaryStore/TransformStore/SettingsStore conventions, full read of `tests/test_fix_fc.cpp` plus the
pre-existing `test_dictionary.cpp`/`test_snippets.cpp` for behavioral conflicts, and a
`g++ -std=c++17 -Wall -Wextra -fsyntax-only` pass (0 warnings) over all four TUs using `-Isrc` +
`build/_deps` includes. No shared build dir touched; no test binary run (per brief).

## Checklist verdicts

### W02-1 (P1) — PersonalDictionary infinite loop — **VERIFIED (3 layers)**

**(a) Load-path rejection** — `PersonalDictionary.cpp:231-242`: every parsed pair (both legacy
`replacements` and v2 `entries` shapes) is filtered through
`WholeWordFindInsensitive(to, from, 0, ...)`; a `to` that whole-word-contains its own `from` is
skipped with `Log::Warning("personal dictionary: replacement '<to>' cannot contain the phrase
'<from>' - pair skipped")`. The rule matches DictionaryStore's exactly: `DictionaryStore::Add`
(:585-591) / `Update` (:644-650) / `ImportJson` (:722-730) all reject via
`ContainsWholeWord(replacement, phrase)` — same direction (`to` ⊇ `from`), same ASCII-case-insensitive
whole-word semantics (both now share `lwf::IsWordChar`, PersonalDictionary.cpp:79-81 vs
DictionaryStore.cpp:55-57). The reverse direction (`from` contains `to`) terminates by construction
(the text shrinks), and cross-pair cycles cannot loop (Enforce sweeps each pair exactly once, no outer
loop) — so the one direction rejected is the only one that matters. One wording difference:
DictionaryStore validates trimmed values, PersonalDictionary raw ones — self-consistent (Enforce uses
the raw values too), hand-edited-file corner only.

**(b) Pass cap / no-growth guard** — `PersonalDictionary.cpp:350-379`: `search_from` resumes at
`begin + to.size()` after every rewrite (the SnippetStore::Expand idiom), and a per-pair
`max_passes = out.size() + 1` is computed at pair start (:358). Generosity proof: for non-empty `to`
each successful pass forces the next match begin ≥ previous begin + `to.size()` ≥ +1, and match begins
are < N, so a legit run needs ≤ N successful passes (plus the final failing find) — never more than
N+1 = cap. For empty `to` the text strictly shrinks each pass, again ≤ N. The budget is **per pair**
(recomputed from `out.size()` at each pair's start), so 3 pairs in sequence each get their own
out.size()+1 — no legitimate multi-pair sequence can truncate. If the cap fires anyway, it logs a
warning, reverts to the input text and breaks (:361-366) — bounded and alive instead of hung.

**(c) Adversarial trace** (from → "from to from", text "from"): cap = 4+1 = 5. Pass 1: whole-word
match at 0, out becomes "from to from" (13 chars), `search_from = 0 + 13 = 13`. Pass 2: find from
position 13 → npos → break. Terminates after 2 passes, output exactly "from to from" — bounded.
Multi-occurrence "from from": pass 2 matches the second occurrence at 14 (≥ search_from 13), each
original occurrence expanded exactly once → "from to from from to from"; terminates. Under the OLD
restart-from-zero code this same input re-found "from" inside its own expansion forever; with resume
broken the cap would stop it at ≤5 passes (output ≤ ~4 + 4·9 chars). The committed test
(test_fix_fc.cpp:109-127) injects exactly this pair via the `SetReplacements` seam — under the old
code that test hangs/OOMs, so the pin genuinely exercises the hazard.

### W02-3 — corrupt-file contract for the two live stores — **VERIFIED**

- PersonalDictionary parse failure: `PersonalDictionary.cpp:126-132` — close → `MoveToBad(path)`
  (rename to `<path>.bad`, remove-and-retry identical to DictionaryStore.cpp:65-77) →
  `Log::Warning("personal dictionary: corrupt file renamed to .bad: " + path)` → state cleared,
  `loaded_ = false` → `return false`. Quarantine happens BEFORE the return; the warning names the
  original path (DictionaryStore's own corrupt message at DictionaryStore.cpp:376 omits the path —
  PD/SnippetStore are slightly better, not worse). Unsupported-but-parseable shapes (bare string,
  unknown object, non-v2/non-legacy object) get the same treatment with "unsupported file" wording
  (:198-215) — mirroring DictionaryStore's unsupported quarantine (:397-404). SnippetStore:
  `fail_quarantined` lambda (:107-116) for both parse failure (:121) and non-array (:124), same
  ordering, plus the reason is pushed into `Warnings()` so callers see it without the log.
- Convention match: `<name>.bad` naming identical; "empty start" exactly as the brief prescribed
  (neither store maintains a `.bak`, so there is no restore to attempt — that part of the
  DictionaryStore convention intentionally does not apply). TransformStore's variant (keep the file,
  `.bak` restore, "keeping defaults") was NOT copied — the fixer followed DictionaryStore's
  quarantine convention, which is the one the finding pointed at. Callers unchanged and compatible:
  `main.cpp:1078-1080` (Linux) / `main.cpp:377-379` (Windows) still get `false`; the corrupt file no
  longer re-fails on every restart (it is renamed away), and the feature loss is now visible in the
  log.

### W02-4 — .bak refreshed on every save — **VERIFIED**

`DictionaryStore.cpp:473-531`: tmp written and fsynced (:484-501), then the live primary is copied
over `<path>.bak` (:512-520, `copy_options::overwrite_existing`), then the rename (:521-527). The
copy is unambiguously BEFORE the rename, so the `.bak` always holds the previous primary — a crash
mid-save leaves the old primary intact (the rename is the only destructive step). A corrupt primary
restores the last save: Load (:373-394) quarantines the primary, parses the `.bak`, and continues —
pinned end-to-end by the test (corrupt after two saves → 2 entries, the second save's edit absent).
The now-dead `migrated_`/`bak_pending_` members and `ParseAny`'s `migrated` out-param were removed
cleanly (grep: zero remaining references); the R02-6 comment (:377) and the restore log are now
honest. First-save behavior (no `.bak` until a primary exists) matches SettingsStore. See nit N3 for
the one deliberate exception (`Clear()`).

### W02-6 — v2 shape loads, legacy shapes still load — **VERIFIED**

`PersonalDictionary.cpp:144-206`: object with `schema_version == 2` (number) → `entries[]` parsed;
`phrase` required-string, `replacement` present-and-non-empty-string → replacement pair, absent/empty
→ glossary word. Legacy `words`/`replacements` map and bare array unchanged (:176-197). Round-trip
integrity holds: `EntriesToJson` (DictionaryStore.cpp:295-315) writes `replacement` only when
`has_replacement && !empty`, and every DictionaryStore mutation path (Add :597-600, Update :653-656,
MergeParsed :88-91, ParseV2 :202-208) guarantees `has_replacement → non-empty`, so a DictionaryStore
save re-reads as exactly the same pairs/words (test pins a real writer→reader round-trip,
test_fix_fc.cpp:258-275, plus a hand-written full-field v2 file :236-255). Empty-but-valid corners
agree with `DictionaryStore::ParseAny`/`ParseV2` (missing/invalid `entries` → both load empty with
`loaded_=true`, DictionaryStore.cpp:184-186/258-262). Legacy shapes still pinned (:278-295) and the
pre-existing test_dictionary.cpp legacy cases pass through unchanged. One parity corner diverges —
see nit N1.

### W02-7 — one shared boundary rule — **VERIFIED**

`lwf::IsWordChar` defined once in `DictionaryStore.h:27-30` (`u < 0x80 && isalnum`): ASCII alnum =
word char, everything else — including all UTF-8 lead/continuation bytes — = boundary, with the
CJK-first rationale documented at :12-26. Used by all three whole-word matchers:
`DictionaryStore.cpp:55-57` (ContainsWholeWord), `PersonalDictionary.cpp:79-81`
(WholeWordFindInsensitive), `SnippetStore.cpp:50-54` (WholeWordFind; the old local `IsWordChar` with
the `>= 0x80` clause is deleted). The `WordTokens` exemption (PersonalDictionary.cpp:36-62) is SOUND:
it is a tokenizer, not a boundary matcher — if `>= 0x80` were a boundary there, a CJK glossary word
like "你好" would shatter into per-byte tokens and could never match a whole token, breaking CJK
dictionary words entirely; the exemption is documented in place with a do-not-unify note. Nothing
user-visible between the three whole-word matchers disagrees anymore (pinned pairwise across 6
neighbors × both sides × 3 stores, test_fix_fc.cpp:320-385); the residual asymmetry — the glossary
tokenizer may treat "ésig" as one token while a replacement pair still rewrites the "sig" inside it —
is inherent to CJK-first boundaries and is the documented trade-off, not a regression.

### Tests (`tests/test_fix_fc.cpp`, 11 cases) — **VERIFIED as real pins**

Read in full. The termination case injects the genuine adversarial pair via `SetReplacements` and
asserts bounded size (< 64) + exact output + rewrite-once for multi-occurrence + preserved benign
whole-word/case behavior — it hangs under the old code, so it exercises the hazard for real.
Quarantine cases check `.bad` exists AND the primary is gone AND the quarantined bytes are preserved
AND the store is empty-but-usable (Enforce/InitialPrompt/Expand no-ops, `Loaded()` false) AND the
warning is in the log ring (Snippets also via `Warnings()`). The `.bak` case checks byte-identical
content equality (`ReadFile(.bak) == first`) and then the corrupt-primary restore of that content.
The boundary case covers all three stores, both sides, six neighbors, pairwise agreement plus the
documented rule. W02-6 covers a hand-written v2 file, a real DictionaryStore→PersonalDictionary
round-trip, and both legacy shapes. W02-1 rejection is pinned for both the legacy and v2 shapes.
One coverage gap (nit N2): the cap-fire fallback branch itself (PersonalDictionary.cpp:361-366) is
never executed by the committed suite — it is only reachable by breaking the resume proof, which the
fixer verified with a scratch bug-reintroduced binary (documented in fixes/FC.md); acceptable, since
no seam exists to force it without fault injection.

## Regressions

None found. Pre-existing `test_dictionary.cpp` / `test_snippets.cpp` inputs re-checked against the
new dispatch (legacy shapes load identically; the corrupt-input cases only assert `false`, which is
preserved). Callers in `main.cpp` (both platform blocks) still compile/act identically on `false`.
`lwf::IsWordChar` strictly preserves DictionaryStore/PersonalDictionary's pre-existing behavior
(`isalnum` only) — the only behavior change is SnippetStore's contains-mode boundary (the intended
fix). `ParseAny` signature change is internal; all in-repo callers updated. All four TUs pass
`-Wall -Wextra -fsyntax-only` clean.

## New nits (non-blocking)

- **N1 — reader-parity corner overstated.** `{"schema_version": <not 2>, "words": [...]}` (or
  `replacements`): `DictionaryStore::ParseAny` checks `schema_version` first and quarantines as
  unsupported (DictionaryStore.cpp:258-264), while PersonalDictionary's dispatch falls through to
  the legacy branch and loads it (PersonalDictionary.cpp:152,176). So the fixer's "same supported
  shapes, same 'unsupported' verdict on every input" claim is not literally true for this corner.
  Impact: none — the live reader is merely more permissive (no quarantine, no data loss, no hazard;
  pairs still pass the W02-1 filter). Same class: PersonalDictionary does not trim
  phrase/replacement where DictionaryStore's parsers do (hand-edited files only; the legacy loops
  never trimmed either).
- **N2 — cap-fire fallback resets to the ORIGINAL text, not the pair-start text**
  (PersonalDictionary.cpp:365): if the cap ever fired on pair 3 of 5, rewrites already applied by
  pairs 1-2 are discarded too, although they were legitimate. Unreachable in correct code (proof
  above) and conservative rather than harmful; and the branch has no committed test (see above).
  A gentler fallback (`out` at pair start, skip this pair) would be marginally better if it is ever
  touched again.
- **N3 — `DictionaryStore::Clear()` still writes the primary without refreshing the `.bak`**
  (DictionaryStore.cpp:430-471): after a Clear, `.bak` holds the pre-Clear dictionary, so a corrupt
  primary following a Clear restores the cleared entries — a small echo of the original W02-4
  asymmetry. Documented as deliberate by the fixer ("the .bak keeps the last SAVE by definition"),
  latent (no production DictionaryStore caller on this branch), and arguably a feature (undo of a
  destructive action). Flagging for the record.

Accepted-tradeoff notes (no action needed): the `.bak` `copy_file` is non-atomic and un-fsynced (a
crash mid-copy can leave a torn `.bak`, which the restore path detects via its parse check — same
exposure as the SettingsStore/TransformStore house idiom); `MoveToBad` overwrites a prior `.bad` on
POSIX (identical to DictionaryStore's helper); parseable-but-unknown-shape dictionary/snippets files
are now renamed to `.bad` where they used to silently load empty (bytes preserved, warning logged —
the intended DictionaryStore contract, flagged by the fixer); the W02-1 rejection warns once per bad
pair (bounded, names the pair); the every-save `.bak` refresh doubles write volume per save (entries
capped at 2000 — a few hundred KB; matches the SettingsStore contract); no include cycle —
`DictionaryStore.h` includes only `<cctype>/<cstddef>/<cstdint>/<mutex>/<string>/<vector>`, and both
`.cpp` includes are implementation-file only; `SetReplacements` remains unvalidated by design, with
the cap as the documented backstop (no production caller on this branch).

## Final verdict

**APPROVE.** All five checklist items are genuinely fixed in the current tree with correct, in-place
evidence; the 11-case suite pins the real behaviors; no regressions found; 3 new non-blocking nits
(N1-N3) for the backlog.
