# W05 Windows + ImGui UI — post-fix review (2026-12-21)

Scope read in full (headers + impl): src/os/WindowsClipboardInjector.h/.cpp, WindowsDownloader.h/.cpp,
WindowsHotkeyListener.h/.cpp, WindowsTextInjector.h/.cpp, WindowsTray.h/.cpp; src/ui/MainWindow.h/.cpp,
Overlay.h/.cpp, pages/{Dictionary,History,Insights,Profiles,Snippets,Transforms}Page.h/.cpp,
theme/ThemePalette.h/.cpp, theme/ThemeStyle.h, widgets/{Buttons.cpp, Display.cpp, Overlays.h/.cpp,
Widgets.h}. Cross-checked against src/main.cpp (GUI wiring), core/HotkeyTracker.cpp, core/HotkeyBinding.cpp,
core/{Onboarding,HistoryStore,SnippetStore,DictionaryStore,AppContextResolver,UiBus}.h/.cpp,
os/WindowStyles.cpp, app_profiles.json consumers, models.json, CMakeLists.txt, ci.yml.

**Context that frames every UI finding:** the entire ImGui frontend (MainWindow, Overlay, pages, widgets)
is gated behind `LWF_GUI` (OFF by default) and documented as *not compiling at HEAD* — the Linux port
removed 14 store APIs the pages still call (CMakeLists.txt:39-53; PROGRESS.md KINK-10 row; waived under
D-4). The windows-2022 CI leg builds `lwf_tests` only (ci.yml:279-322), so no CI surface compiles the UI.
The five `src/os/Windows*.cpp` files in this scope **are** in the default WIN32 target
(CMakeLists.txt:588-604) — findings there are live. Per the known-item rules I do NOT report the
documented KINK-10 API drift itself (e.g. HistoryPage.cpp:135 `HistoryStore::NowSeconds` is private/
non-static, `store_.Path()` absent, SnippetsPage.h:63/76/84/115 `Entry::id`/`Validate`/`Upsert`/
`RemoveById` absent, TransformsPage.cpp/h `UiCommandType::StartTransform` absent, InsightsPage.cpp:88
`summary_.total_apps` absent) — UI findings below are latent (relevant at the KINK-10 revival).

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W05-01 | P1 | bug | src/os/WindowsTextInjector.cpp:298-315, 455-464 | CF_UNICODETEXT placed on the clipboard without the required null terminator (two live sites) |
| W05-02 | P2 | bug | src/os/WindowsTray.cpp:242-248, 125-128 | NotifyError permanently rewrites icon_data.uFlags to NIF_INFO; after an explorer restart ReaddIcon re-adds a callback-less, icon-less tray entry (plus cross-thread icon_data mutation) |
| W05-03 | P2 | bug | src/os/WindowsDownloader.cpp:162-188 | Resume accepts HTTP 200 when a Range header was sent and appends the full body to the .part — parity gap with the Linux D-11 200-restart defense |
| W05-04 | P2 | edge | src/os/WindowsTextInjector.cpp:369-389, 442-473 | WindowsSelectionCapture saves/restores CF_UNICODETEXT only: a user's image/file clipboard is destroyed by command-mode/transform selection capture |
| W05-05 | P3 | bug | src/os/WindowsHotkeyListener.cpp:160-182 vs 300-305 | Learn mode mutates learned_keys/learned_binding on the hook thread without tracker_mutex; BeginLearnMode can race it into UB |
| W05-06 | P3 | edge | src/os/WindowsTextInjector.cpp:234-241 | Paste-chord parser only knows ctrl/shift/insert; unknown modifiers are silently dropped ("alt+v" types a literal 'v' into the target app) |
| W05-07 | P3 | edge | src/os/WindowsTextInjector.cpp:329-339 | Detached 120 ms clipboard-restore thread treats *any* CF_UNICODETEXT as "ours" — a user copy in that window is wiped; restore failure silently leaves dictated text on the clipboard |
| W05-08 | P3 | ux | src/ui/Overlay.cpp:331-346, 437-440 | Attention hover message vanishes when the cursor moves off the 10 px-inflated dot onto the message text itself |
| W05-09 | P3 | ux | src/ui/Overlay.cpp:52-68, 498-516 | Work area is SPI_GETWORKAREA (primary monitor only) and drag positions are clamped into it — the badge cannot be moved to a secondary monitor |
| W05-10 | P3 | ux | src/ui/MainWindow.cpp:666-671 | Model-path input reloads from settings whenever the buffer is empty: a cleared field snaps back to the stored path and never reflects external changes |
| W05-11 | P3 | edge | src/ui/pages/SnippetsPage.h:97-120 | A second pending delete overwrites the first pending_entry — the first delete's Undo is lost (DictionaryPage commits the previous pending first) |
| W05-12 | P3 | bug | src/os/WindowsTray.cpp:225-235 | If the tray window creation failed, Stop() posts nothing and join() blocks forever on the GetMessageW loop |
| W05-13 | P3 | edge | src/os/WindowsTray.cpp:106-123 | TrackPopupMenu is not followed by the WM_NULL dismissal fix (Raymond Chen KB135238 pattern): the menu can fail to dismiss/re-open on the next click |
| W05-14 | P3 | edge | src/os/WindowsTray.cpp:146-166 | Autostart::SetEnabled first writes an empty REG_SZ Run value, then overwrites — a second-write failure leaves a permanently broken autostart that IsEnabled() reports as enabled |
| W05-15 | P3 | bug | src/os/WindowsDownloader.cpp:176-185 | WinHttpQueryHeaders' return value is unchecked in Download; on failure the status string is read from uninitialized stack memory |
| W05-16 | P3 | nit | src/os/WindowsClipboardInjector.cpp:73-97 (+ dead symbols elsewhere) | Dead WindowsClipboardInjector lacks the handle-format guard its live sibling has (GlobalLock on GDI handles / dangling CF_METAFILEPICT) plus other never-wired code |

