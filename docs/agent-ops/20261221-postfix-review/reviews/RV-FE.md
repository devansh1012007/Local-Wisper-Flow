# RV-FE — cluster FE (ncurses TUI) post-fix review

Reviewer: RV-FE (read-only). Under review: commit 1ce8c5c (working tree == commit for all
reviewed paths; `git diff 1ce8c5c -- src/ui/tui tests docs` empty). Fixer claims:
`fixes/FE.md`. Original findings: `reports/W06-tui.md` W06-1..10. Sandbox has no ncurses:
TuiApp.cpp reviewed by full code-path reading (no build/run); `SettingsMenuModel.cpp` passed
`g++ -fsyntax-only -std=c++17 -Wall -Wextra -Isrc` (clean). Row arithmetic re-derived by
hand and re-executed in a scratch harness outside the repo (all figures below independent of
the fixer's). Shared test binary intentionally not run (orchestrator: 589/589 + light gates).

## Verdict: APPROVE

All ten checklist items VERIFIED fixed at the cited lines. No blocking defects, no
correctness regressions found. 4 new non-blocking nits, 3 observations (below).

---

## Per-item verification

### W06-1 — overlay F10 bypasses the quit confirm → VERIFIED
- `TuiApp.cpp:392-401`: `HandleOverlayKey(KEY_F(10))` now closes the overlay
  (`overlay_ = OverlayPage::None`) and `return HandleKey(KEY_F(10))` — the identical
  arm-then-confirm path as the main view. Dirty → `Action::Quit` returns `"confirm-quit"`
  (`SettingsMenuModel.cpp:397-406`) → flash is visible on the now-uncovered main view; second
  press → `"quit"` → `HandleKey` false → Run loop `TuiApp.cpp:197-201` quits with
  `dirty ? 2 : 0`. Exit-code contract unchanged.
- No other key path bypasses: overlay `q`/Esc only close (`:388-391`); editor F10 commits the
  draft then routes through `HandleKey` (R09-4 preserved, `:345-359`); `HandleOverlayKey`
  returns false only via the confirmed quit. Non-key exits that skip the confirm are the two
  documented deliberate paths: external signal (`:148-157`, signal ≠ confirmable quit) and
  stdin-gone EOF (R09-3, `:179-183`) — neither is a keypress, both pre-designed.

### W06-2 — rows need 90+ cols, advertised 80 → VERIFIED
- Composition moved into the headless model, width-derived: `ComposeItemRow`
  (`SettingsMenuModel.cpp:524-562`), fed the REAL `getmaxyx` width
  (`TuiApp.cpp:443-445`, drawn at `:486-487`), pane at `kItemPaneX = 24`
  (`SettingsMenuModel.h:84`), groups pane ends at col 21 (`:460`, "> " + 18-char longest
  name) — no overlap.
- Arithmetic hand-verified + scratch-executed: cursor(2) + label(22, ellipsized) + space +
  value(flexes) + space + marker(13, never truncated, never padded) =
  `width - 24` cols, ending at column `width-1`:
  - 80 cols: `24+2+22+1+17+1+13 = 80` exactly, last char at col 79, no wrap (nothing else
    written to that row; item rows stop at `height-3`, never the bottom-right cell).
  - Pathological 200-char value at 80: value_cols = 17 → 16 chars + `…` = 17 display cols.
    Value is ellipsized BEFORE the marker; marker always last (`[restart]` unpadded, so no
    trailing-space wrap at exactly 80 — the old code's `"[restart]   "` padding was part of
    the overflow).
  - 100/120/200: value_cols 37/57/137, line ends at 99/119/199 — exact fit at every width.
  - UTF-8 safe: byte-budget fits (display ≤ bytes; continuation-byte walk-back never splits
    a character); multibyte values only ever under-fill the padded columns.
  - `value_cols < 1` (width < 64) returns `""` — defensive only; the size gate
    (`TuiApp.cpp:412`, kMinCols=80) prevents ComposeItemRow from ever being called below 80.
- Tests `tests/test_tui_model.cpp:707-766` pin: ≤ `width-24` display cols at 80, marker last
  on the line, marker column aligned at exactly 43 regardless of label/value lengths,
  `[applies now]` variant, and widths 100/120/200.

### W06-3 — stoll/stod accepted trailing garbage → VERIFIED
- Int: `SettingsMenuModel.cpp:282-286` — `std::stoll(editor_draft_, &parsed_len)`, reject
  unless `parsed_len == editor_draft_.size()`. Double: `:302-306` — same `stod` rule
  (R09-1 non-finite check retained at `:312-314`).
- Rejection returns the existing `"invalid value for <key>"` error **before** any
  `SetInt`/`SetDouble` → store untouched; `page_` untouched → draft stays open.
- Tests `:512-600`: "60000xyz", "12x3", "60000 ", "0.8junk", "0.8 " all rejected with the
  exact error string while the last good store value survives; clean "30000"/"0.75" still
  commit.

### W06-4 — editor draft drawn uncapped → VERIFIED
- `TuiApp.cpp:511-520`: draft capped to `width - 2 - 8 - 1` (69 at 80) via
  `FitEllipsisTail` (`SettingsMenuModel.cpp:493-521`) — leading `…` + LAST columns, so the
  end being typed stays visible; total line `2+8+69+1 = 80` → ends at col 79, hint row 7
  intact. Full value stays in the model (`EditorInsertByte` uncapped by design). Tests
  `:717-719` pin the tail-fit behavior.

### W06-5 — `r` discards silently + lies about corrupt loads → VERIFIED
- Arm/disarm: `Apply(ReloadFromDisk)` (`SettingsMenuModel.cpp:384-396`) — with `dirty_`,
  first press arms (`"confirm-reload"`, quit disarmed), second returns `"reload"` (arm
  consumed). It is a WARN-then-commit **double-press**, not y/N — same shape as the FR-17
  quit confirm (consistency, and discoverable: the flash states it verbatim
  "unsaved changes - press r again to discard them, or F2 to save",
  `TuiApp.cpp:265-270`, and the help overlay now says "r reload from disk (asks when
  unsaved)", `:567`). Disarmed by navigation (`:409-410` fall-through), new edits
  (`MarkKeyDirty :564-568`), and save attempts (`MarkSaved :420-421` — TuiApp always calls
  it after `Apply(Save)=="save"` via `SaveNow`).
- Honest corrupt message: `TuiApp.cpp:284-296` checks the model's settings seam after
  `config_.Reload()`: `CorruptOnLastLoad()` → `LoadedExistingFile() ? "backup restored" :
  "defaults shown"`; else `ClampedOnLastLoad()` → "reloaded from disk; N values clamped to
  range"; only a clean load says "reloaded from disk".
- Seam getters exist and mean what the messages claim: `SettingsStore.h:44-46` /
  `SettingsStore.cpp:413-425`; semantics verified against `LoadLocked`
  (`SettingsStore.cpp:150-202`): corrupt + parseable `.bak` → `loaded_existing_=true`
  (backup restored ✓); corrupt + no/bad `.bak` or rename-failure → defaults +
  `loaded_existing_=false` (defaults shown ✓); a clean load never sets `corrupt_` (reset at
  `Load() :129-134`). `ConfigManager::Reload()` (`ConfigManager.cpp:6-9`) reloads the store
  in place → `Store()` reference stable → the placement-new model rebuild is safe.
- Tests `:768-802`: clean reload proceeds without asking; dirty asks once then goes;
  navigation disarms; quit/reload arms mutually exclusive (press q, press r → reload
  armed, quit disarmed; press q again → confirm-quit).

### W06-6 — Double clamp silent vs Int reported → VERIFIED
- `SettingsMenuModel.cpp:317-327`: `"clamped to [%.3f, %.3f]"` when `clamped != parsed`
  (same message shape as Int's `"clamped to [min, max]"` at `:291-293`), plain
  `"<key> set"` otherwise. Tests `:602-665` pin "clamped to [1000, 60000]" (Int),
  "clamped to [0.000, 1.000]" (Double, entering 5 for vad_threshold), and in-range silence.

### W06-7 — no SIGINT/SIGTERM handling around getch → VERIFIED
- Handler `TuiApp.cpp:56-60`: `extern "C"` function whose ONLY act is
  `g_tui_signal_quit = 1` on a `volatile std::sig_atomic_t` — no ncurses, no stdio →
  async-signal-safe. Installed `:62-70` with **no SA_RESTART**; installed at `:137`
  before the loop starts polling.
- `timeout(kPollMs=50)` at `:122` — getch returns ERR on the idle tick, so the loop
  observes the flag (no busy spin; see nit N1 for the redraw cost).
- Clean exit path `:148-157`: flag checked at loop top; `guard.active = false`; explicit
  `endwin()` (before the stderr note so it lands on the restored terminal); one stderr
  line when dirty; `return 0` — documented "signal is not the user's confirmable quit".
  Handler stays installed after Run returns, but `RunInteractive` (main.cpp:1421-1449)
  returns `app.Run()` straight into process exit → no exposure.
- Terminal Ctrl-C: byte 3 mapped onto the confirm-then-quit flow on the main pages
  (`:310-315`). In the editor/overlays it still does nothing — documented deviation (N3).
- R09-3 stdin-gone preserved and correctly disambiguated from the idle tick
  (`:160-189`): on ERR, a 0-timeout `poll()` on stdin; pending input → `nodelay` getch
  picks it up as a normal key (no false "stdin gone" on a race); readable-but-empty (EOF,
  read()==0) → quit with `dirty ? 2 : 0` exactly as before; EINTR during poll surfaces as
  `ready < 0` → `continue` → loop-top flag check.
- Fixer's flash-lifetime change (`:190-193`, consumed on next real key instead of inside
  DrawKeyBar) is correct and necessary under 20 Hz ticks — visible until the next keypress,
  same as the old blocking behavior.

### W06-8 — status line silently truncated mid-key → VERIFIED
- `TuiApp.cpp:589-593`: `FitEllipsis(status, width - 1)` drawn from column 1 → at most
  `width-1` display columns with an explicit `…` when cut. Tests `:756-765` pin a
  realistic >79-col E-15 message truncating to exactly 79 display cols ending in `…`.

### W06-9 — Windows-only keys editable with false [restart] → VERIFIED
- `IsWindowsOnlyKey` (`SettingsMenuModel.cpp:67-70`, exactly reduce_motion/mini_x/mini_y/
  first_run) folded into `IsHiddenFromLinuxMenu` (`:73-75`), applied at BOTH menu-build
  sites: kGroupSpecs loop (`:124`) and the Advanced sweep (`:148`).
- Schema untouched (commit 1ce8c5c touches only FE.md, the two model files, TuiApp.cpp,
  the test file — `SettingsStore.cpp` is absent). `hotkey_code` deliberately stays
  (cross-platform legacy fallback, per the W06 note) and `schema_version` stays — both
  asserted still present in rows (`tests/test_tui_model.cpp:702-703`).
- Test count: 18 TEST_CASEs = the 13 pre-existing (all kept; the only sanctioned change to
  an existing case is the coverage test's hidden set extended to six keys,
  `:61-77`) + 5 new (`:512` parse errors, `:602` clamp parity, `:667` hidden keys,
  `:707` fit/row width at 80 + 100/120/200, `:768` reload arm/disarm). All five pin the
  claimed behaviors, not just adjacent ones.
- No MarkSaved interaction: `ChangedRestartOnlyKeys` (`:454-462`) reads `dirty_keys_`,
  which only ever contains edited keys; hidden keys are unreachable from every menu group
  → they can never appear in the save-summary restart list, and the list prints raw keys
  (not schema labels), so nothing hidden can be mislabeled.

### W06-10 — ghost selected preview row → VERIFIED
- `TuiApp.cpp:477-481`: item `selected` now requires
  `model_.page() == SettingsMenuModel::Page::Items` (mirrors the group cursor's guard at
  `:456`). The startup preview keeps showing group 0's rows, without the "> " cursor /
  highlight — the finding's suggested minimal fix, as claimed.

---

## New nits (non-blocking) — 4

- **N1 (perf, W06-7 trade)** — `TuiApp.cpp:141-189`: `DrawFrame()` runs before every
  50 ms-timed `getch`, so an idle TUI repaints ~20×/s (erase + ~30 mvprintw + refresh).
  Not a busy spin and ncurses double-buffering means no flicker, but it is a real idle-CPU
  change vs the old blocking read. Acceptable trade for signal responsiveness; a
  follow-up could redraw only on key / signal / resize / model change.
- **N2 (UX + fix-report accuracy, W06-2)** — `kLabelCols = 22` is fixed
  (`SettingsMenuModel.cpp:532`), so the two longest labels ("Spoken Commands Aggressive"
  26, "Streaming Min Segment Ms" 24) are ellipsized at EVERY width — at ≥90-col terminals
  the old code showed them in full (28-col cut). `fixes/FE.md` deviations claims "(full
  text on wider terminals)" for these labels, which the code does not do (only the VALUE
  column flexes). Cosmetic; make the label column width-derived (min 22) or correct the
  report.
