# Post-fix review wave — Triage (2026-12-21)

12 review agents returned 105 findings (1 P0, 6 P1, ~28 P2, ~70 P3).
Orchestrator verified the P0 at source level: `HistoryStore` ctor
(HistoryStore.cpp:26-28) calls `CompactLocked` unconditionally; the
report path constructs it with `max_entries=0, max_age_days=0`, so
cutoff = now wipes every entry and the file is rewritten empty — and
the emptied in-memory list makes the FR-14 redaction phrase collection
dead. Fix: no compaction when `enabled_==false` (a disabled store is
read-only) + defensive `<=0 means unlimited` semantics in
CompactLocked.

## Fix clusters (file-disjoint; wave A then wave B)

| Cluster | Wave | Files | Findings |
|---|---|---|---|
| FA report/doctor/status/autostart | A1 (solo, builds) | src/cli/Mains.cpp, Doctor.cpp, StatusCommand.cpp, Autostart.cpp; src/core/HistoryStore.*; src/core/MessageCatalog.*; tests/test_report_redaction.cpp (new); CMakeLists.txt (test registration only) | U1 (P0), U2, U3, U4, U5, U6, W08-3, W08-4, W08-8, U7 (status/doctor E-code decode), U9 partial, U10 partial |
| FI docs accuracy | A1 (parallel with FA; no build) | README.md, root *.md, docs/*.md (not PROGRESS, not agent-ops), scripts/check_hygiene.sh (one allowlist line) | W11-1..10, W07-3 (doc), W10-10/W11-3 (gnani_smoke refs), U7 doc surface |
| FB engine wiring | A2 | src/core/DictationEngine.*, EngineTypes.h, TextPipeline.*, SettingsStore.*, WhisperText.*, DictationCleanup.* | W01-1 (post-transcribe pre-inject cancel), W01-2 (command_timeout_ms field+use), W01-3 (min_hold on capturing release), W02-2/W03-3 (dictionary_fuzzy), W03-1 (hallucination filter rewire), W03-4 (Log::Transcript call, engine side), W03-6 (preserve_sentinels_ race), W02-5 (quiet_speech_boost schema row) |
| FC dictionary/snippet stores | A2 | src/core/PersonalDictionary.*, SnippetStore.*, DictionaryStore.* | W02-1 (self-containing loop), W02-3 (corrupt contract), W02-4 (.bak truth), W02-6 (v2 parse), W02-7 (boundary rules) |
| FD Linux OS layer | A2 | src/os/ActiveWindow.*, LinuxTextInjector.*, LinuxHotkeyListener.*, LinuxKeysym.* | W04-1 (X error guard), W04-2 (XKB group/CapsLock), W04-3 (handler scope), W04-4 (autorepeat fallback), W04-5 (out_of_range) |
| FE ncurses TUI | A2 (owns tests/test_tui_model.cpp) | src/ui/tui/* | W06-1..10 |
| FH main wiring + CMake | A2 | src/main.cpp, CMakeLists.txt, packaging/* | W01-4/W08-1 (tone feedback, TonePlayer target, mic_device), W08-2 (daemon capture degrade), W08-5 (TUI TERM gate), W07-1 (LocalProviderStack::RequestCancel), W10-3 (fetch pins), wiring of FB's new EngineSettings fields (names pinned by FB contract) |
| FF Windows layer + ImGui | B | src/os/Windows*, src/ui (non-tui) | W05-01 (P1) .. W05-16 |
| FG STT providers | B (+ src/core/SttRouter.cpp, StreamingDictation.cpp) | src/stt/** | W07-2 (cancellable Post), W03-5 (per-utterance latch), W07-4 (CRLF), W07-5 (stderr->Log), W07-6 (prompt drop log) |
| FJ CI/scripts | B | .github/workflows/*, scripts/* | W10-1 (ps1 tar gate, spec ready), W10-2 (deb libcurl), W10-4..9, W10-11..16 |
| FT tests | B | tests/* | W09-1..4 + regression coverage for A/B fixes |

## Waivers (recorded reasons)
- W03-7 ChunkedInjector UTF-8 split — latent, unwired decorator (D-4
  family); fix at GUI revival. Same for W05-16 dead
  WindowsClipboardInjector: FF deletes it if truly unreferenced.
- W01-5 GetTickCount wrap — real but 49.7-day window, fix is trivial
  (GetTickCount64); assigned to FF, waive if MSVC leg objects.
- W03-8 MessageCatalog engine rows — deferred to wave B (FA owns the
  catalog API in A1; engine adoption after).
- W09-4 duplicate orphan test pairs — FT removes only if byte-dupes;
  renames are churn (waive the rename half).
- Items whose fix needs Windows runtime verification beyond CI
  compile stay waived with reasons unless mechanical.

## Verification bar per wave
Orchestrator: fresh Release build + full ctest (540+) + scripts/
light-gates.sh ALL GREEN before every commit; reviewer wave
(APPROVE/REJECT) per cluster after landing; rework until APPROVE.
