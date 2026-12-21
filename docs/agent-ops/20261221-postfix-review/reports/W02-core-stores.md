# W02 core stores — post-fix review (2026-12-21)

Scope read in full: SettingsStore.h/.cpp, SettingsUiModel.h/.cpp, ConfigManager.h/.cpp,
DictionaryStore.h/.cpp, SnippetStore.h/.cpp, HistoryStore.h/.cpp, StatsStore.h/.cpp,
TransformStore.h/.cpp, TransformManager.h/.cpp, ApiKeyStore.h/.cpp, PersonalDictionary.h/.cpp,
AtomicFile.h/.cpp, PathResolver.h/.cpp — plus the cross-module call paths (src/main.cpp daemon
block, TextPipeline, ui/tui/SettingsMenuModel.cpp, ConsentGate, os/DataDir.cpp, packaging/config.json,
tests: test_settings/test_dictionary/test_snippets/test_transformstore/test_statsstore/test_history/test_atomicfile).
Exclusions respected (waived D-2/3/4/9/10/12, N-2, N-4, D-5, PROGRESS DONE items); nothing below is
on those lists (checked PROGRESS.md and the three wave summaries; grepped for prior records of each finding).

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W02-1 | P1 | bug | src/core/PersonalDictionary.cpp:234-247 | Self-containing dictionary replacement ("from" occurring whole-word inside "to") makes `Enforce()`'s replace loop grow the string forever — daemon hang + unbounded memory on the first matching transcript; the validating store rejects exactly this, the enforcing store does not. |
| W02-2 | P2 | bug | src/core/TextPipeline.cpp:97, src/core/SettingsStore.cpp:60, src/ui/tui/SettingsMenuModel.cpp:40 | `dictionary_fuzzy` is an editable, persisted, TUI-offered schema key with zero consumers — the pipeline hardcodes `Enforce(cleaned, true)`; toggling it off (and even restarting, as the [restart] label suggests) never disables fuzzy rewriting. |
| W02-3 | P2 | edge | src/core/PersonalDictionary.cpp:93-95, src/core/SnippetStore.cpp:85-87, src/main.cpp:1014-1019 | The two stores the shipped daemon actually reads (PersonalDictionary, SnippetStore) have the weakest corrupt-file contract: parse failure returns false with no log, no quarantine, no .bak; the caller ignores/substitutes silently — a corrupt snippets.json or dictionary.json silently disables the feature, unlike config/stats (notified) and Dictionary/Transform/Settings (.bad + .bak). |
| W02-4 | P3 | edge | src/core/DictionaryStore.cpp:382,516-525,412-415 | DictionaryStore's .bak is write-once (created only on migration/import/truncation, never refreshed on later saves) but the corrupt-restore path presents it as current and the R02-6 comment says "the .bak from the last save" — a later corrupt primary restores the pre-migration dictionary, silently rolling back every edit since. Latent on this branch (no production caller). |
| W02-5 | P3 | doc | src/core/SettingsStore.cpp:33-92, src/core/EngineTypes.h:25, src/core/DictationEngine.cpp:352,532,543 | `quiet_speech_boost` was schema-registered in the STUDIO build (D-OP4) but the row was dropped in the port; the engine still consumes `EngineSettings.quiet_speech_boost` and the (currently non-building) Windows UI reads/toggles the key, where `SetBool` on an unknown key silently drops the write — the README's "keys are additive-only across releases" contract regressed, and the KINK-10 GUI revival will re-inherit a dead toggle. |
| W02-6 | P3 | edge | src/core/PersonalDictionary.cpp:106-129 vs src/core/DictionaryStore.cpp:297-317 | Two stores read the same dictionary.json with disjoint format support: PersonalDictionary (the daemon's live reader) cannot parse DictionaryStore's v2 shape `{"schema_version":2,"entries":[...]}` — it loads it as EMPTY with `loaded_=true`, so dictionary enforcement silently no-ops on a v2 file. |
| W02-7 | P3 | edge | src/core/SnippetStore.cpp:35-38 vs src/core/DictionaryStore.cpp:41-63, src/core/PersonalDictionary.cpp:57-81 | Whole-word boundary rules disagree across stores: SnippetStore treats every byte >= 0x80 as a word character (a trigger adjacent to an emoji/CJK char without whitespace never expands in "contains" mode), while DictionaryStore/PersonalDictionary treat >= 0x80 bytes as boundaries. |

## Detail

### W02-1 (P1, bug) — Unbounded replacement loop in `PersonalDictionary::Enforce`

**What:** `Enforce` applies replacements with
`for (;;) { if (!WholeWordFindInsensitive(out, from, begin, end)) break; result = out.substr(0,begin) + to + out.substr(end); if (result == out) break; out = result; }`
(src/core/PersonalDictionary.cpp:234-247). The search restarts at position 0 after every rewrite, and the
only loop guards are "phrase not found" and `result == out` (which only triggers for the exact identity
replacement `to == from`). If `to` contains `from` as a whole word (ASCII case-insensitive), each
iteration re-finds the phrase inside the just-inserted expansion: `"wisper" → "wisper flow"` turns
"i use wisper daily" into "i use wisper flow daily" → "i use wisper flow flow daily" → … — the string
grows by `|to|-|from|` forever. Unbounded memory allocation plus a permanently hung engine worker
thread; the dictation never completes.

**Why it is reachable:** the Linux daemon loads the user-editable dictionary.json straight into this
class at startup (src/main.cpp:1014-1015) and runs `Enforce` on every transcript
(src/core/TextPipeline.cpp:96-98, called with fuzzy hardcoded `true`). `PersonalDictionary::Load`
(src/core/PersonalDictionary.cpp:85-140) performs **no** phrase-in-replacement validation. The project
already knows this input is hazardous — `DictionaryStore::Add`/`Update`/`ImportJson` all reject it with
"replacement cannot contain the phrase" (src/core/DictionaryStore.cpp:592-598, 651-657, 730-738 via
`ContainsWholeWord`) — but DictionaryStore is not in the daemon's read path (no production caller on
this branch; its only consumers are tests and the LWF_GUI-gated pages), so the validation never protects
the code that actually executes. README:170-172 documents dictionary.json as the user's file. No test
pins the self-containing case (tests/test_dictionary.cpp covers Enforce but not this input), and no
known-item list records it.