## Detail

### W05-01 — CF_UNICODETEXT on the clipboard is not null-terminated (P1, bug)
**What:** `InjectViaClipboard` allocates `GlobalAlloc(GMEM_MOVEABLE, wide_length * sizeof(wchar_t))`
(WindowsTextInjector.cpp:298), writes exactly `wide_length` characters via `MultiByteToWideChar(...,
target, wide_length)` (WindowsTextInjector.cpp:311-312) and hands the handle to
`SetClipboardData(CF_UNICODETEXT, handle)` (WindowsTextInjector.cpp:315). There is no trailing
`L'\0'` and `GMEM_MOVEABLE` memory is not zero-initialized (only `GMEM_ZEROINIT` promises that), so the
byte(s) after the text are heap garbage. The identical pattern is in
`WindowsSelectionCapture::RestoreClipboard` (WindowsTextInjector.cpp:451-464). The dead
`WindowsClipboardInjector` and the multi-format `RestoreClipboardFormats` helper both do it correctly
(`(size + 1) * sizeof(wchar_t)`, WindowsClipboardInjector.cpp:230; restore of captured bytes includes
the original terminator), which isolates the two live sites as the outliers.
**Why:** CF_UNICODETEXT is specified as a null-terminated UTF-16 string; consumers that read until
`L'\0'` (classic `lstrlenW`-based readers, system format synthesis) can pick up trailing garbage or
over-read the block. This is the primary injection path — `main.cpp:332` wires `WindowsTextInjector`
into the engine, so every clipboard-mediated dictation lands on this code.
**Suggested fix:** allocate `wide_length + 1` wchars and write the terminator at both sites
(WindowsTextInjector.cpp:298, 455-456), matching WindowsClipboardInjector.cpp:230.
**Confidence:** high (contract violation verifiable from the code; consequence severity is consumer-dependent).

