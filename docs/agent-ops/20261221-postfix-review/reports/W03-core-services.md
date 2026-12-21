# W03 core services — post-fix review (2026-12-21)

Scope read in full: TextPipeline, WhisperText, TextDiff, SpokenCommandProcessor, DictationCleanup,
ProviderRouter, SttRouter, RateLimiter, InjectorDecorators, Onboarding, MessageCatalog, Languages,
ErrorCode, Log, Sha256, VersionCheck, Utf8, UiBus, AppContextResolver, CrashReporter, Redact.h,
InjectionException.h, UnavailableProviders.h, and the I*-interface headers. Cross-module paths
traced into DictationEngine.cpp, StreamingDictation.cpp, main.cpp, SnippetStore/PersonalDictionary,
stt/cloud providers, os/CrashHandler.cpp and cli/Mains.cpp where needed. Exclusions honored:
D-2/D-3/D-4/D-9/D-10/D-12 waived, PROGRESS.md DONE items, N-3.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W03-1 | P1 | bug | src/core/WhisperText.cpp:81 + src/core/DictationEngine.cpp:567-588 | WhisperText::FilterHallucinations has zero production callers — hallucination-only transcripts (`[BLANK_AUDIO]`, `(music)`, …) are injected verbatim again (the ab0493b wiring was silently removed by the ubuntu-port commit 9fd9e5b) |
| W03-2 | P1 | bug | src/core/PersonalDictionary.cpp:234-247 (reached via TextPipeline.cpp:96-97) | Dictionary replacement loop grows unboundedly when `to` contains `from` as a whole word ("email"→"my email") — engine-thread infinite loop / OOM from user-editable dictionary.json |
| W03-3 | P2 | bug | src/core/TextPipeline.cpp:97 (+ SettingsStore.cpp:60, ui/tui/SettingsMenuModel.cpp:40) | `dictionary_fuzzy` setting is dead: the only Enforce() call site hardcodes `true`; the TUI offers the toggle, nothing reads the key |
| W03-4 | P2 | doc | src/core/Log.cpp:57-65,181-187 (+ README.md:168,212-215; ui/MainWindow.cpp:844-847) | `debug_log_transcripts` is unwired end-to-end: Log::Transcript and Log::SetTranscriptLogging have no callers, so the documented behavior ("writes text to the log") can never happen; Linux TUI shows no warning either |
| W03-5 | P2 | edge | src/core/SttRouter.cpp:33-54 (+ core/StreamingDictation.cpp:117,197; README.md:186-187) | Cloud fallback is decided per Transcribe call, not per utterance: in streaming mode (default on) a cloud failure on one segment is followed by cloud retries on the next segments — contradicting the README per-utterance fallback promise |
| W03-6 | P2 | bug | src/core/DictationCleanup.cpp:132-134,145-148,189 (+ DictationCleanup.h:30-38) | preserve_sentinels_ is a plain bool written per-utterance from the engine thread (TextPipeline.cpp:81) while the WorkerQueue thread's ComposePrompt reads it — data race in the backlogged-queue case; the header's "knobs written only during startup" comment is wrong for this knob |
| W03-7 | P3 | edge | src/core/InjectorDecorators.cpp:44-46 | Hard cut at max_chunk_chars splits multibyte UTF-8 sequences — invalid-UTF-8 chunks; latent (ChunkedInjector has no production wiring, tests only) |
| W03-8 | P3 | doc | src/core/MessageCatalog.cpp:50-62 (+ main.cpp:1055, DictationEngine.cpp:509, os/LinuxHotkeyListener.cpp:86-90) | Catalog rows E-11/E-12/E-13 have no surface; the crash notice, too-short status and X-loss exit each hardcode different wording, contradicting MessageCatalog.h:4-9 ("Every row is used by at least one surface") |

## Detail