**Suggested fix:** in `PersonalDictionary.cpp:234-247`, resume the search after the inserted expansion
(continue from `begin + to.size()`, the exact idiom `SnippetStore::Expand` already uses at
src/core/SnippetStore.cpp:200), and/or reject/skip-and-warn self-containing replacements in
`PersonalDictionary::Load` mirroring `ContainsWholeWord`.

**Confidence:** high — full path traced (file → Load → TextPipeline::Process → Enforce loop); loop
termination condition analyzed for all cases (terminates iff `to` does not contain `from` whole-word).

### W02-2 (P2, bug) — `dictionary_fuzzy` is a dead setting the TUI lets you edit

**What:** BuildSchema has `{"dictionary_fuzzy", Bool, default 1, hot_apply=false}`
(src/core/SettingsStore.cpp:60). The TUI lists it in the "Cleanup & commands" group
(src/ui/tui/SettingsMenuModel.cpp:40), lets the user toggle it (`ToggleBool`,
SettingsMenuModel.cpp:192-200), persists it on F2, and — because `hot_apply=false` — labels it as
restart-required (`LinuxKeyAppliesOnReload`, SettingsMenuModel.cpp:402-410; the restart list at :395-398).
But nothing consumes the key: `grep dictionary_fuzzy src/` yields only the schema row and the TUI group
entry. The enforcement call is `dictionary_->Enforce(cleaned, true)` — fuzzy hardcoded on
(src/core/TextPipeline.cpp:97). Not even the SIGHUP reload block (src/main.cpp:1157-1162) touches it,
and a restart changes nothing since no code ever reads the value.

**Why it matters:** with a populated dictionary, fuzzy mode rewrites any dictated word of ≥6 chars at
edit distance 1 from a dictionary word (pinned by tests/test_dictionary.cpp:122-129) — real, visible
text mutation that the user cannot turn off despite the TUI offering exactly that switch and promising
"[restart]" semantics. This is the same defect class R17-3 fixed for `use_remote`/`remote_endpoint`
("reserved, not wired — the menu must not offer them as editable settings",
src/ui/tui/SettingsMenuModel.cpp:49-55); `dictionary_fuzzy` was left editable.

**Suggested fix:** either plumb the setting (e.g. TextPipeline holds an atomic fuzzy flag set from
`config.Store().GetBool("dictionary_fuzzy")` at startup and on SIGHUP, mirroring `snippet_mode`'s
copy-on-write pattern at src/main.cpp:1160 / SnippetStore.h:28-39), or add `dictionary_fuzzy` to
`IsReservedUnwiredKey` (SettingsMenuModel.cpp:53-55) so the TUI stops offering it.

**Confidence:** high — grep-verified zero consumers; TUI edit path read end-to-end.

### W02-3 (P2, edge) — Corrupt-file contract: the stores the daemon uses are the silent ones