### W05-02 — NotifyError breaks the explorer-restart tray recovery (P2, bug)
**What:** `Impl::Start` fills `icon_data` once with `uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP`
(WindowsTray.cpp:191-208). `NotifyError` sets `data.uFlags = NIF_INFO` (WindowsTray.cpp:243) and never
restores the flags. `ReaddIcon` — the TaskbarCreated handler that re-registers the icon after an
explorer restart (WindowsTray.cpp:210-221, 125-128) — then calls `NIM_ADD` with `uFlags == NIF_INFO`:
no icon (NIF_ICON unset), no callback message (NIF_MESSAGE unset), no tooltip. After one error balloon
+ an explorer restart, the tray icon is invisible and dead (no left-click settings, no right-click
menu) until app restart. Secondary observations in the same struct: `NotifyError` is called from the
engine worker thread (`EngineBridge::OnError` → `tray_.NotifyError`, main.cpp:98-125) and mutates
`icon_data` concurrently with the tray thread's `ReaddIcon`/`WM_DESTROY` uses — `Impl::mutex`
(WindowsTray.cpp:41) is declared and never locked anywhere; and the UTF-8→wide conversion
`std::wstring(detail.begin(), detail.end())` (WindowsTray.cpp:244) is byte-per-char, so any non-ASCII
detail turns into mojibake in the balloon.
**Why:** focus item "tray icon lifecycle (explorer restart, icon leaks)"; the TaskbarCreated plumbing
exists and works until the first balloon notification permanently poisons the flags.
**Suggested fix:** use a separate NOTIFYICONDATAW for the balloon or restore
`uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP` after NIM_MODIFY (WindowsTray.cpp:243-248); guard
`icon_data` with the existing `Impl::mutex`; use MultiByteToWideChar for the detail text.
**Confidence:** high.

### W05-03 — Resume + range-ignoring server corrupts the .part (P2, bug)
**What:** on resume, `Download` adds `Range: bytes=<offset>-` (WindowsDownloader.cpp:162-168) and then
accepts both 200 and 206 (WindowsDownloader.cpp:182-185) while opening the .part in append mode
(`std::ios::app`, WindowsDownloader.cpp:188). A server that ignores Range and answers 200 sends the
full body, which is appended to the existing .part. With a pinned sha256 (all four models.json entries
are pinned) the hash gate then fails (WindowsDownloader.cpp:213-220) — a guaranteed wasted full
download, then a from-zero restart next attempt; for a user-added unpinned entry the concatenated file
is silently promoted to the destination (only a "downloaded without verification" warning,
WindowsDownloader.cpp:221-223). 416 is not accepted at all, so resume-at-EOF corners throw
"unexpected status 416" instead of routing to the hash gate. The wave-3 D-11 fix
(docs/agent-ops/20261221-deferred-burndown/SUMMARY.md) built exactly this recovery —
PlanResumeRecovery, 200-on-resume → truncated restart, 416 → sha-gate — but only wired it into
LinuxDownloader.cpp (LinuxDownloader.cpp:77-105, 370-397); the Windows path has none of it.
**Why:** parity gap on the same feature; D-12 (session reuse) is waived, this is the resume state
machine, not session reuse.
**Suggested fix:** when `existing_bytes > 0`, treat a 200 answer as "server ignored Range" — truncate
and restart from byte 0 (mirror LinuxDownloader.cpp:390-397); route 416 through the PlanResume
verify path instead of the generic error (WindowsDownloader.cpp:182-185).
**Confidence:** high.

### W05-04 — Selection capture destroys non-text clipboard content (P2, edge)
**What:** `WindowsSelectionCapture::CaptureSelection` snapshots only `CF_UNICODETEXT`
(WindowsTextInjector.cpp:374-387) into `saved_clipboard_`, then sends Ctrl+C (which overwrites the
clipboard), and `RestoreClipboard` does `EmptyClipboard()` (WindowsTextInjector.cpp:450) followed by a
text-only restore (WindowsTextInjector.cpp:451-471). If the user's clipboard held an image or anything
without CF_UNICODETEXT, `saved_clipboard_` is empty, `wide_size == 0`, and the restore leaves the
clipboard *empty* — the user's copied image/file is gone. This runs on every command-mode
(`main.cpp:469-470`, CommandModeController) invocation.
**Why:** live user-visible data loss on an opt-in path; the sibling multi-format save/restore
machinery exists in the same file (`CaptureClipboardFormats`/`RestoreClipboardFormats`,
WindowsTextInjector.cpp:38-104, guarded against GDI-handle formats) but is not used by the selection
capture.
**Suggested fix:** have `CaptureSelection` use `CaptureClipboardFormats()`/`RestoreClipboardFormats()`
(pairing the existing save/restore), or at minimum restore the formats the injector itself saves.
**Confidence:** high (code path fully read; an agent-ops studio review previously disclosed this as a
known limitation of the live seam).

