# FF — Windows OS layer + ImGui UI fixes (post-fix wave, 2026-12-21)

Agent: FF (cluster: `src/os/Windows*` + `src/ui` non-tui). Base: `linux/ubuntu-24.04` @ 681614f.
Input: `reports/W05-windows-imgui.md` (W05-01..16) + W01-5 from `reports/W01-core-engine.md`.
No commit/push; no full build (no MSVC in the sandbox; the windows-2022 CI leg is the
compile check). Every change is commented with its finding ID at the cited lines.

Verification performed here: careful line-by-line reading of every edited TU against the
Win32/ImGui contracts, plus a scratch g++ harness (`-Wall -Wextra`, linked against
`src/core/Utf8.cpp`) that re-tested the two pure-C++ algorithms verbatim — the W05-06
chord parser (9 cases) and the W05-11 UTF-8 boundary back-off (4 cases) — all green.
Win32-only and ImGui-only TUs cannot be compiled in this sandbox (no Windows SDK, no
imgui vendor tree with `LWF_GUI=OFF`). RV-FF N6 correction: at HEAD NO CI leg compiles these Windows app/UI TUs (the MSVC leg builds lwf_tests only; the app target waits for the KINK-10 revival) - reading + scratch harnesses are the verification, and the revival should add an LWF_GUI=ON smoke compile.

## P1

### W05-01 — CF_UNICODETEXT placed without the null terminator
**Root cause:** `InjectViaClipboard` allocated `wide_length * sizeof(wchar_t)` (GMEM_MOVEABLE
is not zero-initialized) and wrote exactly `wide_length` chars — the trailing `L'\0'` the
CF_UNICODETEXT contract requires was heap garbage.
**Fix:** `src/os/WindowsTextInjector.cpp:374-395` — allocate
`(wide_length + 1) * sizeof(wchar_t)` and write `target[wide_length] = L'\0'` explicitly.
The review's second live site (`RestoreClipboard`, old :455-464) no longer exists as a text
re-encode: W05-04 routes the restore through `RestoreClipboardFormats`, which reinstates the
originally captured bytes (terminator included), so both live sites are covered — one by the
explicit write, one structurally.
A `GlobalSize` vs byte-count check was not added: `GlobalAlloc` returns exactly the requested
byte count or fails, so the check is tautological (noted in the code comment).
**Why safe without compile:** pure arithmetic + one extra store on an API path that already
compiled; the identical pattern (`(size+1) * sizeof(wchar_t)`) exists in the dead injector the
reviewer cited as correct, and in `WindowsClipboardInjector.cpp`-style code the G3 gate passed on.

## P2

### W05-02 — NotifyError poisons icon_data.uFlags; cross-thread struct mutation
**Root cause:** the engine worker thread (`EngineBridge::OnError` → `tray_.NotifyError`,
main.cpp:129) rewrote the shared `icon_data.uFlags = NIF_INFO` in place, so a later
explorer-restart `ReaddIcon` did `NIM_ADD` with no icon/callback/tip; `Impl::mutex` was
declared but never locked.
**Fix:** `src/os/WindowsTray.cpp` —
- `NotifyError` (:317-339) now copies `icon_data` under `Impl::mutex` and sets the balloon
  flags (`NIF_INFO`) on the **local copy**; the shared struct is never mutated by it again.
- `ReaddIcon` (:151-162) re-asserts `uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP` under the
  mutex before NIM_DELETE/NIM_ADD (defense in depth for the explorer restart).
- `Start`'s populate (:232-255) writes the struct under the same mutex; `WM_DESTROY`
  (:114-123) holds it while calling `Shell_NotifyIconW(NIM_DELETE, …)`. All other uses are
  tray-thread, serialized against the engine-thread copy by the mutex.