**What:** the review waves built a consistent recovery contract — SettingsStore (quarantine to .bad +
.bak restore + defaults + `CorruptOnLastLoad()` surfaced to the user via ConfigCorrupt notification,
src/main.cpp:1142-1147), DictionaryStore (.bad + .bak + logged warnings, DictionaryStore.cpp:376-415),
TransformStore (.bak restore + "keeping defaults" warning, TransformStore.cpp:254-278), StatsStore
(quarantine, N-2 — not re-reported). But the two stores the shipped Linux daemon actually reads at
startup are the only ones with **no** diagnostics at all:
- `PersonalDictionary::Load` returns `false` on a parse error with no log (src/core/PersonalDictionary.cpp:93-95); the daemon ignores the return value (src/main.cpp:1015).
- `SnippetStore::Load` returns `false` on a parse error with no log (src/core/SnippetStore.cpp:85-87 — the malformed-entry warnings at :104/:114/:119 cover type errors, not parse failure); the caller substitutes an empty store and moves on (src/main.cpp:1017-1019).

A corrupt (e.g. truncated) snippets.json or dictionary.json — both documented user files
(README:170-172) — therefore silently disables snippet expansion / dictionary enforcement with zero
signal in the log or UI, and the corrupt file is re-parsed (and re-fails) on every daemon restart. The
feature-loss is silent precisely for the files the daemon depends on.

**Suggested fix:** add `lwf::Log::Warning("…: corrupt file; ignoring")` to the parse-failure paths at
PersonalDictionary.cpp:93-95 and SnippetStore.cpp:85-87 (and/or surface them in the startup summary the
way config corruption is surfaced). Quoting the task question directly: no, the stores do NOT share
one corrupt-file contract — the matrix above is the verified state.

**Confidence:** high — every Load/failure path in scope read; caller behavior in main.cpp verified.

### W02-4 (P3, edge) — DictionaryStore's .bak is stale-by-design but documented and restored as current

**What:** `DictionaryStore::Save` refreshes the .bak only when `migrated_ || bak_pending_` AND the .bak
does not already exist (src/core/DictionaryStore.cpp:516-525) — so after the first post-migration save
the .bak is frozen forever at the pre-migration file. Yet the corrupt-primary restore path logs
"restored from backup" and loads it as current data (DictionaryStore.cpp:412-415), and the in-code
contract note says "the .bak from the last save beats an empty store" (DictionaryStore.cpp:382) — which
is true for SettingsStore/TransformStore/ApiKeyStore (they copy the live file every save) but not for
this store. A user whose primary corrupts a year after migrating gets their pre-migration dictionary
back, with a log line indistinguishable from a fresh-backup restore.

**Why latent:** DictionaryStore has no production caller on this branch (tests + LWF_GUI-gated pages
only), so this cannot fire in the shipped product today.

**Suggested fix:** either refresh the .bak from the live primary on every save like
SettingsStore.cpp:302-308, or keep the write-once rollback semantics but fix the comment at :382 and
make the restore log state the backup's age ("restored pre-migration backup").

**Confidence:** high on the code behavior (both paths read line-by-line); the impact is latent on this branch.

### W02-5 (P3, doc) — `quiet_speech_boost` schema row lost in the port (additive-only contract regression)