### W05-05 — Learn-mode state race between hook thread and UI thread (P3, bug)
**What:** `HandleLearnMode` runs on the low-level-hook thread and mutates `learned_keys`
(push_back, WindowsHotkeyListener.cpp:167-169) and `learned_binding` (assign, :175) **without**
`tracker_mutex`. `BeginLearnMode` takes the mutex and clears `learned_keys` (WindowsHotkeyListener.cpp:
300-305); `TryTakeLearnedBinding` reads `learned_binding` under the mutex (:307-318). Re-entering learn
mode while a key press is being processed on the hook thread is a std::vector/string data race (UB).
The `learned_ready` release/acquire chain makes the normal single-session flow safe, so the window is
narrow (restart learn while keys are in flight), but the invariant is broken by construction.
**Suggested fix:** take `tracker_mutex` in `HandleLearnMode` (lock hold is tiny — it already runs
inside the hook callback which takes the same mutex on the DispatchKey path), or double-buffer via
atomics.
**Confidence:** high on the race existing; low likelihood of practical hits.

### W05-06 — Paste-chord parsing silently drops unknown modifiers (P3, edge)
**What:** `PasteChord` lowercases the profile string and does `find("ctrl") / find("shift") /
find("insert")` (WindowsTextInjector.cpp:234-241). No `alt`, no `win`, no validation, no warning. A
profile chord like `"alt+v"` (a legitimate paste chord in some terminal apps; app_profiles.json is a
user-editable per-app file per README "Paste chords") resolves to neither ctrl nor shift nor insert →
the function sends a **bare 'V' keypress** (WindowsTextInjector.cpp:241, 252-255) — i.e. it types "v"
into the target app instead of pasting. `"ctrl+alt+v"` silently degrades to ctrl+v.
**Why:** focus item "AltGr/paste chord per app_profiles.json"; built-in profiles only use ctrl+v /
ctrl+shift+v (AppContextResolver.cpp:120-148), so only user-authored profiles hit it — but nothing
tells the user their chord was not honored.
**Suggested fix:** parse the chord token-by-token against a known key/modifier set (HotkeyBinding's
parser already exists), and log a warning for unrecognized tokens instead of falling through to a bare
keypress (WindowsTextInjector.cpp:234-241).
**Confidence:** high on behavior; medium on real-world frequency.

### W05-07 — 120 ms restore heuristic can wipe a fresh user copy (P3, edge)
**What:** after the paste chord, a detached thread sleeps 120 ms, then decides "ours_still" is true if
`GetClipboardData(CF_UNICODETEXT) != nullptr` — i.e. if ANY unicode text is on the clipboard
(WindowsTextInjector.cpp:329-339). If the user copied something else inside that 120 ms window, their
fresh copy is overwritten by the restore of the pre-dictation clipboard. Conversely, if
`OpenClipboard` fails at that moment (single attempt), the restore silently never happens and the
dictated text stays on the user's clipboard (privacy-adjacent; the tone/profiles context assumes the
clipboard is scrubbed).
**Suggested fix:** compare `GetClipboardSequenceNumber()` against the sequence captured right after
`SetClipboardData` (the canonical ownership test), and retry/notify on restore failure.
**Confidence:** high on the code path; narrow timing window.

### W05-08 — Attention message disappears under the cursor (P3, ux)
**What:** the attention message renders only while `hovered_` is true (Overlay.cpp:437-440), and
`hovered_` is `IsItemHovered() || dragging_` on the dot-sized InvisibleButton (Overlay.cpp:346-347);
the pass-through zone is the dot rect inflated by `mini_hover_inflate = 10 px` (Overlay.cpp:331-342,
ThemePalette.h:113). The message box, however, starts 22*scale px below the dot top and extends ~48 px
further (Overlay.cpp:547-556) — outside both the hover zone and the button. Moving the cursor from the
dot down onto the message text flips pass-through back on and drops `hovered_`, so the message the user
is trying to read vanishes (and clicks pass through it).
**Suggested fix:** treat the whole window area below the dot (message rect) as part of the hover zone
while in Attention state, or keep pass-through off for the full window during Attention.
**Confidence:** high (geometry from code).