- Also fixed in the same finding (reviewer's secondary observations): the balloon text is
  converted with `MultiByteToWideChar` (`Utf8ToWide`, :32-45) instead of the byte-per-char
  `std::wstring(begin, end)` that mojibake'd non-ASCII details.
**Why safe:** no API/signature change; the mutex is the class's own previously-dead member
(the reviewer's "guard icon_data with the existing synchronization"); no lock is held across
a callback that could re-enter (NotifyError releases before `Shell_NotifyIconW`).

### W05-03 — resume accepts HTTP 200 after a Range and appends the full body
**Root cause:** `Download` added `Range: bytes=<offset>-` and then treated 200 and 206 alike
while opening the `.part` in append mode — a range-ignoring server produced a corrupted
concatenation; 416 was a generic error.
**Fix:** `src/os/WindowsDownloader.cpp` —
- 200-after-Range (:212-223): log a warning, zero `existing_bytes`, so the `.part` opens
  truncated (byte 0) and the fresh full body is verified by the existing sha256 gate — the
  mechanical mirror of the Linux D-11 200-restart defense.
- 416-after-Range (:192-207): verify the resume-prefix file (the destination, which is where
  this flow's prefix lives) against the pin; on match return true, else throw the honest
  "server rejected the resume request (http 416)" — the 416-verify half of D-11's
  `PlanResumeRecovery` semantics adapted to the one-shot Windows flow.
- `tmp_path` declaration hoisted above the status check (:176) since both branches use it.
**Why safe:** contained control flow; every new path either reuses existing statements
(truncated open + hash gate) or throws an `InjectionException` like the surrounding code.

### W05-04 — selection capture destroys non-text clipboard content
**Root cause:** `WindowsSelectionCapture` snapshotted only CF_UNICODETEXT; a user's image/file
clipboard was wiped by the Ctrl+C overwrite and the text-only restore (or left empty).
**Fix:** `src/os/WindowsTextInjector.h` (new header-scope `SavedClipboardFormat`, member
`saved_formats_`) + `src/os/WindowsTextInjector.cpp`:
- `CaptureSelection` (:456-493): before any overwrite, `HasUncopyableClipboardFormat()`
  (:71-88) enumerates the open clipboard — if a format exists that cannot be byte-copied with
  GlobalLock (CF_BITMAP/CF_ENHMETAFILE/DSP family, the same guard set the live injector uses),
  the capture **refuses to run** and logs a warning: the clipboard is left untouched rather
  than destroyed ("leave the clipboard untouched and log" per the fix list). Command mode then
  surfaces its usual "select some text first" error.
- Otherwise the capture snapshots **all** restorable formats via the existing
  `CaptureClipboardFormats()` (:477) (handles + GlobalLock copies, GDI-handle formats
  excluded) and `RestoreClipboard` (:546-569) restores the full snapshot via
  `RestoreClipboardFormats` (raw bytes incl. original terminators; open/partial failures
  already logged there); an originally-empty clipboard is cleared back to empty.
**Why safe:** it reuses the reviewed multi-format helpers that already serve
`InjectViaClipboard`; the only new logic is the enumeration refusal, which is a strict
subset check; public API (`CaptureSelection`/`RestoreClipboard`) unchanged.
**Behavioral trade-off (documented, intended):** with an uncopyable format (e.g. a screenshot)
on the clipboard, command-mode selection capture now fails with a log line instead of
silently destroying the image — the instruction's stated preference.

## P3

### W05-05 — learn-mode state race (hook thread vs UI thread)
**Root cause:** `HandleLearnMode` mutated `learned_keys`/`learned_binding` on the hook thread
without `tracker_mutex`, racing `BeginLearnMode`'s clear.
**Fix:** `src/os/WindowsHotkeyListener.cpp:172-178` — `std::lock_guard` on `tracker_mutex`
around the mutations (same lock `BeginLearnMode`/`TryTakeLearnedBinding` already take). The
hold is a few instructions, and `DispatchKey` calls `HandleLearnMode` *before* its own Feed
lock scope, so there is no recursive lock.
**Why safe:** mirror of the file's own locking pattern; no API change.

### W05-06 — paste-chord parser silently drops unknown modifiers
**Root cause:** substring `find("ctrl"/"shift"/"insert")` — "alt+v" degraded to a bare 'V'
keypress (typing "v" into the target app); "win+v" likewise.
**Fix:** `src/os/WindowsTextInjector.cpp:172-211` (`ParsePasteChord` token-by-token parser:
ctrl/shift/alt/insert/v vocabulary) + `PasteChord` (:294-348): alt is now sent (VK_MENU
down/up mirrored around the key), and any unknown token logs a warning and falls back to
the documented default `ctrl+v` instead of a partial/bare keypress. Parser verified in the
scratch harness (ctrl+v, ctrl+shift+v, shift+insert, alt+v lowercased, win+v→unknown,
ctrl+alt+v, trailing '+', bare insert, empty chord).
**Why safe:** INPUT-vector construction mirrors the existing structure (modifier down/up
pairs); default chord for empty input unchanged.

### W05-07 — 120 ms restore wipes a fresh user copy; silent restore failure
**Root cause:** the detached restore thread restored whenever ANY CF_UNICODETEXT was present;
its own `OpenClipboard` failure was silent.
**Fix:** `src/os/WindowsTextInjector.cpp:406-426` — `GetClipboardSequenceNumber()` is captured
right after our `SetClipboardData`/exclusion-format placement (`placed_sequence`) and the
thread restores only when the sequence is unchanged (any modification — a user copy — bumps
it, so their content wins). Restore failures now always log: `RestoreClipboardFormats`
already logs open-failure and partial restores, and the new `RestoreClipboard` empty-snapshot
branch logs its open failure (:563-565).
**Why safe:** one comparison replacing a weaker heuristic; `GetClipboardSequenceNumber` is
user32, available since Win2000 (_WIN32_WINNT=0x0A00 here).

### W05-08 — attention message vanishes when the cursor moves onto it
**Root cause:** the hover zone was the 10 px-inflated dot only; the message rect below was
outside both the hit test and the ImGui item.
**Fix:** `src/ui/Overlay.cpp:382-408` — while in Attention with a message, the whole window
rect (dot + message box) joins the hover zone (`near_dot` union), pass-through stays off over
it, and `hovered_` includes the attention-zone term so the message keeps rendering while the
cursor is on it.
**Why safe:** additive boolean to existing hit test; all other states unchanged.

### W05-09 — badge confined to the primary monitor
**Root cause:** `PrimaryWorkArea()` (SPI_GETWORKAREA = primary monitor) fed every clamp.
**Fix:** `src/ui/Overlay.cpp:70-121` — `RectFromMonitor` + `WorkAreaForWindow` /
`WorkAreaForPoint` / `WorkAreaForCursor` (MonitorFromWindow / MonitorFromPoint +
GetMonitorInfoW, primary fallback preserved for the pre-window Init read and non-Windows
builds). Call sites: `ApplyWindowGeometry` (:274-285) clamps a saved position against the
monitor the saved point is on and the default anchor against the badge's own monitor;
`UpdateDrag` (:549-551) clamps against the monitor the **cursor** is on, so the badge can
cross onto secondary monitors during a drag.
**Why safe:** pure Win32 query + same `OverlayModel::ClampPosition` consumer; the
`SetWorkArea` override path still wins when set.

### W05-10 — model-path field snaps back / goes stale
**Root cause:** the buffer was reloaded from settings only when empty — a cleared field was
instantly repopulated, external changes never showed.
**Fix:** `src/ui/MainWindow.h:96-100` (`model_path_dirty_` member) +
`src/ui/MainWindow.cpp:666-688`: reload from settings only while the field is untouched
(`!dirty`), set dirty on `IsItemEdited()`, clear on a successful
`IsItemDeactivatedAfterEdit()` save. A cleared field stays cleared (validation error path
keeps dirty), external changes land while untouched, and after a save the buffer follows
settings again.
**Why safe:** standard ImGui input idiom; `IsItemEdited` is the same API vintage as the
already-used `IsItemDeactivatedAfterEdit`.

### W05-11 — second snippet delete drops the first Undo (+ UTF-8 cut in SyncBuffers)
**Root cause:** `SnippetsPage::RequestDelete` overwrote `pending_entry` while a delete was
already pending; the first row was already removed from the store, so its Undo vanished.
**Fix:** `src/ui/pages/SnippetsPage.h:126-136` — commit the previous pending (drop the
pending state; the row stays deleted) before arming the new one, mirroring
DictionaryPage::RequestDelete (DictionaryPage.h:236-245); in the snippets flow the removal
already happened at the first RequestDelete, so committing is only the state drop (noted in
the comment).
Also the finding's "also noted" item: `SyncBuffers` (:271-277) now routes through
`CopyToSnippetBuffer` (:98-112), the UTF-8 boundary back-off mirroring DictionaryPage's
`CopyToBuffer` (DictionaryPage.cpp:24-37) — verified in the scratch harness (mid-codepoint
cut backs off to the boundary; exact-fit 4-byte codepoint kept).
**Why safe:** the logic is the reviewed dictionary sibling's; only the pending-state 4 lines
differ, and `DeleteEdit`/toast paths consume `pending_entry` after the new pending is armed,
which the diff preserves.

### W05-12 — Stop() hangs forever when the tray window failed to create
**Root cause:** the message loop blocked in `GetMessageW` and nothing could wake it without a
window (Stop's WM_CLOSE is window-conditional), so `join()` blocked.
**Fix:** `src/os/WindowsTray.cpp:259-301` — the loop is now a bounded pump:
`PeekMessageW`-drain + `MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT)` (the
exact `WindowsHotkeyListener::Start` idiom in the same repo), so `running` flipping false is
observed within 50 ms with or without a window. A final drain (:285-301) ensures a WM_CLOSE
posted by Stop() still reaches WM_DESTROY (NIM_DELETE) even when the flag flipped between
the post and the pump; `WM_QUIT` exits as before. `Stop()` itself is unchanged and now always
joins a loop that terminates promptly.
**Why safe:** message dispatch semantics preserved (same Translate/Dispatch + taskbar_created
handling); the pump shape is copied from the sibling listener.

### W05-13 — no WM_NULL after TrackPopupMenu
**Fix:** `src/os/WindowsTray.cpp:143-147` — `PostMessageW(window, WM_NULL, 0, 0)` immediately
after `TrackPopupMenu` (KB135238 dismissal idiom), before `DestroyMenu`.
**Why safe:** one posted no-op message on the documented pattern.

### W05-14 — autostart writes a transient empty REG_SZ
**Root cause:** enable wrote `RegSetValueExW(..., L"\"", 0)` (empty value) first, real command
second; a second-write failure (or GetModuleFileNameW failure) left an empty-but-"enabled"
Run entry.
**Fix:** `src/os/WindowsTray.cpp:180-207` — build the command first (fail without touching
the value when GetModuleFileNameW fails) and write once; disable deletes. No intermediate
empty state exists on any path.
**Why safe:** same registry API calls as before, minus the first write.

### W05-15 — unchecked WinHttpQueryHeaders reads uninitialized stack
**Root cause:** `Download` ignored the query's return; on failure `std::wstring status(status_code)`
scanned garbage.
**Fix:** `src/os/WindowsDownloader.cpp:176-189` — buffer zero-initialized, return checked;
on failure throw `"status query failed (GetLastError=…)"` (the reviewer's diagnosability
note: the error code is in the message). Mirrors `QueryRemoteSize`'s existing check.
**Why safe:** the checked-failure path throws exactly like the surrounding code; the success
path is unchanged.

### W05-16 — dead WindowsClipboardInjector
**Verification:** repo-wide grep — zero instantiations in `src/` (only its own definitions),
zero references in `tests/`, absent from the CMake WIN32 `target_sources` (CMakeLists.txt
WIN32 block lists only Downloader/HotkeyListener/TextInjector/Tray + WindowsHttpClient), and
no LWF_GUI block references it (the GUI uses `WindowsTextInjector`/`WindowsSelectionCapture`
via main.cpp).
**Fix:** deleted `src/os/WindowsClipboardInjector.h` and `src/os/WindowsClipboardInjector.cpp`
(as TRIAGE.md directs: "FF deletes it if truly unreferenced"). Its latent hazards (missing
handle-format guard, restore-after-EmptyClipboard gap, unused `ToWide`) are gone with it.
**Cross-cluster flag:** `scripts/g3-zig-check.sh:48` still lists the deleted TU (FJ's cluster —
`.github/workflows + scripts`). The script is NOT invoked by CI or light-gates.sh (verified),
so nothing gated breaks; FJ should drop the FILES entry (and the line-6 comment / "all 8"
summary at line 77) when integrating.

### W01-5 — hotkey timestamps wrap with GetTickCount
**Root cause:** `KBDLLHOOKSTRUCT::time` is a GetTickCount DWORD (wraps ~49.7 days); the
tracker's raw double-tap delta went hugely negative at the wrap.
**Fix:** `src/os/WindowsHotkeyListener.cpp:124-130` — stamp `RawKeyEvent::timestamp_ms` with
`GetTickCount64()`. On Windows nothing compares these stamps against another clock: only
`tracker.Feed` consumes them (all events now share the same source), and `Tick(now_ms)` has
no Windows caller (verified by grep — only the Linux listeners call `Tick`); the engine
re-stamps events with its own steady_clock (per the W01 report).
**Why safe:** one-line source swap on the same millisecond clock; TRIAGE's "waive if the
MSVC leg objects" does not trigger (GetTickCount64 is Vista+, toolchain floor is 0x0A00).

## Waivers
None of the 17 fix-list items were waived; all are fixed. The W05-16 deletion carries one
coordination note (scripts/g3-zig-check.sh, FJ's file) rather than a waiver. Runtime-only
behaviors that the CI compile cannot fully prove (balloon display, monitor crossing,
clipboard restore timing) are confined to paths whose logic was read against the documented
contracts and mirrored from reviewed in-repo siblings; no additional guessing was needed.

## Files touched (all in FF's exclusive set)
- src/os/WindowsTextInjector.h / .cpp (W05-01, W05-04, W05-06, W05-07)
- src/os/WindowsTray.cpp (W05-02, W05-12, W05-13, W05-14)
- src/os/WindowsDownloader.cpp (W05-03, W05-15)
- src/os/WindowsHotkeyListener.cpp (W05-05, W01-5)
- src/os/WindowsClipboardInjector.h / .cpp — DELETED (W05-16)
- src/ui/Overlay.cpp (W05-08, W05-09)
- src/ui/MainWindow.h / .cpp (W05-10)
- src/ui/pages/SnippetsPage.h (W05-11)