**What:** `EngineSettings.quiet_speech_boost` (src/core/EngineTypes.h:25) is consumed by compiled,
Linux-built engine code (src/core/DictationEngine.cpp:352,532,543). The STUDIO wave registered
`quiet_speech_boost` in BuildSchema precisely because a UI toggle over a non-schema key is a dead no-op
(D-OP4, W4-IMPL-A4-T-025: "Appended 2 entries at end of BuildSchema vector: quiet_speech_boost,
llm_provider"). The current BuildSchema (src/core/SettingsStore.cpp:33-92) contains neither that key
nor llm_provider/keep_usage_stats/last_page/openrouter_model — the rows were dropped in the
redesign/port. Consequences today: (a) README:133's "keys are additive-only across releases" is
violated by the repo's own history — config.json files written by STUDIO-era builds carry these keys
into current builds only as opaque unknown keys; (b) the Windows main block still reads the key
(src/main.cpp:475,579-580) and MainWindow.cpp:714-716 still toggles it — there `SetBool` on an unknown
key silently drops the write (SettingsStore.cpp:346-350) and `GetBool` always returns false, so the
KINK-10 GUI revival will re-inherit the exact dead toggle D-OP4 was closed on. On the Linux daemon the
field is inert (nothing sets it).

**Suggested fix:** re-add `{"quiet_speech_boost", Type::Bool, 0, "", 0, 0, /*hot_apply=*/true}` to
BuildSchema (additive, no migration needed — existing files round-trip it as an unknown key today).

**Confidence:** high — schema read in full, STUDIO record verified, ported-away state verified;
Windows-block impact is latent at HEAD (LWF_GUI=OFF, _WIN32 entry does not build, CMakeLists.txt:46-50).

### W02-6 (P3, edge) — PersonalDictionary cannot read DictionaryStore's v2 dictionary format

**What:** `DictionaryStore::Save` writes `{"schema_version":2,"entries":[{phrase,replacement,…}]}`
(src/core/DictionaryStore.cpp:297-317). `PersonalDictionary::Load` accepts only a bare array, or an
object with `words`/`replacements` arrays (src/core/PersonalDictionary.cpp:100-129); a v2 object has
neither key, so it loads **empty** and sets `loaded_ = true` (PersonalDictionary.cpp:138) — dictionary
enforcement and `dictionary.Words()` (the cloud keyterms source, main.cpp:413/424/432) silently no-op
on a v2 file while DictionaryStore reads the same file fine. No test pins PersonalDictionary against a
v2 file. Two readers of the same documented file with disjoint format support is a migration trap the
moment any v2 writer comes back (GUI revival, or a user copying a data dir from a STUDIO-era install).

**Suggested fix:** in `PersonalDictionary::Load`, also accept the v2 shape (map `entries[].phrase` →
words, `entries[].phrase/entries[].replacement` → replacements), or route both classes through one
shared parser.

**Confidence:** high on the behavior (both parsers read in full); medium on practical reachability at
HEAD (no production v2 writer on this branch).

### W02-7 (P3, edge) — Word-boundary rules disagree between snippet and dictionary matching

**What:** snippet "contains" mode uses `IsWordChar` = `isalnum(c) || c >= 0x80`
(src/core/SnippetStore.cpp:35-38), so every non-ASCII byte counts as a word character: a trigger
immediately followed by an emoji or CJK character (no whitespace) fails the right-boundary check and
never expands (`WholeWordFind`, SnippetStore.cpp:40-58). The dictionary paths use the opposite rule:
`ContainsWholeWord` (src/core/DictionaryStore.cpp:54-57) and `WholeWordFindInsensitive`
(src/core/PersonalDictionary.cpp:71-73) test `isalnum` only, so a byte >= 0x80 always counts as a
boundary. The same neighbor byte is a boundary in one store and a word character in the other; both are
ASCII-only case-folded (`ToLowerUtf8Safe`-style helpers), so non-ASCII case variants never match in any
of them (known simplification). Minor, but it produces surprising asymmetries for transcript text
carrying emoji-adjacent words (all case-folding helpers: DictionaryStore.cpp:27-39,
SnippetStore.cpp:12-24, PersonalDictionary.cpp:15-27).

**Suggested fix:** extract one shared `IsWordChar` (decide whether ≥0x80 is a letter or a boundary;
UTF-8-aware would treat emoji as boundary and CJK as word chars) and use it in all three matchers.

**Confidence:** high on the inconsistency (all three functions read); medium on user-visible frequency.

## Verified-clean areas

- **README settings table vs BuildSchema:** all 30 settings rows and all 5 hotkey rows match key,
  default and semantics exactly (checked row-by-row against SettingsStore.cpp:33-92:
  hotkey_code 165, double_tap_window_ms 400, min_hold_ms 250, max_recording_ms 30000,
  hands_free_silence_ms 1500, avoid_altgr_conflict true, whisper_model_path ggml-base.en.bin,
  whisper_language auto, vad_threshold 0.6, llm_model_path empty, cleanup_enabled true,
  cleanup_min_words 4, cleanup_timeout_ms 2000, spoken_commands_aggressive false, snippet_mode whole,
  command_timeout_ms 8000, use_remote false, remote_endpoint localhost:50051, stt_provider local,
  stt_consent_accepted false, stt_language indic-auto, stt_timeout_ms 15000, stt_max_clips 40,
  inject_delay_ms 0, streaming_stt true, streaming_min_segment_ms 3000, streaming_pause_ms 700,
  sound_enabled true, sound_volume 0.3, history_enabled true, debug_log_transcripts false;
  hotkey_ptt wizard-set/empty, hotkey_cancel Escape, others empty). Zero mismatches. (use_remote /
  remote_endpoint are README-documented but reserved-unwired — that is waived D-3 territory, not re-reported.)
- **Unknown-key preservation / save-drops-a-key:** a save cannot drop a key. Unknown keys round-trip
  via `raw_unknown_` (Load: SettingsStore.cpp:238-245; Save: 254-263 — the payload is the store's own
  `dump()`, so the re-parse cannot fail; a hypothetical failure degrades to an empty object only when
  no unknown keys exist). Schema keys are always written in full from the in-memory maps (Save:264-276);
  `SetNumber`/`SetString` reject non-schema keys (346-350, 377-383) so the maps stay schema-pure; the
  corrupt-with-.bak path preserves the backup's unknown keys. Pinned by tests/test_settings.cpp:42-63.
- **Type coercion on load:** wrong-typed JSON values fall back to the schema default — never coerced,
  never fatal (Int/Double: SettingsStore.cpp:196-213; Bool: 214-217 — a string "true" for a bool key
  yields the default, not true; String: 218-221). Out-of-range and negative numbers are clamped and
  reported via `ClampedOnLastLoad()` (204-207), pinned by test_settings.cpp:97-110. NaN is unreachable
  from parsed JSON (nlohmann rejects it) and setters clamp on min/max compare.
- **Atomic write pattern:** every store save uses `UniqueTmpPath` = `<path>.tmp.<pid>.<counter>`
  (AtomicFile.cpp:23-41) — no tmp collision within or across processes (fsync-before-rename crash
  safety: SettingsStore.cpp:297, TransformStore.cpp:527, StatsStore.cpp:426, HistoryStore.cpp:128,
  ApiKeyStore.cpp:153, WriteAtomic:100); fsync of the tmp happens **before** the rename, the parent
  directory is synced after, a mid-write crash leaves the old file intact plus an orphan tmp, and
  SettingsStore/TransformStore/ApiKeyStore copy the live primary to .bak before the rename
  (SettingsStore.cpp:302-310, TransformStore.cpp:532-536, ApiKeyStore.cpp:158-171). Stale-tmp safety
  pinned by test_settings.cpp:169-185.
- **History growth limits/rotation:** age + count pruning at construction and on every 100th append
  (HistoryStore.cpp:76-86, 153-156), per-line JSONL recovery skips corrupt lines and keeps loading
  (58-72, pinned by test_history.cpp:130), compaction short-write protection keeps the old file
  (116-125, R29-1), `history_max_entries`/`history_max_age_days` are clamped by the schema (10-100000 /
  1-3650). Clean.
- **ApiKeyStore / key handling (README "environment only, never config.json, never logged"):** verified —
  live key acquisition is `std::getenv` only (main.cpp:397,446 via `ApiKeyEnvFor`, ConsentGate.cpp:13-15);
  `ApiKeyStore` (the only file-backed key store) has **zero** production callers on this branch
  (grep-verified; only its own .h/.cpp), BuildSchema contains no key-shaped entries, and packaging/config.json
  carries no key material. `ApiKeyStore` itself never logs, and applies chmod 0600 to tmp, .bak and the
  final file (ApiKeyStore.cpp:142,164,180). Provider-side logging goes through Redact (pinned by
  tests/secrets_redaction_test.cpp); SttRouter logs only the error category (SttRouter.cpp:47).
- **PathResolver / XDG:** `GetDataDir` honors `LWF_HOME`, then `XDG_DATA_HOME`, then `$HOME/.local/share`
  (XDG default), chmods the data dir 0700 (os/DataDir.cpp:54-78); `ResolveDataPath` prefers data dir →
  exe dir → as-is, `lexically_normal` on join, symlink-following `exists()` — no quirk found; pinned by
  test_settings.cpp:233-254. `/proc/self/exe` for the exe dir is symlink-correct (DataDir.cpp:91-98).
- **ConfigManager vs SettingsStore (two sources of truth?):** no — ConfigManager is a thin delegate
  facade over a unique_ptr'd SettingsStore with no duplicated defaults or keys; the schema in
  SettingsStore is the single source of truth for values, types, ranges and hot_apply (verified
  ConfigManager.cpp in full; the former kLinuxLiveKeys mirror was already removed, kink 3).
- **Recursion in transforms/snippets:** `TransformManager::ExecuteTransform` is a single-pass
  `{text}` fill + LLM call on a worker (TransformManager.cpp:100-110) — no recursion possible
  (duplicate names/prompt shapes validated at load, 57-72). `SnippetStore::Expand` "contains" mode
  resumes the search after the inserted expansion (SnippetStore.cpp:200), so a self-containing snippet
  cannot loop, and cross-entry cycles terminate after one pass per entry. This is the exact idiom
  PersonalDictionary::Enforce lacks (W02-1).
- **StatsStore (beyond the pinned N-2):** 730-day eviction (442-455), negative-value clamping on load and
  record (319-342, 189-195), generation advances only on successful persist (209-211, pinned by
  test_statsstore.cpp:383), thread-safety pinned (266). Clean.
