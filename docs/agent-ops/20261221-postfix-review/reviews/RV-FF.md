# RV-FF — Windows OS layer + ImGui UI review (post-fix wave, 2026-12-21)

Reviewer: RV-FF. Scope: commit ad85613, `src/os/Windows*` + `src/ui` (non-TUI), per the
fixer record `fixes/FF.md`. Checklist: `reports/W05-windows-imgui.md` W05-01..W05-16 plus
W01-5 from `reports/W01-core-engine.md`. Read-only review — no repo modifications; this
file is the only write.

**Method — correctness by reading (no MSVC, no runtime).** No Windows SDK and no imgui
vendor tree in this sandbox, so every fix was verified by full-call-path reading of the
CURRENT tree (`git show ad85613` for the delta, then the post-fix TU in full), against the
documented Win32/ImGui contracts and against the reviewed in-repo siblings the fixes
mirror (WindowsHotkeyListener's pump, DictionaryPage's pending-delete/UTF-8 back-off,
LinuxDownloader's D-11 recovery). The pure-C++ algorithms the fixer scratch-tested
(W05-06 chord parser, W05-11 boundary back-off) were independently re-verified by
reading incl. edge cases (trailing '+', "win+v", "ctrl+alt+v", empty/case variants;
3-lookback + lead-byte back-off, exact-fit 4-byte codepoint kept — `Utf8.cpp:30-52`
cannot truncate a complete codepoint).

**Compile-gate caveat (relevant to the whole cluster):** FF.md says "the windows-2022 CI
leg is the compile check" — that leg (ci.yml:329-357) and release.yml's windows job both
build **only `lwf_tests`** (portable core). The `src/os/Windows*.cpp` TUs live in the
`local-wisper-flow` WIN32 block (CMakeLists.txt:641-657), which no CI leg builds at HEAD,
and the GUI tree is parked under KINK-10/R24-1 (ci.yml:313-325). So nothing compiles FF's
files automatically; the only automated-ish surface is the manual G3 zig check. My read
found no compile hazards (every new API use is covered by existing includes:
`GetClipboardSequenceNumber`/`GetTickCount64`/`GetLastError` under `windows.h`,
`MONITORINFOW`/`MonitorFrom*` under `windows.h` + `GLFW_EXPOSE_NATIVE_WIN32` +
`glfw3native.h` at Overlay.cpp:26-29, `Utf8.h` added to SnippetsPage.h, `<string>` added
to WindowsTray.cpp, `<cstdint>/<optional>/<vector>` added to WindowsTextInjector.h) —
but the claim "CI is the compile gate for these TUs" is inaccurate as written (see N6).

## Per-item verdicts

### W05-01 — CF_UNICODETEXT null terminator (P1): VERIFIED
- Site 1 (`InjectViaClipboard`): WindowsTextInjector.cpp:379-380 allocates
  `(wide_length + 1) * sizeof(wchar_t)`; :393-394 writes exactly `wide_length` chars;
  **:395 writes `target[wide_length] = L'\0'` explicitly** before GlobalUnlock. Correct
  against the CF_UNICODETEXT contract (GMEM_MOVEABLE is not zero-initialized — the
  comment at :374-378 documents why the explicit store and why no GlobalSize check).
  GlobalAlloc/GlobalLock discipline unchanged: free-or-transfer on every branch
  (:381-403); on SetClipboardData success the system owns the handle.
- Site 2 (`RestoreClipboard`, old :455-464): **structurally eliminated, claim verified.**
  The re-encode block (MultiByteToWideChar → GlobalAlloc → SetClipboardData) is deleted
  (confirmed in the ad85613 diff); the current restore either reinstates the originally
  **captured bytes** via `RestoreClipboardFormats` (:551-558 — the snapshot's GlobalSize
  copy includes the app-placed terminator; byte-exact restore) or clears an
  originally-empty clipboard (:560-568 — no text placed at all). Repo grep: the only
  remaining text-placement sites are :398 (the fixed site) and the raw-byte restore
  (:112); nothing else converts UTF-8 → CF_UNICODETEXT onto the clipboard.
- (c) No regression: allocation grew by one wchar; failure paths unchanged.

### W05-02 — NotifyError poisons icon_data / cross-thread mutation (P2): VERIFIED
- `NotifyError` (:317-339): copies `icon_data` under `Impl::mutex` (:329-332), sets
  `NIF_INFO` + balloon fields on the **local copy** (:333-336), releases the lock BEFORE
  `Shell_NotifyIconW(NIM_MODIFY)` (:337) — the shared struct is never mutated by it, so
  an explorer-restart `ReaddIcon` can no longer inherit NIF_INFO-only flags. The local
  copy is default-initialized then fully assigned from the value-initialized member — no
  uninitialized reads.
- `ReaddIcon` (:151-162): re-asserts `uFlags = NIF_ICON|NIF_MESSAGE|NIF_TIP` under the
  mutex before NIM_DELETE/NIM_ADD (defense in depth). `Start` populate+add (:235-255)
  and `WM_DESTROY`'s NIM_DELETE (:117-120) also hold the same mutex. **All** `icon_data`
  accesses are now mutex-covered (grep of the TU: :119, :159-161, :237-254, :331 only).
- Cross-thread premise confirmed: `EngineBridge::OnError` → `tray_.NotifyError`
  (main.cpp:126-130) runs on the engine worker thread vs. the tray thread.
- Win32 correctness: single non-recursive mutex, no lock held across anything that can
  re-enter (NIM_MODIFY runs lock-free; the lock-held NIM_ADD/NIM_DELETE calls don't
  re-enter this thread's WindowProc) → **no deadlock / lock-order risk** (only one lock
  in the class, never nested with tracker_mutex — no path holds both).
- Mojibake half: `Utf8ToWide` (:35-45) is the correct two-call MultiByteToWideChar
  pattern (length query without terminator, sized buffer, no over-run);
  `wcsncpy_s(..., _TRUNCATE)` truncates safely at 256 wchars. Empty detail → empty
  balloon text, harmless.

### W05-03 — 200-after-Range append corruption (P2): VERIFIED
- 200-after-Range (:212-223): warns, zeroes `existing_bytes`, so the `.part` opens
  truncated (:225 `std::ios::trunc` when existing_bytes==0) and the fresh full body
  goes through the existing sha256 gate (:250-260) — the mechanical D-11 mirror; the
  Range header was sent on THIS request, and reading its 200 full-body response from
  byte 0 into a truncated .part is exactly right for the one-shot flow.
- 416-after-Range (:192-207): verifies the **destination** (where this flow's prefix
  lives — `existing_bytes` was measured from `destination_path`, :125-126) against the
  pin; on match removes the stale `.part` and returns true; on mismatch/pin-absence
  throws the honest "server rejected the resume request (http 416)". A 416 with NO
  Range sent (existing_bytes==0) still falls to the generic "unexpected status" —
  matching Linux's "no range was requested" rule (LinuxDownloader.cpp:75-79).
- `tmp_path` hoisted above the status check (:176) — both branches use it.
- Minor parity note (not a defect): Linux auto-restarts truncated once when the 416
  verify fails (LinuxDownloader.cpp:413-421); Windows throws. In the one-shot WinHTTP
  flow a truncated restart needs a second request; the honest throw is a reasonable
  adaptation and the next attempt re-verifies. The wedged case (server content-length
  inconsistent with QueryRemoteSize while the destination prefix is unpinnable) is
  server misbehavior outside the plan's states.

### W05-04 — selection capture destroys non-text clipboard (P2): VERIFIED (documented trade-off)
- Refusal: `CaptureSelection` opens the clipboard (:457), then `HasUncopyableClipboardFormat()`
  (:76-88, enumerates and checks `IsDelayedRenderOrHandleFormat` — the same guard set as
  the injector's capture) **before any overwrite**; on a handle/delayed-render format it
  closes the clipboard, logs (:468-470) and returns nullopt **with the clipboard
  untouched** (`clipboard_saved_` never set — a later `RestoreClipboard()` no-ops).
  Caller surface verified: `CommandModeController::BeginSelection` (:60-71) → nullopt →
  `RestoreClipboard()` (no-op) → "Select some text first" (Run, :84-89). The
  refuse-instead-of-destroy behavior is the trade FF.md documents
  ("Behavioral trade-off (documented, intended)") and matches the commit message; it
  converts the finding's silent image loss into a visible, logged command failure.
- Multi-format snapshot/restore: `saved_formats_ = CaptureClipboardFormats()` (:477)
  (handle/GDI formats excluded, GlobalLock byte copies) and `RestoreClipboard` reinstates
  the full snapshot via `RestoreClipboardFormats` (:551-558); an originally-empty
  clipboard is cleared back to empty with open-failure logged (:560-568).
- (c) No regression to the text-only fast path: the poll loop's selection detection
  still compares CF_UNICODETEXT text against `saved_clipboard_` (:538, unchanged); the
  restore path for a text clipboard now carries CF_UNICODETEXT's original bytes plus
  synthesized companions (CF_TEXT/CF_LOCALE etc. enumerate and copy fine) — full
  fidelity, no fast path lost. The stale-`clipboard_saved_` corner cannot fire: every
  CommandModeController exit pairs the pending-selection reset with a restore
  (Run :119-170, CancelPending :53-58), and the in-function timeout path self-restores
  (:517-519).
- Residual corner → N2 below (a non-handle format that fails to *materialize* at
  snapshot time is dropped, not refused).

### W05-05 — learn-mode state race (P3): VERIFIED
`HandleLearnMode` takes `std::lock_guard` on `tracker_mutex` (WindowsHotkeyListener.cpp:178)
around **both** mutations (`learned_keys.push_back` :180-182, `learned_binding` assign
:185-191). No recursive lock: `DispatchKey` calls `HandleLearnMode` at :132 **before**
its own Feed lock scope (:136-140) — sequential acquisitions only. Same mutex as
`BeginLearnMode` (:314) / `TryTakeLearnedBinding` (:324) / the other public setters —
one lock, no ordering hazards. Hold is a few instructions (+ `HotkeyBinding::Serialize`),
matching the sibling holds the LL-hook timeout analysis already blessed.

### W05-06 — paste-chord parser drops unknown modifiers (P3): VERIFIED
`ParsePasteChord` (:185-211) is token-by-token over ctrl/shift/alt/insert/v; any
unknown token → warning + re-parse of the documented default `ctrl+v`
(`PasteChord` :296-304). `alt` joins the vocabulary: VK_MENU down ordered with the
other modifiers and released first (LIFO: down ctrl→shift→alt :308-323, up alt→shift→ctrl
:331-345) — correct INPUT-vector synthesis, mirrored from the existing structure.
Edge cases verified by reading: "win+v"→fallback-with-warning; "ctrl+alt+v"→all three
sent; trailing '+' / "ctrl-" → empty token → unknown → fallback; "Ctrl+V"→Lower() first;
empty chord→"ctrl+v" default preserved (:295). The finding's "alt+v types a literal v"
and "ctrl+alt+v silently degrades" cases are both closed. Cosmetic: `letter_v` is parsed
but never consumed (the key is always 'V'/VK_INSERT) — N5.

### W05-07 — 120 ms restore wipes a fresh user copy / silent failure (P3): VERIFIED
`placed_sequence` is captured **after** all placements (CF_UNICODETEXT at :398 +
exclusion formats :404) and after CloseClipboard (:405→:409) — `GetClipboardSequenceNumber`
needs no open clipboard. The detached thread (:416-426) restores only on an unchanged
sequence (:422) — a user copy inside the window bumps it and wins; a mismatch leaves the
user's clipboard alone. Failure logging: `RestoreClipboardFormats` logs open-failure
(:94-96) and partial restores (:119-122) — pre-existing, confirmed still reached; the new
empty-branch in `WindowsSelectionCapture::RestoreClipboard` logs its open failure
(:563-565). Nano residuals → N3/N4 below (sequence read placement has a microsecond
theoretical misattribution window; the originally-empty-snapshot case still leaves
dictated text on the clipboard, as before).

### W05-08 — attention message vanishes under the cursor (P3): VERIFIED
DrawBadge (:400-407): while in Attention with a non-empty message, the **full window
rect** (dot + message box; the message box spans the window width, DrawAttentionMessage
:625-641) joins the hover zone via `IsCursorInsideRect(win_x, win_y, win_w, win_h, 0)`
(signature matches WindowStyles.h:16 — x,y,w,h,inflate; PtInRect zone built from
w/h as size, WindowStyles.cpp:48). Pass-through stays off over it (:413-415), and
`hovered_` gains `(attention_hover_zone && near_dot)` (:421-422) so the message keeps
rendering while read (:512-513). Additive to the existing hit test; all other states
byte-identical. Accepted consequence (intended): clicks on the message are consumed by
the (non-interactive) overlay window instead of passing through it — the alternative
(flicker-on-hover-pass-through) is what the finding rejected.

### W05-09 — badge confined to the primary monitor (P3): VERIFIED
- `RectFromMonitor` (:77-91): MONITORINFOW{} + cbSize + GetMonitorInfoW **rcWork**,
  primary fallback on null monitor/query failure. `MonitorFromWindow`/`MonitorFromPoint`
  with MONITOR_DEFAULTTONEAREST never return null. All under `#ifdef _WIN32`;
  non-Windows stubs keep the primary read (and the GUI only compiles under WIN32+LWF_GUI
  anyway — CMakeLists.txt:658-668).
- `ApplyWindowGeometry` (:274-285): a saved position clamps into the monitor **the
  saved point is on**; the default anchor / re-anchors use the badge's own monitor.
  **Save/restore of old positions preserved:** a primary-monitor saved position
  resolves to the identical rect as the old `SPI_GETWORKAREA` read (both are the
  primary's rcWork), so nothing snaps differently; a secondary-monitor position now
  restores there (the point of the fix); a disconnected-monitor position is pulled into
  the *nearest* monitor's work area instead of the primary — still on-screen.
- `UpdateDrag` (:563-565): the drag clamp follows the **cursor's** monitor, switching as
  the cursor crosses boundaries — the badge crosses onto secondaries during a drag.
  `OverlayModel::ClampPosition` unchanged; `SetWorkArea` override still wins
  (`work_area_from_system_` gates every new read, :274/:563; Overlay.h:78-81).

### W05-10 — model-path field snaps back / goes stale (P3): VERIFIED
`model_path_dirty_` (MainWindow.h:96-100); reload only while untouched
(MainWindow.cpp:669-673 `if (!model_path_dirty_)`), dirty on `ImGui::IsItemEdited()`
(:675-677), cleared only after a successful deactivate-save (:676-686, after
`ApplyAndSave()`). Traced behaviors: cleared field stays cleared (validation error keeps
dirty, as documented); external changes land every frame while untouched; after a save
the buffer follows settings again. `IsItemEdited` + `IsItemDeactivatedAfterEdit` is the
standard ImGui input idiom, both queried immediately after the InputText item.
Per-frame `snprintf` while untouched is the pre-fix cost shape (was: whenever empty).

### W05-11 — second snippet delete drops the first Undo + UTF-8 cut (P3): VERIFIED
- Pending-delete: `RequestDelete` commits a previous pending before arming the new one
  (SnippetsPage.h:133-136 — drops `pending_delete`/`delete_at` only). This is the correct
  snippets adaptation of DictionaryPage.h:236-245: the dictionary removes the previous
  row *at commit* (store.Remove(previous_id)), while the snippets row was already
  removed at its own RequestDelete (:143), so "commit" here is just closing the first
  row's undo window — the row stays deleted, which is what a 5 s expiry would have
  done, minus the lost-Undo anomaly. Downstream consumers coherent: the toast/undo
  flow (SnippetsPage.cpp:80-108, :198-200) always reads the *newly armed*
  `pending_entry`, which the diff preserves.
- UTF-8 boundary back-off: `CopyToSnippetBuffer` (:102-112) is a byte-exact mirror of the
  reviewed DictionaryPage.cpp:24-37 (`TrailingPartialLength` backs the cut off to the
  last complete codepoint). `TrailingPartialLength` (Utf8.cpp:30-52) re-verified: max
  3-continuation look-back + lead byte ⇒ only a genuinely truncated 2/3/4-byte
  sequence is dropped (returns look_back+1 only when look_back < lead_length-1); a
  complete 4-byte codepoint at the end returns 0. No regression vs the old loop: both
  use `sizeof(buffer)-1` usable bytes and null-terminate; the only delta is the
  boundary back-off on the >cap case.
- `#include "core/Utf8.h"` added to the header — correct.

### W05-12 — Stop() hangs when the tray window failed to create (P3): VERIFIED (no deadlock)
The pump (:266-301) is the sibling `WindowsHotkeyListener::Start` idiom
(WindowsHotkeyListener.cpp:269-272: PeekMessageW-drain +
`MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT)`):
- No window: the outer loop observes `running` false within 50 ms — the hang is gone;
  `Stop()` (unchanged, :305-315) joins promptly.
- With a window: Stop's WM_CLOSE → DefWindowProc → WM_DESTROY → NIM_DELETE +
  PostQuitMessage; WM_QUIT seen in the drain (:270-273) → clean exit — same semantics
  as the old GetMessageW loop.
- Flag-flipped-between-post-and-pump: the final drain (:285-301) still delivers the
  posted WM_CLOSE to WM_DESTROY so the icon is not left behind; WM_QUIT breaks it.
- Deadlock audit: nothing in the loop can block unboundedly except `TrackPopupMenu`'s
  own modal loop (pre-existing, identical under GetMessageW; menu dismissal is user-
  paced and unchanged by this fix); `ReaddIcon` (mutex, two Shell_NotifyIconW) is
  called from the pump before dispatch — no re-entrancy, no nested locks; `MsgWaitFor-
  MultipleObjects` with 0 handles cannot deadlock. Busy-wait cost: one wakeup/50 ms.
- Pre-existing residue (not changed by this commit): `impl_->window` is written on the
  tray thread and read by `Stop()` unsynchronized (HWND-sized store; benign in
  practice, unchanged shape).

### W05-13 — no WM_NULL after TrackPopupMenu (P3): VERIFIED
`PostMessageW(window, WM_NULL, 0, 0)` immediately after `TrackPopupMenu`
(WindowsTray.cpp:147), before `DestroyMenu` (:148) — the KB135238 dismissal idiom,
exactly as suggested. `ShowContextMenu` only runs from the tray window's own callback
(kWmTrayIcon, :73-75), so `window` is non-null there; posting to the tray thread's own
window is correct.

### W05-14 — transient empty REG_SZ autostart (P3): VERIFIED
`SetEnabled(true)` builds the command first; a `GetModuleFileNameW` failure (==0 or
empty path) closes the key and returns false **without touching the value**
(:193-197); the single `RegSetValueExW` (:198-201) writes the quoted path with the
terminator included in cbData (`(size+1)*sizeof(wchar_t)`) — correct REG_SZ shape.
Disable deletes (:202-203). No intermediate empty state exists on any path; the
two-write dance is gone (confirmed against the ad85613 diff). Delete-of-nonexistent
returning false is pre-existing and unreachable from the menu toggle (IsEnabled gates
it). REG_SZ write ordering question from the checklist: **build → fail-closed check →
single write** is the correct order; nothing transient is ever persisted.

### W05-15 — unchecked WinHttpQueryHeaders (P3): VERIFIED
`wchar_t status_code[16] = {}` (zero-init, :178), return checked (:184-190); on failure
throws "status query failed (GetLastError=N)" — GetLastError read with no intervening
Win32 call, so the code is accurate; mirrors QueryRemoteSize's existing check
(:105-109). The success path is unchanged; `std::wstring(status_code)` can no longer
scan garbage. (The 416/200 handling layered after it is W05-03, verified above.)

### W05-16 — dead WindowsClipboardInjector (P3): VERIFIED
- `src/os/WindowsClipboardInjector.{h,cpp}` deleted (ad85613 --stat: 269 lines
  removed). Working tree has no such files.
- Reference sweep, all empty (grep): `src/`, `tests/`, `CMakeLists.txt`, `scripts/`,
  `.github/`. The WIN32 block (CMakeLists.txt:641-657) lists only the live TUs
  (Downloader/HotkeyListener/TextInjector/WindowStyles/Tray + WindowsHttpClient).
  Remaining mentions are docs-only (historical agent-ops reports/plans + this wave's
  own reports/fixes/TRIAGE) — expected.
- No functional loss: the dead injector's capabilities all live on in
  WindowsTextInjector/WindowsSelectionCapture (multi-format save/restore, exclusion
  formats, paste chord). Its latent hazards (no handle-format guard, restore gap,
  unused ToWide) are gone with it.
- The finding's other dead symbols (`RequiresAltGrLayout`, `kWmAppLearnAbort`,
  `ProfilesPage::search_buffer_`) remain, consistent with the finding's own
  "delete at the KINK-10 revival" recommendation; `Impl::mutex` — the finding's dead
  member — is now used by W05-02.
- **g3-zig-check.sh (orchestrator fix, verified):** no WindowsClipboardInjector
  references anywhere in scripts/; FILES lists exactly 7 entries
  (scripts/g3-zig-check.sh:43-51); the summary says "all 7" (:76) — count matches.
  Diff in 6f163de confirms the removal + "all 8"→"all 7" edit. Cosmetic only: the
  line-6 "(un-wired orphan, checked anyway)" parenthetical now attaches to
  WindowsTray, which is in fact wired in the GUI main — stale wording, no behavior.

### W01-5 — GetTickCount wrap in hotkey timestamps (P3, cross-listed): VERIFIED
`event.timestamp_ms = static_cast<std::int64_t>(GetTickCount64())`
(WindowsHotkeyListener.cpp:130). Tracker-internal consistency holds: on Windows only
`tracker.Feed` consumes these stamps, and `HotkeyTracker::Tick(now_ms)` has **no
Windows caller** (grep: only LinuxHotkeyListener.cpp:623 and LinuxHotkeyEvdev.cpp:625)
— every Windows event carries the same monotonic source, so the double-tap delta and
the stuck-key guard can no longer see a wrap artifact. The engine re-stamps events with
its own steady_clock (per W01 report). GetTickCount64 is Vista+; _WIN32_WINNT=0x0A00
floor (also pinned by g3-zig-check.sh:40) — TRIAGE's "waive if the MSVC leg objects"
does not trigger.

## NEW-NIT SWEEP (whole-diff scan)

- **GDI/heap-handle leaks:** none introduced. New allocations follow the existing
  free-or-transfer discipline (SetClipboardData failure → GlobalFree at :399; the
  restore helper at :101-116 unchanged). No new GDI handles (LoadIconW shared module
  icons; DestroyMenu preserved). The `saved_formats_` vector is memory-only, cleared on
  restore and reassigned on re-capture.
- **Lock-order inversions (tracker_mutex / Impl::mutex):** none. tracker_mutex:
  HandleLearnMode's lock is sequential to (never nested with) DispatchKey's Feed lock;
  no other lock is ever held concurrently. Impl::mutex: single lock, no nesting, never
  held across a re-entering call (NotifyError releases before its shell call).
- **UTF-8/UTF-16 conversions:** the new `Utf8ToWide` (WindowsTray.cpp:35-45) uses the
  correct two-call MultiByteToWideChar pattern (query length without terminator, sized
  `std::wstring`, no terminator over-run); `wcsncpy_s(_TRUNCATE)` on the temporaries is
  safe (temporary lives through the full expression). No other new conversion sites.
- **SnippetsPage UTF-8 boundary back-off:** verified byte-identical to the reviewed
  DictionaryPage sibling; TrailingPartialLength proven total for the 4-byte UTF-8
  range; no regression in usable byte count.
- **Overlay non-Windows build:** `RectFromMonitor(HMONITOR, ...)` only compiles where
  windows.h is in scope (Overlay.cpp:10-18) — and the GUI sources are inside
  `if(WIN32 AND LWF_GUI)` (CMakeLists.txt:658-668), so no non-Windows TU can reach it.
  `Rect` is default-member-initialized (OverlayModel.h:47-51) — no uninitialized reads.

### New nits (none blocking)

- **N1 (pre-existing defect, in this commit's blast radius, surfaced by the new
  logging):** `InjectViaClipboard`'s three failure paths
  (WindowsTextInjector.cpp:381-385, :387-391, :398-402) call
  `RestoreClipboardFormats(saved)` **while still holding the clipboard open**, then
  CloseClipboard — `OpenClipboard(nullptr)` inside the restore fails (the clipboard is
  already open, even for the same thread), so the user's clipboard stays **empty** after
  the earlier EmptyClipboard instead of being restored. Identical shape pre-ad85613
  (verified via `git show ad85613^`), i.e. NOT a regression — but W05-04's new logging
  now exposes it ("could not reopen clipboard") and the commit edited this function.
  Suggested follow-up: `CloseClipboard()` **before** the restore call in those paths.
- **N2 (W05-04 residual corner):** `HasUncopyableClipboardFormat` refuses by *type*;
  a non-handle format that fails to materialize at snapshot time (GetClipboardData →
  NULL / GlobalSize 0 / GlobalLock NULL — e.g. a delayed-render private format whose
  owner refuses) is silently skipped by `CaptureClipboardFormats` and is then wiped by
  the Ctrl+C overwrite / the empty-snapshot clear. Narrow (the OS usually renders on
  demand or drops the format when the owner dies); the injector path shares the gap.
  A future tightening: refuse when any enumerated non-handle format fails to capture.
- **N3 (nano, W05-07):** `placed_sequence` is read after CloseClipboard (:405→:409);
  a clipboard write landing in the microsecond gap between our SetClipboardData and
  the read would be misattributed as ours and overwritten at +120 ms. Capturing the
  number while still open, after the exclusion-format placements, would shave the
  window to zero; practically negligible.
- **N4 (nano, pre-existing shape, W05-07 residual):** when the pre-dictation clipboard
  was **empty**, the 120 ms restore still leaves the dictated text on the clipboard
  (`RestoreClipboardFormats` early-returns on an empty snapshot, :91-93) — same
  behavior as before the fix; a privacy-complete variant would EmptyClipboard there.
- **N5 (cosmetic):** `ParsedChord::letter_v` (WindowsTextInjector.cpp:181) is set but
  never read — the key is always 'V' or VK_INSERT. Documents the vocabulary only.
- **N6 (process/docs):** FF.md's "the windows-2022 CI leg is the compile check" is
  inaccurate for this cluster's files: that leg (and release.yml's windows job) build
  only `lwf_tests`; the os/Windows*.cpp TUs sit in the `local-wisper-flow` WIN32
  target and the GUI tree is parked under KINK-10 — so **no automated MSVC compile of
  FF's TUs exists at HEAD** (G3 zig check is manual). The reading-based verification
  here found no compile hazards, but the KINK-10 revival should treat these files as
  never-compiled since 681614f, not CI-validated.

## Regressions

None found. Specific regression checks requested:
- Full-format snapshot vs text-only fast path: detection logic unchanged
  (saved_clipboard_ compare), restore strictly richer; originally-empty case restores
  to empty (previously also effectively empty via wide_size==0 no-op). See N2's corner.
- Per-monitor overlay vs saved positions: primary positions restore identically
  (same rect source); secondary positions restore correctly now; disconnected-monitor
  positions still clamp on-screen; `SetWorkArea` override and tests unaffected
  (`work_area_from_system_` gate).
- Tray pump redesign: message semantics preserved (Translate/Dispatch,
  TaskbarCreated → ReaddIcon, WM_QUIT exit); Stop joins ≤ ~50 ms after the flag flip
  in every scenario incl. window-creation failure, and the final drain keeps
  WM_CLOSE→WM_DESTROY→NIM_DELETE alive.
- Downloader: only the status handling changed; the pre-existing resume shape
  (destination-holds-prefix, .part append) is untouched by this commit — and was
  blessed as correct by the W03 reviewer ("all consumed correctly … no dead ends").
- SnippetsPage buffer copy: same capacity semantics as the old loop plus the back-off.
- MainWindow model-path: reload cadence matches the pre-fix empty-buffer case;
  edit-in-progress is protected by the dirty flag.
- WindowsClipboardInjector deletion: zero code references anywhere; only historical
  docs mention it.
- Files touched are exactly FF's cluster set + the fixer record; tests/ and CMake
  sources untouched by ad85613 (the CMake/g3 edits came from the orchestrator's 6f163de).

## Verdict

**APPROVE.**

All 17 checklist items (W05-01..16 + W01-5) are VERIFIED at the current tree with
file:line evidence; none NOT FIXED; no blocking CONCERN. Six new nits, all
non-blocking: N1 is a pre-existing (not introduced) rare-path defect now visible in
logs and worth a one-line follow-up; N2 is a narrow refusal-coverage corner; N3/N4 are
nano residuals of the intended W05-07 semantics; N5 cosmetic; N6 a process-framing
correction. The two explicit behavioral trade-offs (W05-04 refuse-on-uncopyable,
W05-07 sequence-number ownership) are the documented, intended ones and both convert
silent data loss into visible behavior. Reading-based compile verification found no
hazards, with the standing caveat (N6) that no CI leg actually compiles these TUs at
HEAD.