### W03-1 (P1, bug) — Hallucination filter unwired; markers injected verbatim
**What.** `WhisperText::FilterHallucinations` / `IsOnlyHallucination` (src/core/WhisperText.cpp:62-86)
are defined and unit-tested (tests/whisperfilter_test.cpp) but a repo-wide grep finds **no production
call site** — only the definition and the test. The transcript flows raw from STT into the engine:
one-shot `raw = stt_.Transcribe(pcm)` (DictationEngine.cpp:547), streaming `streamer_->Finish(...)`
(DictationEngine.cpp:536), both consumed unfiltered by the command-mode branch
(`command_->Run(raw, 8000)`, DictationEngine.cpp:573) and the text pipeline
(`pipeline_.Process(raw)`, DictationEngine.cpp:588). A marker-only transcript ("[BLANK_AUDIO]",
"(music)", "[silence]", "…") therefore survives every pipeline stage (no stage inspects markers) and
is injected literally; the `final_text.empty()` guard at DictationEngine.cpp:596 never fires.
LocalWhisperProvider concatenates whisper segment text verbatim with no no-speech filtering
(src/stt/LocalWhisperProvider.cpp:139-147), so the marker does reach this path.
**Why.** This is a regression, not a never-built feature: commit ab0493b ("wire hallucination filter
into engine; token-aware blank-audio", 2026-11-08) added `raw = WhisperText::FilterHallucinations(raw);`
to DictationEngine and a token-aware WhisperText; the wholesale ubuntu-port commit 9fd9e5b
(2026-11-21) removed that line (git show 9fd9e5b, hunk `@@ -612,19 +420,12`) and replaced
WhisperText.cpp with the older whole-string-only version that is in the tree today. The two plan docs
(docs/plans/2026-11-08-blank-audio-filter.md, 2026-11-08-mic-blank-audio-token-filter.md) document the
original symptom ("Saying 'hello' on mic injects literal `[BLANK_AUDIO]`") and claim "Status: done" —
that status no longer describes this branch. Not covered by any PROGRESS.md DONE row (grep clean).
**Suggested fix.** Re-add the filter at the single seam after `raw` is finalized and before the
command-mode/pipeline branches, i.e. after the cancel check at DictationEngine.cpp:561:
`raw = WhisperText::FilterHallucinations(raw);` (+ `#include "core/WhisperText.h"`). Optionally
re-land the token-aware WhisperText from ab0493b so joined/double markers in streaming output are
also caught (the plan doc's residual analysis). **Confidence: high** (grep + git-history verified;
engine path read end-to-end).

### W03-2 (P1, bug) — Dictionary replacement loop can grow unboundedly
**What.** `PersonalDictionary::Enforce` runs each replacement in an unbounded
`for(;;)` loop that always restarts its search from position 0
(src/core/PersonalDictionary.cpp:234-247). When a replacement's `to` contains its own `from` as a
whole word (e.g. `{"from": "email", "to": "my email"}`, or `{"from": "acct", "to": "acct number"}`),
every iteration re-matches the `from` inside the just-inserted `to` and inserts another copy:
"email hello" → "my email hello" → "my my email hello" → … The `result == out` guard at :242 only
stops idempotent (case-fixing) replacements; it cannot stop growth. Result: infinite loop with
unbounded string allocation on the engine worker thread (TextPipeline::Process →
`dictionary_->Enforce(cleaned, true)`, TextPipeline.cpp:96-97, runs in DictationEngine::Run) —
dictation hangs forever and memory climbs until the OOM killer.
**Why.** dictionary.json is the documented user-editable surface (README.md:170-172: "dictionary and
snippets in dictionary.json"), and Load() (:114-125) does not validate replacements. The sibling
store got the equivalent guard right: SnippetStore::Expand "contains" mode advances
`search_from = pos + entry.expansion.size()` (SnippetStore.cpp:200) precisely so an expansion can
never be re-matched; the dictionary loop lacks any such advance.
**Suggested fix.** Track the scan position like SnippetStore does — replace the inner loop with a
`search_from` that is advanced past the inserted `to` on each iteration (PersonalDictionary.cpp:235-246);
optionally also reject self-containing replacements at Load() time with a warning, mirroring the
snippet warning style. **Confidence: high** (loop traced step-by-step; no test covers a `to ⊇ from`
case — tests/test_dictionary.cpp:108-111 only uses non-overlapping pairs).

### W03-3 (P2, bug) — `dictionary_fuzzy` setting has no consumer
**What.** The schema defines `dictionary_fuzzy` (Bool, default true, restart-only;
src/core/SettingsStore.cpp:60), the TUI offers it under "Cleanup & commands"
(src/ui/tui/SettingsMenuModel.cpp:40), but the only production call to Enforce hardcodes the flag:
`cleaned = dictionary_->Enforce(cleaned, true);` (src/core/TextPipeline.cpp:97). A repo-wide grep for
`dictionary_fuzzy` finds only the schema entry and the TUI listing — nothing reads it, so switching
it off (TUI shows "[restart]") has no effect even after a restart: the fuzzy edit-distance-1 path
(PersonalDictionary.cpp:264-277) always runs.
**Why.** The fuzzy pass rewrites distance-1 words ≥6 bytes in every dictated text whether the user
asked for it or not; a dead setting that the TUI presents as editable is a truthfulness defect of the
same class the burndown waves were closing (cf. R17-3 reserved-key hiding for use_remote).
**Suggested fix.** Either plumb the flag: `PersonalDictionary::SetFuzzy(bool)` set at daemon startup
(main.cpp:1014-1015, after `dictionary.Load`) and read in Enforce, changing TextPipeline.cpp:97 to
pass the stored state — or hide the key from the TUI via the existing IsReservedUnwiredKey mechanism
(SettingsMenuModel.cpp:53-55) until it is wired. **Confidence: high** (grep-verified no consumer).

### W03-4 (P2, doc) — `debug_log_transcripts` documented behavior does not exist
**What.** README.md:168 documents "`debug_log_transcripts` … WARNING: write dictated text to the
local log" and README.md:212-215 says "…`debug_log_transcripts` writes text to the log and the UI
warns when it is on". In the code, `Log::Transcript` (src/core/Log.cpp:181-187) and
`Log::SetTranscriptLogging` (Log.cpp:57-61) have **zero callers** anywhere in src/ — nothing ever
logs transcript text, and nothing ever enables the flag, regardless of the setting. The Windows GUI
does render the warning line (ui/MainWindow.cpp:844-847); the Linux TUI shows only a generic
on/off row in the "History & privacy" group (ui/tui/SettingsMenuModel.cpp:42-44) with no warning.
The README strace/privacy claims (no transcript text in logs; `report` redacts the log tail,
FR-14) still hold — in fact trivially, since transcripts can never reach lwf.log today.
**Why.** A documented, UI-exposed privacy switch that silently does nothing is a doc/UX defect even
though the failure direction is privacy-safe. (Minor companion: `Log::TranscriptLogging()`
(Log.cpp:63-65) reads the bool without the state mutex while `SetTranscriptLogging` writes under it —
latent TSan race if ever wired.)
**Suggested fix.** Wire it: at daemon startup `Log::SetTranscriptLogging(config.Store().GetBool("debug_log_transcripts"))` (main.cpp, near the other log setup) and call `lwf::Log::Transcript(entry.text)` from the dictation-result sink (DaemonBridge::OnDictationResult, main.cpp:121) — plus a TUI warning row matching MainWindow's. Or delete the key + README row if the feature is not wanted. **Confidence: high** (grep-verified zero callers on both symbols).

### W03-5 (P2, edge) — Per-segment cloud re-decision in streaming contradicts the README fallback promise
**What.** README.md:186-187: "When a cloud request fails … that utterance falls back to local
Whisper; local is never upgraded to cloud mid-utterance." `SttRouter::TranscribeWithPrompt`
(src/core/SttRouter.cpp:33-54) re-evaluates `CloudAllowed()` and tries cloud first on **every call**,
with no per-utterance memory. In streaming mode (default on, SettingsStore.cpp:66) one physical
utterance produces one TranscribeWithPrompt per committed segment (StreamingDictation.cpp:197) plus
one for the tail (StreamingDictation.cpp:117). If cloud fails on segment k (auth, rate limit,
timeout), segment k+1 is transcribed by cloud again — a local→cloud transition mid-utterance, and
the utterance as a whole did not stay on local.
**Why.** The one-shot path (single Transcribe call per utterance, DictationEngine.cpp:547) honors the
promise; only the streaming split breaks it. Reachability today: the Linux daemon pins
`stt_routing.provider = "local"` and passes `cloud = nullptr` (main.cpp:991-995), so it is dormant
on this branch; the Windows app constructs the router with a real cloud provider (main.cpp:450) and
uses the same engine/streaming code, where it is live.
**Suggested fix.** Give the router an utterance-scoped latch: e.g. a `BeginUtterance()` /
generation counter the engine resets in BeginCapture (DictationEngine.cpp:444-467) and SttRouter
consults ("cloud already failed this utterance → local for the rest"), or have StreamingDictator
ask the router once per Begin() and pass the decision down. Update README wording if per-segment
retry is judged acceptable. **Confidence: high** on the code behavior (call path read end-to-end);
medium on which behavior the product intends.

### W03-6 (P2, bug) — Unsyn­chronized `preserve_sentinels_` across engine and worker threads
**What.** `DictationCleanup::SetPreserveSentinels` writes a plain `bool preserve_sentinels_`
(src/core/DictationCleanup.cpp:132-134) on the engine thread — it is called per utterance from
`TextPipeline::Process` (TextPipeline.cpp:80-83). The reader is `ComposePrompt` (:145-148), which
runs **on the WorkerQueue thread** inside the packaged task lambda (:188-189,
`llm_->Process(trimmed, ComposePrompt(trimmed))`). In the normal flow the Submit→dequeue mutex edge
orders write-before-read; but on the timeout path Process returns while the old task may still be
running (:193-196, the deliberate 3 s escape), so a later utterance's `SetPreserveSentinels` store can
overlap a still-queued task's `ComposePrompt` load — a C++ data race (benign on x86 in practice, UB
by the standard, TSan-visible). The class comment (DictationCleanup.h:30-33) claims "The other knobs
are written only during startup, before the engine thread exists" — that is true for
min_words_/timeout_ms_/prompt_addendum_ (verified: SetMinWords/SetTimeoutMs only at main.cpp:384-385,
1030-1031; SetPromptAddendum has no callers at all) but false for preserve_sentinels_, so the
documented safety argument does not cover it. This is the same P1-5 race class the team fixed for
`aggressive_`, `enabled_`, snippet `mode_` and `inject_delay_ms_` (main.cpp:1149-1156 documents
exactly that list — this knob is missing from it).
**Suggested fix.** Make `preserve_sentinels_` a `std::atomic<bool>` (store in the setter, load in
ComposePrompt), mirroring `enabled_` (DictationCleanup.h:34,38); fix the comment.
**Confidence: medium-high** (structural race verified by reading both threads' paths; the window is
narrow and needs a backlogged/hung cleanup task).

### W03-7 (P3, edge) — ChunkedInjector hard-cut can split a UTF-8 sequence
**What.** `ChunkedInjector::Split` falls back to `cut = start + max_chunk_chars`
(src/core/InjectorDecorators.cpp:44-46) when no ASCII whitespace is found in the window — a byte
count, with no UTF-8 boundary adjustment. A >4000-byte predominantly non-ASCII dictation (or any
unbreakable run containing multibyte characters) would be injected as chunks containing truncated
multibyte sequences (invalid UTF-8 / replacement characters at every boundary). The repo already has
the right helpers (Utf8::TrailingPartialLength / IsContinuation, src/core/Utf8.cpp:5-52) used by
WindowsClipboardInjector (:33,197) — this file just doesn't use them.
**Why.** Latent today: ChunkedInjector has no production wiring (only tests/test_chunked.cpp, which
asserts ASCII behavior only). It becomes a live data-corruption bug the moment anyone wires it for
clipboard-size limits.
**Suggested fix.** Before committing to a hard cut, back `cut` up while `(byte & 0xC0) == 0x80`
(≤3 bytes) so the chunk never ends mid-sequence; the ≤3-byte overshoot of the nominal cap is
harmless. **Confidence: high** on the code (latent impact).

### W03-8 (P3, doc) — Catalog rows E-11/E-12/E-13 bypassed by hardcoded user-facing strings
**What.** MessageCatalog.h:4-9 states every E-01..E-15 row is "used by at least one surface". Rows
with no surface found: **E-11** (recording too short — the engine path hardcodes
`sink_.OnStatus("tap ignored: recording too short")`, DictationEngine.cpp:509), **E-12** (previous
crash — the daemon-start notification hardcodes a *different* message,
`bridge.OnError(ErrorCode::Unknown, "The daemon stopped unexpectedly - see logs")`, main.cpp:1055,
instead of E-12's "…The report is at PATH."), **E-13** (X server lost — the actual X-loss path
exits with its own text, os/LinuxHotkeyListener.cpp:86-90, and the "Reconnecting / automatic, if it
fails 5 times" next-step describes in-process auto-reconnect that is explicitly deferred, P2-11).
The catalog test pins the set (Count==15) but not per-row usage, so the three stay invisible.
**Why.** Same-code-different-words across surfaces is exactly what the catalog exists to prevent
(header comment); the E-12 case is user-visible at every daemon restart after a crash.
**Suggested fix.** Route main.cpp:1055 through `lwf::catalog::FormatForNotification` / `Find("E-12")`
with the report path interpolated, wire E-11 into the too-short status, and either implement the
reconnect promise or align E-13's text with the exit-with-86 reality (and correct the
MessageCatalog.h claim). **Confidence: high** (usage grep end-to-end).

## Verified-clean areas

- **TextPipeline stage ordering / empty transcript**: order is normalize → spoken-command sentinels
  → LLM cleanup (with sentinel-preservation hint + count-mismatch revert to pre-cleanup text,
  TextPipeline.cpp:88-94) → sentinel expansion → dictionary → snippets → NormalizeLines. An empty
  transcript degenerates to `""` at every stage (cleanup returns trimmed below min_words,
  dictionary/snippets no-op on empty) and the engine then takes the "nothing to inject" guard
  (DictationEngine.cpp:596-601). No stage corrupts another's sentinel output: the count check
  reverts mangled LLM output, and expansions/dictionary/snippets operate after sentinels are gone.
  The only order-sensitive quirk found (dictionary running before snippets means a fuzzy dictionary
  rewrite can affect a whole-utterance snippet match) is defensible design, not corruption.
- **SpokenCommandProcessor parsing edges**: conservative mode matches only whole punctuation
  segments (test-pinned), aggressive mode uses whole-word boundaries with correct word-char checks;
  "scratch that" wipe-everything-before-it semantics is test-pinned (tests/test_spoken.cpp:91-107);
  `CountSentinels` counts unique sentinel tokens (none is a substring of another, verified against
  the kCommands table); quote/bullet attachment logic handles spaces on both sides; ASCII-only
  lowering keeps multibyte bytes intact so boundaries next to UTF-8 text behave conservatively.
- **Utf8 boundary safety (the utility itself)**: `TrailingPartialLength`/`TrimTrailingPartial`
  correctly classify lead-only, truncated 2/3/4-byte tails and all-continuation tails
  (src/core/Utf8.cpp:30-60, used by WindowsClipboardInjector for clipboard buffer ends);
  `NormalizeNewlines`/`NewlinesToCrlf` are byte-correct. (The one boundary gap found is
  ChunkedInjector, W03-7.)
- **Redact coverage (README privacy promises, verified at call sites)**: all four provider key
  headers are covered by `IsSensitiveHeaderName` — Muse/OpenRouter `Authorization`, ElevenLabs
  `xi-api-key` (ElevenLabsContract.h:9), Gnani `X-API-Key-ID` → lowered `x-api-key-id`
  (GnaniContract.h:9), plus `cookie`; every `attempt.detail` producer in all three cloud providers
  applies both `RedactAuthValues` and `RedactSecret(..., api_key)` (GnaniProvider.cpp:91,102,127;
  MuseProvider.cpp:104,115,140; ElevenLabsProvider.cpp:92,103,128; OpenRouterProvider.cpp:177),
  matching the ISttProvider.h:53 "must already be redacted" contract. `report` redacts the log
  tail with history phrases (cli/Mains.cpp:319-334, FR-14).
- **VersionCheck network behavior**: no production caller anywhere (kLatestJsonUrl/
  EvaluateLatestJson referenced only from tests) — the update check is inert, so the README
  privacy promise ("no network except model downloads and opted-in cloud STT") holds. The module
  itself is careful: https-only URL split, https-only asset URLs, hard-coded releases-page
  fallback, garbage-tolerant semver compare, all test-pinned.
- **Sha256**: standard, correct padding arithmetic (55-bs / +64 branch verified), correct
  big-endian digest, streaming file read with gcount handling — matches the usage
  (model install hash gate).
- **RateLimiter**: mutex-guarded per-ErrorCode window with implicit reset after the window elapses;
  sole consumer is the Windows tray notifier (single-threaded UI), where the semantics (one toast
  per 10 s per error) fit; map size bounded by the ErrorCode enum.
- **ProviderRouter**: try-remote-then-local per call with no local→remote upgrade; requires a local
  provider at construction (throws otherwise). (Only relevant to the deferred D-3 remote wiring.)
- **Onboarding (core module)**: ParseModelsJson skips malformed entries with warnings, flags
  hash-less entries; PlanResume's three outcomes (invalid → restart; complete+hash-ok → skip;
  partial → resume) are all consumed correctly by WindowsDownloader.cpp:129-140 — no dead ends;
  complete-file acceptance without a hash matches the README "unverified entries warn" story.
