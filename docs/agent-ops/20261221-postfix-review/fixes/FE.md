# FE fix report — ncurses settings TUI cluster (post-fix wave, 2026-12-21)

Agent: FE (post-fix wave). Files touched (all within the assigned ownership):
`src/ui/tui/SettingsMenuModel.h`, `src/ui/tui/SettingsMenuModel.cpp`, `src/ui/tui/TuiApp.cpp`,
`tests/test_tui_model.cpp` (extended in place — every pre-existing TEST_CASE kept and passing
semantics unchanged except the three findings that by design change behavior: W06-3/6/9).
Nothing committed; tree left dirty for the orchestrator. `TuiApp.h` needed no change.
`src/core/SettingsStore.*` / `ConfigManager.*` / `main.cpp` NOT touched (FB/FD/FH clusters);
the TUI only reads their existing seams (`CorruptOnLastLoad`, `ClampedOnLastLoad`,
`LoadedExistingFile`).

Verification in this sandbox (no ncurses headers, no builds allowed): all three modified TUs
pass `g++ -fsyntax-only -std=c++17 -Wall -Wextra` (TuiApp.cpp against a faithful stub of the
exact ncurses API subset it uses — the only diagnostic is the pre-existing
`DrawOverlay` unused-`width` warning that exists at HEAD 0bb5a83). The row-composition
arithmetic was additionally executed in a scratch harness outside the repo and pinned at
80/64/100/120/200 columns. All runtime verification below is CI's job.

## W06-1 (P2) — overlay F10 bypassed the unsaved-changes quit confirm

Root cause: `HandleOverlayKey` returned `false` for `KEY_F(10)`; the Run loop treats any
`false` as "quit now (dirty ? exit 2 : 0)" without consulting `model_.Apply(Action::Quit)`,
so F10 from the log/status/help overlay discarded unsaved edits with no FR-17 confirmation,
while the same key on the main page asked first.

Fix: `src/ui/tui/TuiApp.cpp:392-401` — on `KEY_F(10)` the overlay closes
(`overlay_ = OverlayPage::None`) and the key is routed through `HandleKey(KEY_F(10))`, i.e.
the identical arm-then-confirm path as the main view: dirty → `Action::Quit` returns
`"confirm-quit"` once (flash visible on the now-uncovered main view), second press quits.
The overlay key bar's "F10: quit" advertisement is now honest. Exit-code contract unchanged
(confirmed quit with dirty model still exits 2, clean quit 0).

CI must verify at runtime: with unsaved edits, open `L`/`i`/`?` and press F10 → the overlay
closes, the status line shows "unsaved changes - press q again to quit without saving, or F2
to save", the TUI stays alive; a second F10 quits (exit 2); with F2 first, it saves and exits 0.
Without unsaved edits, F10 from an overlay quits immediately (exit 0).

## W06-2 (P2) — item rows overflowed every terminal narrower than 90 columns

Root cause: fixed-width `"%c %-28s %-20s %s"` at `item_x = 26` needs 90-91 columns; at the
advertised 80-column minimum the value tail and the 13-column `[applies now]`/`[restart]`
marker wrapped onto the next row, drawing over the group pane.

Fix: the row composition moved into the headless model and is width-derived:
- `src/ui/tui/SettingsMenuModel.h:78-85` — `kItemPaneX = 24` (shared pane geometry),
  `ComposeItemRow(row, selected, width)`.