### W05-09 — Badge is confined to the primary monitor (P3, ux)
**What:** `PrimaryWorkArea()` uses `SPI_GETWORKAREA`, which on Windows is the **primary** monitor's
work area (Overlay.cpp:52-68). All drag positions pass through `OverlayModel::ClampPosition`, which
clamps into that rect (Overlay.cpp:498-516; OverlayModel.cpp:72-81). On a multi-monitor system the
badge snaps back at the primary's edge and can never be docked on a secondary monitor. The DPI side is
handled (per-window content-scale callback, Overlay.cpp:198-204, 275-280). `SetWorkArea` exists as an
override (Overlay.h:44-46) but no caller wires it (main.cpp never calls it).
**Suggested fix:** derive the work area from the monitor that contains the badge (MonitorFromWindow /
EnumDisplayMonitors via GLFW) and clamp per-monitor; the override API can stay for tests.
**Confidence:** high.

### W05-10 — Model-path field snaps back and goes stale (P3, ux)
**What:** the Speech page reloads `model_path_buffer_` from settings only when the buffer is empty
(`if (model_path_buffer_[0] == '\0')`, MainWindow.cpp:666-669). Consequence 1: a user who clears the
field sees it instantly repopulated with the stored path on the next frame (the edit is undone;
select-all + retype is the only way to replace a path). Consequence 2: any change to
`whisper_model_path` made outside this widget (another window of the app, wizard, hand-edited
config.json) never shows — the buffer is a one-way snapshot.
**Suggested fix:** refresh the buffer when the widget is not active (`IsItemActive() == false` and no
pending edit), the standard ImGui idiom for external-state-backed inputs; or read the setting each
frame and only write through on deactivate.
**Confidence:** high on behavior; moderate on impact.

### W05-11 — Second snippet delete discards the first Undo (P3, edge)
**What:** `SnippetsPage`'s `RequestDelete` overwrites `state.pending_entry` when a delete is already
pending (SnippetsPage.h:97-120 — the entry is removed from the store immediately, and a new
`RequestDelete` simply replaces `pending_entry`). Deleting two rows in quick succession leaves only the
second row's undo toast; the first row can no longer be restored (5 s window, then
`CommitExpiredPending` drops it entirely, SnippetsPage.h:122-129). The DictionaryPage sibling handles
exactly this case by committing the previous pending delete before starting a new one
(DictionaryPage.h:236-245).
**Also noted:** `SyncBuffers` (SnippetsPage.h:243-260) truncates at a byte cap without the UTF-8
boundary back-off that DictionaryPage's `CopyToBuffer` has (DictionaryPage.cpp:24-37) — a >16 KB
expansion with multibyte text at the cut point saves a broken tail.
**Suggested fix:** mirror the dictionary pattern (commit previous pending before accepting a new one);
apply the UTF-8 boundary back-off in `SyncBuffers`.
**Confidence:** high (both files read side by side).

### W05-12 — Tray Stop() can hang forever if the tray window failed to create (P3, bug)
**What:** if `CreateWindowExW` fails in the tray thread (WindowsTray.cpp:187-189), `impl_->window`
stays nullptr but the message loop still runs (GetMessageW blocks, WindowsTray.cpp:213-221). `Stop()`
posts WM_CLOSE only `if (impl_->window != nullptr)` (WindowsTray.cpp:229-231) — with a null window
nothing is posted, nothing wakes the loop, and `thread.join()` (WindowsTray.cpp:232-234) blocks the
shutdown path indefinitely. (Note: posting to a *null* HWND would also be wrong — PostMessageW with
hWnd==NULL targets the calling thread — the fix is a posted flag + timeout, or an event object.)
**Suggested fix:** run the loop on a stoppable wait (MsgWaitForMultipleObjects on an event set by
Stop), so shutdown does not depend on the window existing.
**Confidence:** high on the path; window creation failure is rare.

