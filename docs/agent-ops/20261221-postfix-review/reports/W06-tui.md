# W06 ncurses TUI — post-fix review (2026-12-21)

Scope read end-to-end: `src/ui/tui/SettingsMenuModel.h/.cpp`, `src/ui/tui/TuiApp.h/.cpp`,
`src/core/SettingsUiModel.h/.cpp`, `src/core/SettingsStore.h/.cpp` (schema/save), `src/core/ConfigManager.h/.cpp`,
`src/os/LinuxPlatform.cpp` (pid/SIGHUP), `src/main.cpp` (TUI entry 1295-1315, daemon signal/reload 776-790/930/1131-1148),
`tests/test_tui_model.cpp`, plus README "Linux (Ubuntu 24.04)" and "Settings reference". Sandbox has no ncurses:
reading review only, verified by full code-path reading (no build/run). Known-item exclusions respected.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W06-1 | P2 | bug | src/ui/tui/TuiApp.cpp:283-285 (+118-124) | F10 from an overlay quits immediately, bypassing the FR-17 unsaved-changes confirmation |
| W06-2 | P2 | bug | src/ui/tui/TuiApp.cpp:351,369-370 | Item rows need 90-91 columns but the advertised minimum is 80: the value tail and `[applies now]`/`[restart]` marker wrap onto the next row, corrupting the group pane |
| W06-3 | P3 | edge | src/ui/tui/SettingsMenuModel.cpp:255,269 | stoll/stod accept trailing garbage — "60000xyz" commits as 60000 with no error |
| W06-4 | P3 | ux | src/ui/tui/TuiApp.cpp:394 | Editor draft is drawn uncapped — a long value wraps over the hint line and down the pane; the draft itself has no length cap |
| W06-5 | P3 | ux | src/ui/tui/TuiApp.cpp:184-193 | `r` reload discards unsaved edits with no confirmation and claims "reloaded from disk" even when the file was corrupt and values reverted to defaults/backup |
| W06-6 | P3 | ux | src/ui/tui/SettingsMenuModel.cpp:278-281 | Double commits clamp silently while Int commits report "clamped to [min, max]" |
| W06-7 | P3 | edge | src/ui/tui/TuiApp.cpp:83,217-218 | No SIGINT/SIGTERM handling in the TUI: raw() swallows Ctrl-C with no feedback, and an external TERM/INT kills the process without endwin, leaving the shell terminal raw |
| W06-8 | P3 | ux | src/ui/tui/TuiApp.cpp:465 | Status line is silently truncated to ~79 visible chars (no ellipsis) — the E-15 restart-keys list is cut mid-key on 80-col terminals |
| W06-9 | P3 | ux | src/ui/tui/SettingsMenuModel.cpp:125-134 | Windows-GUI-only keys (reduce_motion, mini_x, mini_y, first_run) are editable in the Linux TUI's "Advanced" group under a `[restart]` label that never becomes true on Linux |
| W06-10 | P3 | nit | src/ui/tui/TuiApp.cpp:356 | Before any group is opened, the items pane already shows group 0's rows with a selected-looking "> " cursor (the group `selected` at :341 has a page check; the item one does not) |

## Detail

### W06-1 — F10 in an overlay bypasses the unsaved-changes quit guard (P2, bug)
- **What**: `HandleOverlayKey` (TuiApp.cpp:283-285) returns `false` for `KEY_F(10)`, and the Run loop
  (TuiApp.cpp:118-124) treats any `false` as "quit now, exit code = dirty ? 2 : 0" — it never consults
  `model_.Apply(Action::Quit)`. The main-page quit path (TuiApp.cpp:205-216) does go through
  `Action::Quit`, which returns `"confirm-quit"` once when `dirty_` (SettingsMenuModel.cpp:339-347), so the
  user gets "unsaved changes - press q again to quit without saving, or F2 to save".