- `src/ui/tui/SettingsMenuModel.cpp:524-560` — cursor(2) + label(22, ellipsized) + value
  (flexes with the width, ellipsized BEFORE the marker) + marker (13, never truncated,
  never padded — trailing spaces would wrap). At 80: `24 + 2 + 22 + 1 + 17 + 1 + 13 = 80`
  columns exactly; every wider terminal grows only the value column; below the composed
  minimum (width < 64) it returns "" (the TUI's kMinCols gate already replaced the UI).
- `src/ui/tui/TuiApp.cpp:466-491` — `DrawGroupsItems` draws
  `ComposeItemRow(items[i], selected, width)` at `SettingsMenuModel::kItemPaneX` using the
  real `getmaxyx` width (item_x moves 26 → 24; the groups pane ends at column 21).
- UTF-8 safety: the fit helpers never split a multibyte character and use byte budgets
  (a UTF-8 char is never wider than its byte count), so the display can never overflow.

Tests: `tests/test_tui_model.cpp:707-766` pins the arithmetic at 80 (longest label + long
value + marker → ≤ 80−24 display columns, marker last on the line, marker column aligned
at exactly 43 regardless of label/value lengths, `[applies now]` variant fits, widths
100/120/200 fit). Scratch-executed locally: all pass.

CI must verify at runtime: at exactly 80x24 every item row shows the full
`[applies now]`/`[restart]` marker at the right edge with an ellipsized value and nothing
wraps onto the group rows; resizing wider shows more of long values; below 80 columns the
"terminal too small" gate still shows.

## W06-3 (P3) — stoll/stod accepted trailing garbage ("60000xyz" committed as 60000)

Root cause: `std::stoll`/`std::stod` only throw when *no* conversion happens; characters
after the parsed number were ignored, committing a silently different value.

Fix: `src/ui/tui/SettingsMenuModel.cpp:275-286` (Int) and `:300-306` (Double) — both parses
now use the `pos` out-parameter and reject anything short of full consumption with the
same `"invalid value for <key>"` error the editor already shows for unparsable text; the
draft stays open and the store is untouched. stoll's lenient prefix rules are otherwise
preserved (only trailing garbage is newly rejected, including trailing whitespace).

Tests: `tests/test_tui_model.cpp:512-600` — Int: "60000xyz", "12x3", "60000 " all rejected
with the exact error string while the last good store value survives and a clean "30000"
still commits; Double: "0.8junk" and "0.8 " rejected, "0.75" commits.

CI must verify at runtime: typing `60000xyz` for `stt_timeout_ms` keeps the editor open
with "invalid value for stt_timeout_ms" in the status line and does not change the value.

## W06-4 (P3) — editor draft drawn uncapped, wrapping over the hint line

Root cause: `mvprintw(5, 2, "Value:  %s_", draft)` had no width limit; long values wrapped
over "Enter commits, Esc cancels" and smeared down the pane.

Fix: `src/ui/tui/TuiApp.cpp:511-520` — the drawn draft is capped to
`width - 2 - 8 - 1` columns (margin + "Value:  " + cursor `_`; 69 at 80) via
`SettingsMenuModel::FitEllipsisTail` (`SettingsMenuModel.cpp:493-521`), which shows a
leading `…` plus the LAST columns — the end being typed stays visible. The full value
remains in the model (commit/Esc semantics unchanged; `EditorInsertByte` still uncapped by
design).

Tests: `tests/test_tui_model.cpp:717-719` pins the tail-fit behavior.

CI must verify at runtime: open the editor on `whisper_model_path`, paste/type a
>70-character path — row 5 shows `Value:  …<tail>_` on one line, row 7's hint stays intact.

## W06-5 (P3) — `r` discarded unsaved edits silently and lied about corrupt loads

Root cause: `Action::ReloadFromDisk` returned "reload" unconditionally, and TuiApp
immediately placement-new'd the model and flashed "reloaded from disk" — one accidental
keypress destroyed unsaved edits, and `SettingsStore::Load`'s corrupt-quarantine path
(renamed `.bad` + `.bak`/defaults revert) was reported as a clean reload (the daemon's
SIGHUP path deliberately surfaces the same events, R16-2).

Fix (model + frontend):
- `src/ui/tui/SettingsMenuModel.cpp:384-396` + `:149` — `ReloadFromDisk` with `dirty_` now
  arms a double-press confirmation ("confirm-reload" first, "reload" second), mirroring the
  FR-17 quit arm; any navigation, any new edit, or a save attempt disarms it
  (`Apply` fall-through :409-410, `MarkKeyDirty` :566-568, `MarkSaved` :420). Arming reload
  disarms a pending quit and vice versa (one pending confirmation at a time).
- `src/ui/tui/TuiApp.cpp:263-299` — on "confirm-reload" the status line flashes
  "unsaved changes - press r again to discard them, or F2 to save"; on the actual reload
  the TUI checks what `config_.Store()` really loaded: `CorruptOnLastLoad()` →
  "settings file was corrupt - backup restored" (when `LoadedExistingFile()`) or
  "settings file was corrupt - defaults shown"; otherwise `ClampedOnLastLoad()` →
  "reloaded from disk; N values clamped to range"; only a clean load says
  "reloaded from disk". Help overlay updated (`TuiApp.cpp:567`).

Tests: `tests/test_tui_model.cpp:768-802` — clean reload proceeds without asking; dirty
reloads ask once then go through; navigation disarms; quit/reload arms are mutually
exclusive. (The corrupt/clamp wording is frontend-side and not headlessly testable.)

CI must verify at runtime: (a) with unsaved edits, `r` flashes the confirm and only the
second `r` discards them; (b) with a hand-corrupted config.json (`echo 'garbage' >`),
`r` reports "settings file was corrupt - …" (backup or defaults wording), never
"reloaded from disk"; (c) a clean reload still says "reloaded from disk".

## W06-6 (P3) — Double commits clamped silently while Int reported the clamp

Root cause: the Int branch reported `"clamped to [min, max]"` on out-of-range input, the
Double branch clamped and reported a plain `"<key> set"` — entering 5 for `vad_threshold`
silently became 1.0.

Fix: `src/ui/tui/SettingsMenuModel.cpp:317-328` — the Double branch now reports the same
message shape: `"clamped to [0.000, 1.000]"` (via `%.3f`, matching the row formatter) when
the parsed value differs from the clamped one, `"<key> set"` otherwise.

Tests: `tests/test_tui_model.cpp:602-665` — Int parity pinned ("clamped to [1000, 60000]"),
Double clamp message pinned exactly, in-range stays silent.

CI must verify at runtime: entering `5` for `vad_threshold` flashes
"clamped to [0.000, 1.000]" and the row shows 1.000.

## W06-7 (P3) — no SIGINT/SIGTERM handling around the blocking getch

Root cause: the TUI installed no signal handlers; `raw()` swallowed terminal Ctrl-C as
byte 3 (silent `default:` in `HandleKey`), and an external TERM/INT killed the process
without `endwin`, leaving the shell's terminal raw — the guard's "endwin on EVERY exit
path" did not hold for signal death.

Fix (`src/ui/tui/TuiApp.cpp`):
- `:56-70` — `InstallTuiSignalHandlers()` installs SIGINT/SIGTERM handlers whose ONLY act
  is setting a `volatile std::sig_atomic_t` flag (async-signal-safe; no ncurses calls), with
  **no SA_RESTART** so a signal also interrupts a blocking read.
- `:119-122` — `timeout(50)` poll mode: getch returns ERR at least every 50 ms, so the loop
  observes the flag without a busy spin and key delivery is unchanged.
- `:141-157` — the loop checks the flag first and exits via the clean path: explicit
  `endwin()` (the guard's dtor would run too late for the stderr note), one stderr line
  "local-wisper-flow: terminated by signal; unsaved settings edits were discarded" when
  dirty, exit 0 (a signal is not the user's confirmable quit).
- `:160-189` — R09-3's dead-stdin exit survives the new poll mode: on ERR, a 0-timeout
  `poll()` distinguishes the idle tick (nothing pending → continue) from a dead stdin
  (input instantly available but a zero-timeout `getch()` still ERR ⇒ read() returns 0/EIO
  ⇒ quit, exit code dirty ? 2 : 0 as before). Data racing in right after a tick is picked
  up by the nodelay probe and processed as a normal key — no false "stdin gone".
- `:310-315` — terminal Ctrl-C (byte 3) is mapped onto the same confirm-then-quit flow as
  `q`/F10 instead of being swallowed silently.
- Related lifecycle change: `status_flash_` is now consumed by the input loop on the next
  real key (`:190-193`) instead of inside `DrawKeyBar` — with ~20 redraws/s a clear-there
  would flash messages for a single 50 ms tick.

CI must verify at runtime: (a) `kill -TERM <tui pid>` from another terminal ends the TUI
with exit 0, the shell prompt is immediately usable (terminal cooked), and a stderr line
appears when there were unsaved edits; (b) Ctrl-C on the main pages behaves like `q`
(confirm when dirty); (c) closing the launching terminal still exits with code 2 when
dirty (R09-3 contract) rather than hanging; (d) ordinary keys, escape sequences, F-keys,
and KEY_RESIZE behave as before (a 50 ms poll tick is imperceptible).

## W06-8 (P3) — status line silently truncated the E-15 restart-key list mid-key

Root cause: `mvprintw(status_row, 1, "%.100s", …)` showed at most ~79 columns with no
ellipsis, cutting the E-15 restart list mid-key with no hint anything was missing.

Fix: `src/ui/tui/TuiApp.cpp:590-594` — the status is fitted to the real terminal width via
`SettingsMenuModel::FitEllipsis(status, width - 1)` (starting at column 1): exactly
`width-1` display columns with an explicit `…` when truncated; the full message stays in
the model (and the E-15 composition itself is unchanged).

Tests: `tests/test_tui_model.cpp:756-765` — a realistic E-15 message (>79 cols) truncates
to exactly 79 display columns ending in `…`.

CI must verify at runtime: on an 80-column terminal, a save that changes restart-only keys
(e.g. `min_hold_ms`, `max_recording_ms`, `streaming_stt`, …) shows a status line ending in
an explicit `…` instead of a mid-key cut.

## W06-9 (P3) — Windows-GUI-only keys offered as editable with false `[restart]` labels

Root cause: the "Advanced" catch-all swept every unclaimed schema key, so `reduce_motion`,
`mini_x`, `mini_y`, `first_run` (consumed only by the Windows GUI) appeared in the Linux
TUI with a `[restart]` label that never becomes true on this platform. The shared schema
must not change (SettingsStore is FB's file, and the Windows GUI keeps the keys).

Fix: `src/ui/tui/SettingsMenuModel.cpp:57-75` — the model carries its own platform
annotation: `IsWindowsOnlyKey()` (the four keys) folded into `IsHiddenFromLinuxMenu()`,
used at BOTH menu-build sites (kGroupSpecs loop `:124`, Advanced sweep `:148`). The
schema stays byte-untouched; `hotkey_code` is deliberately NOT hidden (cross-platform
legacy fallback when `hotkey_ptt` is empty, per the review note) and `schema_version`
stays (min==max==1).

Tests: `tests/test_tui_model.cpp:667-705` — the four keys are asserted present in
`SettingsStore::Schema()` (shared) and absent from every menu group (Linux), while
`schema_version`/`hotkey_code` remain editable in Advanced; the pre-existing FR-1
coverage test's hidden set is extended to the same six keys
(`tests/test_tui_model.cpp:61-69`, the only sanctioned change to an existing case).

CI must verify at runtime: the Advanced group now lists only Schema Version and Hotkey
Code; none of the four Windows-only keys appears in any group.

## W06-10 (P3) — ghost selected-looking preview row before any group was opened

Root cause: the constructor pre-populates `item_rows_` for group 0, and the item cursor's
`selected` check (`TuiApp.cpp:356` old) lacked the `page() == Items` guard the group
cursor had — at startup the right pane showed row 0 highlighted with a "> " marker while
the groups pane held the real cursor.

Fix: `src/ui/tui/TuiApp.cpp:477-481` — the item `selected` condition now includes
`model_.page() == SettingsMenuModel::Page::Items`; before a group is opened the pane still
previews the rows but carries no cursor (per the finding's suggested minimal fix).

CI must verify at runtime: at startup the items pane shows the first group's rows as a
plain preview with no highlighted row / "> " marker; after Enter, the cursor appears.

## Deviations / notes

- W06-7: Ctrl-C inside the value editor and while an overlay is open still does nothing
  (byte 3 < 32 is not draft input and overlays don't map it). Terminal Ctrl-C works on the
  group/items pages; external SIGINT/SIGTERM work everywhere. The review suggested the
  main-loop mapping as optional; I kept the editor semantics (Esc cancels) untouched.
- W06-7: with a user-set `$ESCDELAY` above 50 ms, a poll tick can land inside ncurses'
  escape-sequence wait; the ESC byte is returned by the following getch, so worst case a
  lone Esc resolves on the next key rather than instantly. Default (25 ms) is unaffected.
- W06-2: `kLabelCols = 22` means the two longest labels ("Spoken Commands Aggressive",
  "Streaming Min Segment Ms") display ellipsized at every width - the label column is
  fixed at 22 columns, so wider terminals gain value room only; the alternative was a
  yet narrower value column. Every value fits the schema
  ranges shown (largest realistic value strings ellipsize safely).
- Local verification tooling (a 1-file ncurses API stub and a scratch row-arithmetic
  harness) lives outside the repo in `/home/z/fe-ncurses-stub` and `/home/z/fe-scratch`;
  nothing inside the repo was added for it.
- `TuiApp.h` intentionally unchanged (no new members were needed).