- **CrashReporter async-signal safety**: the POSIX fatal-signal handler does **not** call
  CrashReporter — it writes the crash-<ms>.txt marker itself using only async-signal-safe calls
  (open/write/close/clock_gettime, os/CrashHandler.cpp:110-148) and the path-cap arithmetic keeps
  the marker name intact; CrashReporter::WriteCrashReport (ostringstream/fstream, non-signal-safe)
  is used only from the Windows SEH filter, which mitigates the ring-buffer lock via
  RecentLinesTry's try-lock and treats open failure gracefully — an accepted platform tradeoff,
  not a POSIX-signal defect. Timestamp parsing, 20-file cap and 30-day pruning are consistent
  (crash-<ms>.txt / .seen.txt both handled).
- **UiBus seqlock**: Publish is single-writer (Windows GUI main loop, main.cpp:625), Read retries
  on odd sequence and double-fences; even/odd scheme and the 127-byte message copy are correct.
- **MessageCatalog/ErrorCode**: For() mapping is total for the codes that need rows; the fallback
  to UserMessage matches the header contract (see W03-8 for the row-usage gap).
- **Languages**: `.en.bin` suffix detection, forced-English override + warning text correct;
  whisper code list is a curated UI subset with `auto` accepted.
- **WhisperText module logic itself**: whole-string hallucination detection is correct and
  bracket/quote-tolerant (the defect is that it is unwired — W03-1).
- **TextDiff**: codepoint-aware tokenizer with safe truncated-sequence handling; LCS backtrack and
  replaced/inserted/deleted accounting correct; TransformDiffStore mutex + 40 s retention sane.
  (Memory is O(n·m) per diff, acceptable for command-mode edit sizes.)