- **Why it matters**: the overlay key bar actively advertises "F10: quit" (TuiApp.cpp:474). A user viewing
  the log/status/help overlay who presses F10 loses all unsaved edits instantly, without the confirmation
  FR-17/P2-9 promises and that every other quit path enforces. This is a regression of the guard, not a
  design choice (the editor's F10 was deliberately routed through the commit+quit flow in CL-I/R09-4).
- **Suggested fix**: in `TuiApp::HandleOverlayKey`, on `KEY_F(10)` set `overlay_ = OverlayPage::None;` and
  `return HandleKey(KEY_F(10));` so the same arm/confirm flow runs (TuiApp.cpp:283-285).
- **Confidence**: high — direct code path read end-to-end.

### W06-2 — Item rows overflow every terminal narrower than 90 columns (P2, bug)
- **What**: `DrawGroupsItems` prints each item at column 26 with format
  `"%c %-28s %-20s %s"` (TuiApp.cpp:369-370, `item_x = 26` at :351). Fixed widths: 1 + 1 + 28 + 1 + 20 + 1
  plus the apply-mode marker `"[restart]   "` (12) or `"[applies now]"` (13) = 64-65 chars, so the line ends
  at column 89/90. The small-terminal gate only requires 80 columns (`kMinCols = 80`, TuiApp.cpp:25, gate at
  :296). On an 80-column terminal, 54 of the 64-65 chars fit; ncurses auto-wraps the remaining 10-11 (the
  marker and part of the value) to column 0 of the *next* row. Items are drawn after the groups in the same
  pass (groups at :337-349, items at :351-374), so the wrapped fragment ("estart]" etc.) lands on top of the
  group names at cols 0-10 of the following rows, and only "[r" / "[a" is visible at the right edge.
- **Why it matters**: at exactly the advertised minimum size (and every width up to 89), the layout is
  visibly corrupted and the `[applies now]`/`[restart]` indicator — the README's headline settings feature
  ("Every setting shows [applies now] or [restart]") — is unreadable. `mvprintw`'s return is ignored, so
  nothing detects it.
- **Suggested fix**: shrink the columns to fit 80 (e.g. label `%-20s`, value `%-12s` at `item_x = 24` →
  24+1+1+20+1+12+1+13 = 73) or derive the widths from `getmaxyx` (TuiApp.cpp:351-370). A regression test can
  pin the arithmetic by asserting `item_x + 1+1+28+1+20+1+13 <= kMinCols` once a width-aware layout lands.
- **Confidence**: high on the arithmetic (format verified char-by-char; `%-28s`/`%-20s` always pad to the
  minimum width, so every row is ≥64 chars) and on standard ncurses right-margin wrap semantics
  (waddch wraps to the next row; only the bottom-right corner returns ERR). Cannot execute in this sandbox.

### W06-3 — CommitEditor accepts trailing garbage (P3, edge)
- **What**: `std::stoll(editor_draft_)` (SettingsMenuModel.cpp:255) and `std::stod` (:269) only throw when
  *no* conversion happens; characters after the parsed number are ignored. Typing "60000xyz" for
  `stt_timeout_ms` commits 60000, "0.8junk" for `vad_threshold` commits 0.8 — with the plain
  `"<key> set"` status, as if the input were clean. "12x3" commits 12. The tests pin "banana" (rejected)
  but not trailing garbage (tests/test_tui_model.cpp:145-149).
- **Why it matters**: a mid-edit typo (e.g. a trailing character or unit) is silently accepted as a
  different value, the opposite of the validation contract the "invalid value" path suggests.
- **Suggested fix**: use the `pos` out-parameter (`std::size_t pos; std::stoll(draft, &pos);`) and reject
  when `pos != editor_draft_.size()` (SettingsMenuModel.cpp:254-282), returning the existing
  "invalid value for <key>" error so the draft stays open.
- **Confidence**: high — standard library semantics, code read directly.

### W06-4 — Editor draft display is unbounded (P3, ux)
- **What**: `mvprintw(5, 2, "Value:  %s_", model_.editor_draft().c_str())` (TuiApp.cpp:394) has no width
  limit — every other draw site truncates (items at :361/:370, log at :417, status at :465). At 80 cols the
  draft has 70 usable columns; a longer draft (a long model path, or just holding a key —
  `EditorInsertByte` at SettingsMenuModel.cpp:220-222 grows the string without any cap) wraps onto rows 6,
  7, 8…, overwriting "Enter commits, Esc cancels" (:395) and smearing down the pane. Commit/Esc still work;
  only the display is corrupted.
- **Suggested fix**: print a width-derived tail, e.g. `"Value:  …%s_"` with the last `width-14` chars, and
  optionally cap `editor_draft_` in `EditorInsertByte`.
- **Confidence**: high.

### W06-5 — `r` (reload from disk) discards edits silently and misreports corrupt files (P3, ux)
- **What**: `HandleKey('r')` (TuiApp.cpp:184-193) immediately calls `config_.Reload()` and rebuilds the
  model via placement-new whenever pressed — no confirmation even though `dirty_` edits are discarded,
  while quitting the very same state demands a double-press (TuiApp.cpp:205-216, FR-17). Additionally it
  always flashes "reloaded from disk": `SettingsStore::Load` on a corrupt config.json renames it to `.bad`
  and silently reverts to the `.bak` or factory defaults (SettingsStore.cpp:136-188), and the TUI never
  checks `CorruptOnLastLoad()`/`ClampedOnLastLoad()`. The daemon's own SIGHUP reload path deliberately
  surfaces exactly this (main.cpp:1131-1148, R16-2) so a revert-to-defaults "never looks like a clean
  reload"; the TUI path does look like one.
- **Why it matters**: one accidental keypress loses all unsaved edits with no warning, and a corrupt file
  is reported as a clean reload with all-default values presented as if they were the user's settings.
- **Suggested fix**: when `model_.dirty()`, require the same confirm-arm flow as quit (or reuse
  `quit_armed_` semantics) before reloading; after `config_.Reload()` mirror the daemon: check
  `config_.Store().CorruptOnLastLoad()` / `ClampedOnLastLoad()` and flash "config was corrupt; defaults
  loaded" instead of "reloaded from disk" (TuiApp.cpp:186-192).
- **Confidence**: high — both halves read end-to-end including the contrasting daemon code.

### W06-6 — Double clamping is silent where Int clamping is reported (P3, ux)
- **What**: the Int branch reports `"clamped to [min, max]"` when the parsed value is out of range
  (SettingsMenuModel.cpp:260-265), but the Double branch clamps and reports plain `"<key> set"`
  (SettingsMenuModel.cpp:278-281). Entering 5 for `vad_threshold` (range 0.0-1.0) or `sound_volume`
  silently becomes 1.0 with no hint it changed.
- **Suggested fix**: mirror the Int status in the Double branch (`"clamped to [0.000, 1.000]"`).
- **Confidence**: high.

### W06-7 — No SIGINT/SIGTERM handling around getch (P3, edge)
- **What**: `Run()` installs no signal handlers (TuiApp.cpp:72-97); `InstallSignalHandlers`
  (main.cpp:776-790) is only called on the daemon path (main.cpp:930), not in `RunInteractive` (1295-1315).
  `raw()` (TuiApp.cpp:83) delivers Ctrl-C to `getch` as byte 0x03, which `HandleKey`'s default swallows
  silently (TuiApp.cpp:217-218 `default: return true;`). An external `kill -TERM`/`-INT` (second tab,
  session manager) terminates the process with the default disposition: `NcursesGuard::~NcursesGuard`
  (TuiApp.cpp:31-38) never runs on signal death, so the launching shell is left in raw/noecho mode.
- **Why it matters**: the user's most common exit reflex (Ctrl-C) does nothing with zero feedback, and
  the "endwin on EVERY exit path" guarantee claimed by the guard's comment does not hold for signal exits.
- **Suggested fix**: install a SIGINT/SIGTERM handler that sets a `volatile std::sig_atomic_t` quit flag
  (and, since getch blocks, either `timeout()` polling at ~50ms or `SA_RESTART` off so the handler's flag
  is observed), calling `endwin()` before exiting; optionally map key 3 in `HandleKey` to the normal
  confirm-then-quit flow so Ctrl-C behaves like `q`.
- **Confidence**: high on the code facts (no handler installed, raw() semantics, guard scope); the
  signal-death terminal damage is standard curses behavior, not executed here.

### W06-8 — Status line silently truncates the E-15 restart list (P3, ux)
- **What**: `DrawKeyBar` prints the status with `"%.100s"` at column 1 (TuiApp.cpp:465). At 80 columns only
  ~79 chars are visible (the wrapped remainder lands on the key-bar row, which is then overwritten by the
  reversed bar + `clrtoeol` at :476-477). `MarkSaved`'s restart message is
  `"saved; live keys reloaded; restart required for: <up to 4 keys> +N more (E-15)"` (SettingsMenuModel.cpp:376-388);
  with realistic key names it exceeds 110 chars, so on an 80-col terminal the user sees only the first two
  key names and the list is cut mid-word with no ellipsis.
- **Why it matters**: the restart-key list is the E-15 feature — its purpose is to tell the user exactly
  which changes need a daemon restart, and that answer is exactly what gets clipped.
- **Suggested fix**: truncate with an explicit "…" at `width-1` (width-derived precision), or show
  "restart required for N keys" in the status line and keep the full list in the Help/status overlay.
- **Confidence**: high (arithmetic; message built at SettingsMenuModel.cpp:379-388).

### W06-9 — Windows-GUI-only keys offered as editable with false `[restart]` labels (P3, ux)
- **What**: the "Advanced" catch-all (SettingsMenuModel.cpp:125-134) sweeps every unclaimed schema key,
  which for Linux includes `reduce_motion`, `mini_x`, `mini_y`, `first_run` (schema: SettingsStore.cpp:77-79,
  86). Their only consumers are the Windows GUI: mini-badge position/motion in main.cpp:523-531 (the
  `WindowsHotkeyListener`/`MainWindow` path) and the wizard flag in src/ui/MainWindow.cpp:221,952. Nothing
  in the Linux daemon or CLI reads them, yet the TUI renders each with `[restart]` (hot_apply=false →
  `linux_applies_now=false`, TuiApp.cpp:368) — i.e. it promises the setting will apply after a daemon
  restart, which never happens on this platform. The project already hides `use_remote`/`remote_endpoint`
  for exactly this reason (IsReservedUnwiredKey, SettingsMenuModel.cpp:49-55, R17-3).
- **Note**: `hotkey_code` is *not* dead on Linux — it is the cross-platform legacy fallback when
  `hotkey_ptt` is empty (HotkeyBinding.cpp:198-212), so it should stay editable; `schema_version` is safe
  (min==max==1, every edit clamps back to 1 with "clamped to [1, 1]").
- **Suggested fix**: extend the R17-3 filter to the Linux-irrelevant Windows-GUI keys (or label them
  "(Windows app only)") instead of `[restart]`, in SettingsMenuModel.cpp:53-55 / :125-134.
- **Confidence**: high — consumers grepped across src/.

### W06-10 — Items pane shows a fake-selected preview row before any group is opened (P3, nit)
- **What**: the constructor pre-populates `item_rows_` for group 0 (SettingsMenuModel.cpp:92-95), and
  `DrawGroupsItems` draws the items pane whenever rows exist. The group `selected` condition is
  `i == model_.group_cursor() && page() == Groups` (TuiApp.cpp:341) but the item condition is only
  `i == model_.item_cursor()` (TuiApp.cpp:356) — no page check. So at startup, with no group entered, the
  right pane shows Hotkeys' rows with row 0 highlighted and a "> " marker, simultaneously with the real
  selection marker in the groups pane. The file's own layout comment says the pane "shows items once a
  group is open" (TuiApp.cpp:18-20), which the code contradicts.
- **Suggested fix**: either hide the pane unless `page() == Items`, or add the page guard to the item
  `selected` condition (TuiApp.cpp:356) so the preview carries no cursor.
- **Confidence**: high.

## Verified-clean areas

- **BuildGroups / FR-1 strcmp fix**: grouping verified key-by-key against the full 52-entry schema — all
  44 kGroupSpecs keys exist, no duplicates (claimed[] guards), group order is the fixed kGroupSpecs order
  with "Advanced" last (schema order inside), deterministic at every opt level; `use_remote`/`remote_endpoint`
  hidden per R17-3; coverage (every non-hidden schema key exactly once) pinned by
  tests/test_tui_model.cpp:20-62. A kGroupSpecs key absent from the schema would be silently skipped, but
  none is. `schema_version` cannot be corrupted (min==max==1). Advanced contents confirmed:
  schema_version, hotkey_code, reduce_motion, mini_x, mini_y, first_run.
- **CommitEditor types**: Int min/max clamp + exception rejection + out-of-range (stoll throws), Double
  NaN/inf rejection (R09-1) and range clamp, String free-form (empty allowed — llm_model_path "empty
  disables cleanup" is a valid state), Bool toggles via Enter without opening the editor; invalid input
  keeps the editor open and the store untouched. All test-pinned (test_tui_model.cpp:118-202).
- **F2 save path ordering**: `config_.Save()` → atomic tmp+chmod+fsync+rename+dir-sync (SettingsStore.cpp:278-317)
  → only then `ReadDaemonPid()` (liveness+identity-checked) → `SIGHUP`; a failed save sends no signal, keeps
  `dirty_`, and is reported ("save failed; changes still unsaved", UP-N12). Honest three-way MarkSaved
  reporting incl. the E-15 restart list and quit-confirm disarm on save (R09-2). One-line nit not promoted
  to a finding: `pid > 0 && !SendReloadToDaemon` (narrow race after ReadDaemonPid's identity check) also
  shows "no daemon running; changes apply at next start" (TuiApp.cpp:59-60, SettingsMenuModel.cpp:368-370) —
  the "next start" advice is still correct even in that case. Save failure also never logs *why*
  (SettingsStore::Save's three failure points return false without errno); the user is told it failed but
  not the reason.
- **ncurses lifecycle on the paths that can be covered**: initscr→NcursesGuard→endwin on normal return and
  on exception unwind (TuiApp.cpp:31-38, 137-141); ERR (stdin gone) exits with code 2 when dirty instead
  of spinning (R09-3); KEY_RESIZE consumed before all dispatch (redraw at new size, :115-117); ESCDELAY 25
  with $ESCDELAY override; NO_COLOR respected; too-small terminal message with the R09-5 key-bar guard;
  `DrawOverlay` respects row bounds and truncates log lines at 79.
- **Navigation edges**: up-from-first / down-from-last clamp correctly; PageUp/Down move ±8; at the minimum
  24 rows every list fits (max 12 items vs ≥20 visible rows) so no scroll path is reachable at legal
  sizes; cursor bounds are re-checked in EnterGroup/BeginEdit/RefreshItemRows/KeysymHint.
- **Input**: raw bytes ≥32 <256 append to the draft (UTF-8 multibyte safe, one character per backspace —
  pinned); control bytes and function keys excluded; no fixed-size buffer anywhere (std::string growth).
- **Color**: 4 pairs, well under limits; `DrawGroupsItems`/`DrawKeyBar` use COLOR_PAIR unconditionally but
  that is harmless without start_color (no crash, no color).
- **UX affordances present**: key bar on every page, `?`/F1 help listing all bindings incl. the
  `[applies now]`/`[restart]` legend, "(empty)" placeholder for blank values, keysym hint for
  hotkey_keysym, honest dirty marker " *" in the title, quit-confirmation with an F2 escape hatch.
- **SettingsUiModel (scope note)**: it is *not* the model the ncurses TUI renders — TuiApp renders
  SettingsMenuModel over SettingsStore::Schema() directly; SettingsUiModel's only consumer is the Windows
  GUI (src/ui/MainWindow.cpp). Read on its own terms it is clean: bounds-checked editor ops, dedupe,
  and validators; nothing the TUI consumes from it (nothing) can affect the TUI.