### W05-13 — No WM_NULL after TrackPopupMenu (P3, edge)
**What:** `ShowContextMenu` does `SetForegroundWindow(window); TrackPopupMenu(...)` but never posts
`WM_NULL` afterwards (WindowsTray.cpp:120-122). This is the documented Windows idiom (the menu window
must be told the foreground changed); without it the classic symptom is the menu failing to dismiss on
an outside click and/or the next right-click not opening the menu until focus is jiggled elsewhere.
**Suggested fix:** `PostMessageW(window, WM_NULL, 0, 0);` immediately after TrackPopupMenu returns.
**Confidence:** high that the idiom is missing; the visible symptom is Windows-version dependent.

### W05-14 — Autostart::SetEnabled writes a transient empty Run value (P3, edge)
**What:** enabling autostart performs two registry writes: first `RegSetValueExW(..., L"\"", 0)` with
`cbData == 0` — an empty REG_SZ (WindowsTray.cpp:151-155) — then the real command
(WindowsTray.cpp:156-163). If the second write fails (or GetModuleFileNameW failed leaving an empty
command), the machine is left with an empty Run value that Windows executes as nothing at every logon
while `IsEnabled()` returns true (existence + type check only, WindowsTray.cpp:132-144).
**Suggested fix:** build the command string first and write once; on failure, delete the value back.
**Confidence:** high; low impact.

### W05-15 — Unchecked WinHttpQueryHeaders reads uninitialized stack (P3, bug)
**What:** in `Download`, the status-code query result is ignored
(WindowsDownloader.cpp:176-181 — no `if (!WinHttpQueryHeaders(...))` guard, unlike
`QueryRemoteSize`, which does check, WindowsDownloader.cpp:105-109). On failure, `status_code[16]` is
uninitialized and `std::wstring status(status_code)` scans for a terminator through garbage before the
!= "200"/"206" check. Related diagnosability gap (same file): no `GetLastError()` is ever captured, so
every WinHTTP failure maps to generic strings ("request failed") with no error code — the README
troubleshooting section cannot distinguish proxy/DNS/cert failures; and `WINHTTP_ACCESS_TYPE_DEFAULT_PROXY`
(WindowsDownloader.cpp:79, 144) does not pick up per-user (WinINet/PAC) proxy settings, so users whose
proxy is only configured per-user get all model downloads failing while their browser works.
**Suggested fix:** check the return like QueryRemoteSize does; thread `GetLastError()` into the
exception message; consider WinHttpGetIEProxyConfigForCurrentUser for the proxy.
**Confidence:** high on the uninitialized read; medium on proxy prevalence.

### W05-16 — Dead code with latent hazards (P3, nit)
**What:** consolidated inventory of never-called code in this scope:
- `WindowsClipboardInjector` is fully dead (0 instantiations; not in the WIN32 target_sources,
  CMakeLists.txt:588-604; documented in agent-ops). If ever revived as-is, its `SaveClipboardFormats`
  lacks the `IsDelayedRenderOrHandleFormat` guard its live sibling has (WindowsClipboardInjector.cpp:73-97
  vs WindowsTextInjector.cpp:25-36): `GlobalSize/GlobalLock` on CF_BITMAP/CF_PALETTE/CF_ENHMETAFILE
  handles is invalid, and a raw CF_METAFILEPICT byte-copy re-installs a dangling HMETAFILE; it also
  skips restoring the saved clipboard when `SetClipboardData` fails after `EmptyClipboard`
  (WindowsClipboardInjector.cpp:228-239), and carries an unused `ToWide` (WindowsClipboardInjector.cpp:32-46).
- `RequiresAltGrLayout` (WindowsHotkeyListener.cpp:51-61) is never called — the actual
  avoid_altgr_conflict logic lives in HotkeyTracker.cpp:71-76; the Windows layout probe is dead.
- `kWmAppLearnAbort` (WindowsHotkeyListener.cpp:16) is never posted — learn mode has no abort
  path short of pressing a key (all input is swallowed meanwhile, including injected events:
  HandleLearnMode ignores `LLKHF_INJECTED`).
- `WindowsTray::Impl::mutex` (WindowsTray.cpp:41) is never locked (see W05-02).
- `ProfilesPage::search_buffer_` (ProfilesPage.h:45) is never used.
**Suggested fix:** delete at the KINK-10 revival, or fix the listed hazards if any of it is revived
(the live injector is the correct template for the clipboard save/restore).
**Confidence:** high (each verified by repo-wide symbol search).