- **N3 (UX, documented)** — terminal Ctrl-C (byte 3) is mapped to confirm-quit only on the
  main pages (`TuiApp.cpp:310-315`); inside the value editor and overlays it is still
  swallowed with no feedback (Esc/close still work; an EXTERNAL signal works everywhere).
  Fixer documented it; still a small inconsistency for the reflex the fix was about.
- **N4 (exit-code consistency)** — signal exit while dirty returns 0 (`:156`) whereas the
  other two dirty-discard paths exit 2 (user quit `:200`, stdin-gone `:182`). Deliberate
  and commented ("signal is not the user's confirmable quit"), and arguably right, but
  callers distinguishing 2 will not see a signal-discard. Worth a line in the CLI docs
  (docs cluster) if the exit-code contract is documented anywhere.

## Observations (not counted, defensive only)

- `poll() < 0` (e.g. EBADF) would hot-loop (`:171-188` treats only `ready > 0` /
  else-continue); unreachable in practice (isatty gate at startup; a closed launching
  terminal produces EOF/EIO, which IS handled). A `ready < 0 && errno == EBADF →
  stdin-gone` branch would be bulletproof.
- Full-consumption parse is asymmetric about whitespace: " 60000" commits (leading ws is
  consumed and counted), "60000 " is rejected. Benign — leading ws commits the intended
  value.
- Keys that map to no model Action (HandleKey `default:`) do not disarm a pending
  quit/reload confirmation. Same property the pre-existing quit arm already had; the
  flash text ("press r/q again") keeps it unambiguous.

## Regressions

None found. Checked specifically: FR-1 grouping (hidden-set change is coverage-consistent),
R09-1 finite check, R09-2 save disarm, R09-3 EOF exit codes, R09-4 editor F2/F10 commit
flow, R09-5 tiny-terminal gate, ESCDELAY/$ESCDELAY override (25 < 50 → unaffected),
KEY_RESIZE, quit-confirm behavior on every path, save/SIGHUP ordering (untouched),
overlay key-bar honesty. Out-of-repo verification tooling referenced by the fixer
(`/home/z/fe-ncurses-stub`, `/home/z/fe-scratch`) exists as claimed; nothing was added to
the repo for it.