## Verified-clean areas

- **RegisterHotKey collisions: N/A by design** — the Windows hotkey layer uses a WH_KEYBOARD_LL hook on
  a dedicated message-pump thread, never RegisterHotKey (no matches in src/); LL-hook timeout risk is
  bounded: every `tracker_mutex` hold (SetCancelArmed/UpdateBindings/SetTrackerOptions/BeginLearnMode/
  TryTakeLearnedBinding) is a short in-memory op, and the hook is re-installed on session unlock and
  resume (WindowsHotkeyListener.cpp:184-212).
- **Auto-repeat suppression** — injected events are never swallowed and never feed the tracker
  (HotkeyTracker.cpp:60-63); repeats of already-down keys stay swallowed without re-triggering
  (HotkeyTracker.cpp:103-106).
- **AltGr** — the avoid_altgr_conflict logic (single-RAlt PTT + hidden Ctrl from AltGr) is implemented
  in the core tracker (HotkeyTracker.cpp:65-76) and wired from main.cpp:505; UIPI/elevation is detected
  and surfaced as InjectBlockedElevated (WindowsTextInjector.cpp:163-196, 346-349), matching the README
  Troubleshooting note.
- **Downloader certificate validation** — no WINHTTP_OPTION_SECURITY_FLAGS overrides anywhere; default
  WinHTTP cert validation is enforced in both Download and QueryRemoteSize. (Session-per-call is the
  waived D-12; not re-reported.)
- **Clipboard fallback chain structure** — clipboard-open retry with exponential backoff, EmptyClipboard
  failure paths restore saved formats or fall back to SendInput typing (WindowsTextInjector.cpp:283-293,
  354-366); delayed/handle formats are excluded from the live capture (WindowsTextInjector.cpp:25-36).
- **Dictionary page validation** — empty phrases, duplicates (case-insensitive), self-containing
  replacements, and the entry cap are all enforced in DictionaryStore::Add/Update
  (DictionaryStore.cpp:566-651); the page's undo-delete commits the previous pending delete before a new
  one (DictionaryPage.h:236-245); UTF-8-safe buffer copies (DictionaryPage.cpp:24-37).
- **History page** — search + fixed 200-row cap with an honest overflow line (HistoryPage.cpp:118-125);
  no delete UI exists, so no deletion edge cases to hide; the 2026-12-20 static-analysis CWE-457 hits on
  HistoryPage.h:23/28/32 are analyzer noise (HistoryEntry members are all default-initialized,
  HistoryStore.h:9-16).
- **ImGui ID discipline and buffers (pages/widgets)** — all row/card/button IDs are entry-id/slot/name
  suffixed (DictionaryPage.cpp:266, 313-325; SnippetsPage.cpp:156, 191-196; TransformsPage.cpp:254, 282,
  309); Push/Pop pairs are balanced on every path in Buttons/Display/Overlays; Toast/Modal/Sheet
  implement the open/close arming and Escape handling consistently (Overlays.cpp:24-126); shortcut
  recorder ignores modifiers/Escape as key labels (TransformsPage.cpp:39-87) and validates
  modifier+key, slot collisions, and global hotkey-binding collisions (TransformsPage.h:192-230).
- **Focus stealing during dictation** — overlay is WS_EX_NOACTIVATE + GLFW_FOCUS_ON_SHOW=false
  (Overlay.cpp:92-98, WindowStyles.cpp:16-18); the full window shows only on user actions (tray, close
  reopen, first-run); the engine never raises a window mid-dictation (main.cpp:546-663).
- **Per-window ImGui contexts** — MainWindow and Overlay each own a context, correct per the UI-audit D1
  fix; DPI changes are applied on the owning thread with the context current (MainWindow.cpp:247-258,
  Overlay.cpp:270-280); `io.IniFilename` is nulled on both.
- **Theme tokens** — ThemePalette.cpp maps every style color from the palette (no literals), and
  ApplyImGuiStyle re-sets absolute values before ScaleAllSizes, so re-application on DPI change is
  idempotent (ThemePalette.cpp:27-117); Pack/Color clamp alpha (ThemeStyle.h:17-31).
