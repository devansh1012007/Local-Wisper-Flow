# Local WisperFlow — GUI & TUI UX Polish Roadmap

> **Audit Baseline:** `main` @ `8fc0f59` (post PR #220 dynamic provider-aware language selector & PR #221 Sleep/Quit lifecycle).
> **Scope:** Comprehensive code-grounded UX audit across the **Linux TUI / CLI Onboarding / Tray / Notifications**, **Windows ImGui Core Shell / Overlay Pill / Theme / Tray**, **Studio Pages (`History`, `Insights`, `Dictionary`, `Snippets`, `Transforms`, `Profiles`)**, and **Cross-Platform GUI ↔ TUI Feature Parity**.
>
> *Note: Earlier crash/blocker items (`D1`–`D4`, `D9`–`D14` in `docs/UI_AUDIT.md`) were resolved in R1. This roadmap tracks the current post-R1 polish backlog.*

---

## Executive Summary & Priority Matrix

| Track | `P0` Blocker / Bug | `P1` High-Impact Polish | `P2` Quality-of-Life | `P3` Nice-to-Have | Total |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **1. Linux TUI, CLI, Tray & Notifications** (`TUI-01`–`TUI-18`) | 3 | 9 | 5 | 1 | **18** |
| **2. Windows GUI Core, Overlay, Theme & Tray** (`GUI-01`–`GUI-20`) | 2 | 10 | 6 | 2 | **20** |
| **3. Studio Pages & `SettingsUiModel`** (`STU-01`–`STU-15`) | 3 | 8 | 4 | 0 | **15** |
| **4. Cross-Platform GUI ↔ TUI Parity** (`PAR-01`–`PAR-04`) | 1 | 2 | 1 | 0 | **4** |
| **Total** | **9** | **29** | **16** | **3** | **57** |

### Priority & Effort Legend
- **Priority:** `P0` High-friction bug or broken/destructive UX · `P1` High-impact polish · `P2` Quality-of-life · `P3` Nice-to-have / visual finish
- **Effort:** `S` (< 2 hours) · `M` (2–6 hours) · `L` (1+ day)

### Top P0 Findings Requiring Immediate Attention
1. **`TUI-01`** (`S`) — `Z` (Sleep Daemon) and `Q` (Quit Daemon) are unwired on normal TUI launch (and after `r` reload) until the user opens Hotkeys and activates "Capture Hotkey".
2. **`TUI-02`** (`S`) — `DrawEditor()` displays an unrelated setting label when creating/editing custom cleanup prompts, and editor transitions risk `editor_mode_` / `editor_masked_` leaks.
3. **`TUI-03`** (`S`) — `Q` (Quit Daemon) kills the background daemon immediately on a single keypress with no confirmation (high risk of accidental trigger with Caps Lock).
4. **`GUI-01`** (`S`) — `ApplyImGuiStyle()` compounds `ScaleAllSizes(scale)` on every monitor DPI change without resetting base `ImGuiStyle` fields.
5. **`GUI-02`** (`S`) — `Overlay::SetSavedPosition()` treats negative `(x, y)` coordinates as "unset", snapping the pill back to the primary monitor for users with left/top secondary monitors.
6. **`STU-07`** (`S`) — `DictionaryEditorModel::Dedupe()` is case-sensitive, allows conflicting `from -> to` replacements, and returns remaining count instead of removed count.
7. **`STU-10`** (`S`) — `SnippetsPage` is read-only (`"edit snippets.json"`) with no file path shown, no `Open file` button, no `Reload` button, and no way to view truncated expansions.
8. **`STU-13`** (`S`) — Single-transform `Delete` in `TransformsPage` wipes up to 8,000 characters immediately with zero confirmation modal or Undo toast.
9. **`PAR-01`** (`M`) — Cloud API Key Manager (`K` in Linux TUI) is completely missing from Windows GUI `DrawCloudPage()`, forcing Windows users to manage OS environment variables manually.

---

## Section 1: Linux TUI, CLI Onboarding, Tray & Notifications

### `TUI-01` — `Z` (Sleep Daemon) and `Q` (Quit Daemon) are unwired until pressing Enter on "Capture Hotkey"
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:570-593`, `src/ui/tui/TuiApp.cpp:489-504`, `src/ui/tui/TuiApp.cpp:754-804`, `src/ui/tui/SettingsMenuModel.cpp:1457-1479`
- **Current Behavior:** `model_.SetSleepDaemonFn(...)` and `model_.SetQuitDaemonFn(...)` are only called inside the `else if (rows[model_.item_cursor()].is_action && rows[model_.item_cursor()].label == "Capture Hotkey")` branch of `HandleKey()`. They are not wired in `WireHotkeyCapture()`, the constructor, or after the `r`-key placement-new model rebuild (`TuiApp.cpp:492-504`). Pressing `Z` or `Q` before entering Hotkeys and activating "Capture Hotkey" (or after reloading with `r`) always returns `"sleep not available in this session"` / `"daemon quit not available in this session"`.
- **Proposed UX Polish:** Move `SetSleepDaemonFn()` and `SetQuitDaemonFn()` into `WireHotkeyCapture()` (which is already invoked in both the constructor at line 146 and after `r` reload at line 501).
- **Why It Matters:** Two headline daemon lifecycle shortcuts advertised in Help (`TuiApp.cpp:1263-1264`) are silently broken on every normal TUI launch and after every disk reload.

### `TUI-02` — `DrawEditor()` displays the wrong item label for custom cleanup prompts & risks `editor_mode_` leaks
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:938-945`, `src/ui/tui/SettingsMenuModel.cpp:379-387`, `src/ui/tui/SettingsMenuModel.cpp:570-579`, `src/ui/tui/SettingsMenuModel.cpp:837-843`, `src/ui/tui/SettingsMenuModel.cpp:935-947`, `src/ui/tui/SettingsMenuModel.cpp:1054-1057`
- **Current Behavior:** `DrawEditor()` only reads `model_.editor_key()` when `model_.editor_masked()` is `true`; otherwise it displays `items[model_.item_cursor()].label`. When editing or creating a custom cleanup prompt (`PromptName`, `PromptText`, `PromptEditText`), `editor_masked_` is `false`, so the editor header displays whichever unrelated config key happens to sit under `item_cursor_` instead of `editor_key_` (`"New prompt name (optional)"`, `"Prompt instructions for '...'"`, `"Edit prompt: ..."`). In addition, `SwitchMicPickerToTextEditor()`, `SwitchLanguagePickerToTextEditor()`, `SwitchCaptureToTextEditor()`, `CommitPickerSelection()` (`kPresetCustom`), and `BeginEdit()` do not consistently reset `editor_mode_ = EditorMode::ConfigKey` and `editor_masked_ = false`.
- **Proposed UX Polish:** Display `model_.editor_key()` whenever `editor_key_` is non-empty (or expose `editor_title()` / `editor_mode()` on `SettingsMenuModel`) and reset `editor_mode_ = EditorMode::ConfigKey` and `editor_masked_ = false` in a shared `OpenTextEditor(key, draft)` helper.
- **Why It Matters:** Users creating or editing cleanup prompts see a misleading setting name (e.g., `"Hotkey Ptt"`) while typing prompt instructions, creating confusion about what they are overwriting.

### `TUI-03` — `Q` (Quit Daemon) kills the daemon immediately with no confirmation, and shortcut scope is inconsistent
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:409-441`, `src/ui/tui/SettingsMenuModel.cpp:1469-1479`
- **Current Behavior:** Single-key `Shift+Q` invokes `Action::QuitDaemon` immediately (sending `Command::Quit` or `SIGTERM`), with no double-press or modal confirmation (unlike `q` for closing the TUI when dirty, or `r` for reload). Separately, `K`, `P`, and `g` work from `Groups`, `Items`, and `Picker`, whereas `Z` and `Q` only work from `Groups` and `Items`.
- **Proposed UX Polish:** Add a two-press confirmation guard for `Q` (`quit_daemon_armed_`, mirroring `quit_armed_`/`reload_armed_`): first press flashes `"press Q again to shut down the daemon, or any other key to cancel"`. Make `m`, `Z`, and `Q` consistent across `Groups`/`Items`.
- **Why It Matters:** Pressing `Shift+Q` by mistake (e.g., with Caps Lock on while trying to close the TUI with `q`) abruptly terminates the background dictation daemon without warning.

### `TUI-04` — Help overlay clips its last 3 lines on the advertised `80x24` minimum terminal
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:50-51`, `src/ui/tui/TuiApp.cpp:1242-1270`, `src/ui/tui/TuiApp.cpp:846-850`
- **Current Behavior:** `DrawOverlay()` renders 23 Help lines starting at row 2 (`row = 2` through `row = 24`) with no bounds check against `height - 2` and no scrolling. At `kMinRows = 24`, row 22 is overwritten by `DrawKeyBar()`'s status line and row 23 is overwritten by the reverse-video key bar, hiding the legend lines (`[applies now]`, `[restart]`, `[!]`).
- **Proposed UX Polish:** Arrange Help in two compact columns or add `j`/`k`/`PgUp`/`PgDn` scrolling with a `height - 3` clip guard and scroll indicator.
- **Why It Matters:** Users on the documented minimum `80x24` terminal cannot read the legend explaining `[applies now]`, `[restart]`, and `[!]` markers.

### `TUI-05` — Bottom key bar clips `q:Quit` at 80 columns and hides `g`, `Z`, `Q`, `r`, `L`, `i`
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:1302-1320`
- **Current Behavior:** On `Groups`/`Items`, the hardcoded key bar string `" Enter:Edit  P:Prompts  K:Keys  m:Mic  p:Presets  F2:Save  F5:Restart  ?:Help  q:Quit"` is 84 characters wide; at 80 columns `FitEllipsis(bar, width)` truncates the end to `q:Qu…`. It also omits `g` (Language), `Z` (Sleep), `Q` (Quit daemon), `r` (Reload), `L` (Logs), and `i` (Status). On `Picker`, `Language` uses the generic bar that omits `r: refresh` and `t: custom`, and `ApiKey` omits clear hints.
- **Proposed UX Polish:** Shorten labels to fit cleanly within 80 columns (e.g., `" Ent:Edit g:Lang m:Mic K:Keys P:Prompt F2:Save F5:Rst ?:Help q:Quit"` — 67 chars), adapt dynamically to terminal width (revealing `Z:Sleep`, `L:Log`, `i:Stat`, `r:Reload` when `width >= 100`), and add dedicated `PickerKind::Language` / `PickerKind::ApiKey` / `PickerKind::HotkeyPreset` key bars.
- **Why It Matters:** Users never discover `g` (language picker), `Z`/`Q` (sleep/quit daemon), or `L`/`i` (logs/status) without opening Help, and the main bar visually clips at 80 columns.

### `TUI-06` — No search/filter, scroll counter (`12/102`), scrollbar, or current-selection checkmark in pickers
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/tui/SettingsMenuModel.cpp:321-348`, `src/ui/tui/SettingsMenuModel.cpp:526-560`, `src/ui/tui/SettingsMenuModel.cpp:581-605`, `src/ui/tui/SettingsMenuModel.cpp:642-663`, `src/ui/tui/TuiApp.cpp:1051-1076`
- **Current Behavior:** `DrawPicker()` renders only `"> "` / `"  "` plus `rows[i].label`. There is no incremental search/filter (so finding a language in the ~100-entry `PickerKind::Language` list requires paging down repeatedly), no position counter (`12/102`), no overflow/scroll indicator (`▲`/`▼`), and no checkmark (`✓` / `[current]`) marking the saved value in `MicDevice`, `SttProvider`, `HotkeyPreset`, or `Language` (only `CleanupPrompt` prefixes `[active] ` at line 416).
- **Proposed UX Polish:** Add `/` type-to-filter mode in `SettingsMenuModel` (filtering `picker_rows_` by case-insensitive substring on `label` and `value`), display `[cursor+1/total]` in the picker title row, render `▲`/`▼` scroll cues on top/bottom visible rows when scrolled, and mark the currently stored config value with `✓` (or `[current]`).
- **Why It Matters:** Scrolling blindly through ~100 languages with `j`/`k` or 8-row `PgDn` jumps and no indicator of current selection or position is the highest-friction picker flow in the TUI.

### `TUI-07` — Editor is append-only with no cursor movement, `Home`/`End`, `Delete`, `Ctrl+U`, or inline validation
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:603-651`, `src/ui/tui/TuiApp.cpp:946-962`, `src/ui/tui/SettingsMenuModel.cpp:1060-1081`, `src/ui/tui/SettingsMenuModel.cpp:1170-1239`
- **Current Behavior:** `HandleEditorKey()` only handles `Enter`, `F2`, `F10`, `Backspace`, `Esc`, and raw byte append (`key >= 32 && key < 256`). It ignores `KEY_LEFT`, `KEY_RIGHT`, `KEY_HOME`, `KEY_END`, `KEY_DC`, `Ctrl+U` (21), and `Ctrl+W` (23). `DrawEditor()` always appends a literal `_` at the end of the string (`"Value:  %s_"`). Type/range constraints (`min_value`..`max_value`) are not shown before commit; validation only fires on `Enter` and errors flash transiently on the bottom status line, disappearing on the next keypress (`TuiApp.cpp:287`).
- **Proposed UX Polish:** Track a UTF-8-aware byte cursor `editor_cursor_` in `SettingsMenuModel` supporting Left/Right/Home/End/Delete/Ctrl+U/Ctrl+W and position the real curses cursor with `move(5, ...)` instead of drawing a fake `_`. Show an inline type/range hint row (e.g., `Int [0..5000]`, `Double [0.000..1.000]`) and render `editor_error_` persistently in-pane until fixed.
- **Why It Matters:** Fixing a typo near the start of a long `whisper_model_path` or `llm_model_path` currently forces the user to backspace and retype the entire path.

### `TUI-08` — Global shortcuts `g` / `m` permanently hijack `group_cursor_` and `item_cursor_` and exit to the wrong page
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/SettingsMenuModel.cpp:1329-1343`, `src/ui/tui/SettingsMenuModel.cpp:1413-1456`
- **Current Behavior:** `Action::OpenLanguagePicker` and `Action::OpenMicPicker` loop through `group_names_` and overwrite `group_cursor_`, `item_cursor_`, and `item_rows_` to locate `target_key`/`mic_device`. When the user presses `Esc` in the picker, `Action::Back` unconditionally sets `page_ = Page::Items` (`SettingsMenuModel.cpp:1330`), losing the page and selection the user originally came from (e.g., `Groups` or `Cleanup & commands`).
- **Proposed UX Polish:** Store `picker_return_page_`, `picker_return_group_`, and `picker_return_item_` before opening a shortcut-triggered picker and restore them on `Back` (cancel).
- **Why It Matters:** Users who press `g` or `m` to check their language or mic and hit `Esc` are unexpectedly teleported into `Speech & STT` instead of returning where they were.

### `TUI-09` — Unsaved-changes state is invisible on most pages and lacks per-row dirty markers; no-op edits dirty the store
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:877`, `src/ui/tui/SettingsMenuModel.cpp:803-805`, `src/ui/tui/SettingsMenuModel.cpp:866-868`, `src/ui/tui/SettingsMenuModel.cpp:1229-1241`, `src/ui/tui/SettingsMenuModel.cpp:1636-1681`
- **Current Behavior:** The dirty indicator is only `" *"` after the title in `DrawGroupsItems()` (`TuiApp.cpp:877`). It is not shown on `Editor`, `Picker`, `HotkeyCapture`, `Log`, or `Help`, and `ComposeItemRow()` never marks modified rows even though `dirty_keys_` is already maintained (`SettingsMenuModel.h:401`). In addition, committing the exact same string/int/double/picker value unconditionally sets `dirty_ = true` and inserts the key into `dirty_keys_`.
- **Proposed UX Polish:** Show a persistent `[N unsaved]` tag in the header/status bar across all views when `dirty_` is true, add a `*` marker on dirty rows in `ComposeItemRow()`, and compare new value vs. current store value before marking dirty.
- **Why It Matters:** Opening a setting and pressing `Enter` without changing anything triggers false `"unsaved changes"` prompts on quit/reload/restart, while genuine edits are hard to track across groups.

### `TUI-10` — Unused color pairs & monochrome `[!]`, errors, `[applies now]`, `[restart]`, and `on`/`off` indicators
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:218-226`, `src/ui/tui/TuiApp.cpp:911-918`, `src/ui/tui/TuiApp.cpp:1286-1295`
- **Current Behavior:** `TuiApp::Run()` initializes 4 color pairs (`1`=Cyan selection, `2`=Yellow status, `3`=Green on/saved, `4`=Magenta hot-apply marker), yet pairs `3` and `4` are never used anywhere in `TuiApp.cpp`. Every item row renders label, value, `on`/`off`, `[applies now]`, `[restart]`, and `[!]` conflict tags in a single color. Status line checks `has_colors()` instead of the computed `color_ok` (`NO_COLOR`) flag.
- **Proposed UX Polish:** Store `color_ok_` as a member and guard all `attron(COLOR_PAIR(...))` with it. Apply pair `3` (green) to `[applies now]` and `"on"`, pair `2` (yellow) or a new pair `5` (red) to `[!]` / `CONFLICT:` / save errors, and pair `4` (magenta) or `A_DIM` to `[restart]` (preserving text symbols so `NO_COLOR` remains accessible).
- **Why It Matters:** Semantic color coding makes scanning live-reloadable vs. restart-required keys, conflicts, and errors dramatically faster while cleaning up dead color setup.

### `TUI-11` — `LinuxTray` has no Sleep menu item or `Sleeping` state (parity gap with TUI `Z` and trigger socket)
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/os/LinuxTray.h:41-63`, `src/os/LinuxTray.cpp:32-112`
- **Current Behavior:** `BuildTrayMenu()` only offers `Status`, `Pause/Resume Dictation`, `Open Settings`, `Restart Daemon`, and `Quit`. There is no `Sleep` / `Unload Models` menu item (`kMenuIdSleep` / `LinuxTrayAction::Sleep`) and no `LinuxTrayState::Sleeping` state, even though the daemon supports `Command::Sleep` (used by the TUI's `Z` shortcut at `TuiApp.cpp:575`).
- **Proposed UX Polish:** Add `kMenuIdSleep = 7`, `LinuxTrayAction::Sleep`, and `LinuxTrayState::Sleeping` (icon `weather-clear-night-symbolic` or `media-playback-pause-symbolic`, tooltip `"Sleeping — models unloaded; press hotkey to wake"`), and wire `LinuxTrayAction::Sleep` in the daemon's tray poll loop.
- **Why It Matters:** Users who keep the daemon running in the tray have no desktop-accessible way to unload Whisper/LLM models to free RAM/VRAM without opening the TUI or running a CLI command.

### `TUI-12` — Log viewer hardcodes `"%.79s"` width truncation, has no scrolling, and can slice UTF-8 characters
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:156-158`, `src/ui/tui/TuiApp.cpp:732-752`, `src/ui/tui/TuiApp.cpp:1204-1213`
- **Current Behavior:** `ShowOverlay(OverlayPage::Log)` loads the last 200 lines into `log_lines_`, but `DrawOverlay()` always pins to the bottom `height - 4` lines with zero scroll support (`HandleOverlayKey()` ignores `j`/`k`/`Up`/`Down`/`PgUp`/`PgDn`). Each line is formatted with `mvprintw(row, 1, "%.79s", ...)`, which wastes horizontal space on wide terminals and can slice multi-byte UTF-8 sequences mid-character.
- **Proposed UX Polish:** Replace `"%.79s"` with `SettingsMenuModel::FitEllipsis(log_lines_[i], width - 2)`, add `log_scroll_offset_` controlled by `j`/`k`/`Up`/`Down`/`PgUp`/`PgDn`/`G`, and show `[line X/Y]` in the title bar.
- **Why It Matters:** Users inspecting long error messages or earlier log lines before the last screenful cannot read or scroll through the 200 lines already loaded in memory.

### `TUI-13` — `LinuxNotifier` stacks duplicate toasts instead of replacing in-place and uses a single mic icon for errors
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/os/LinuxNotifier.cpp:12`, `src/os/LinuxNotifier.cpp:123-129`, `src/os/LinuxNotifier.cpp:160-175`
- **Current Behavior:** `Deliver()` invokes `notify-send` with a fixed `--icon audio-input-microphone` for every notification (start cues, status updates, and errors) and never passes `--replace-id` or `--hint=string:x-canonical-private-synchronous:local-wisper-flow`. `NotifyError()` also hardcodes `Urgency::Normal` and `timeout_ms = 6000`.
- **Proposed UX Polish:** Use `dialog-error` for `is_error == true` (and `audio-input-microphone` for cues), pass `--hint=string:x-canonical-private-synchronous:lwf-status` for replaceable status cues so rapid states update in place, and allow `Urgency::Critical` for severe/action-required errors.
- **Why It Matters:** Desktop notification trays (GNOME/KDE/dunst) accumulate stale `"Listening..."` bubbles alongside errors, and error toasts look visually identical to normal mic cues.

### `TUI-14` — `LinuxNotifier` error collapsing fails on alternating error messages
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/os/LinuxNotifier.cpp:194-229`
- **Current Behavior:** `pending_error_` only holds a single `key`. If error A and error B alternate rapidly within the 60s repeat window, each new key immediately flushes the previous aggregate (`Deliver(lock, fire.item, fire.count)` at line 218) and resets `pending_error_`—bypassing the repeat-collapse window completely.
- **Proposed UX Polish:** Track a small bounded map/LRU (e.g., last 8 error keys) of `{last_sent_time, suppressed_count}` so alternating errors are independently throttled and still emit `(xN)` summaries when flushed.
- **Why It Matters:** Two co-occurring failures (e.g., audio underrun + clipboard error) can spam the user's desktop with unthrottled toast notifications.

### `TUI-15` — `ConfirmRestart` dialog hides which keys are unsaved and doesn't distinguish live-reload vs. restart-only edits
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:1182-1196`, `src/ui/tui/SettingsMenuModel.cpp:1480-1491`, `src/ui/tui/SettingsMenuModel.cpp:1566-1574`
- **Current Behavior:** `DrawConfirmRestart()` only says `"You have unsaved settings changes."` with `s`/`d`/`Esc` options. It never lists which keys are dirty or whether a restart is actually needed (`ChangedRestartOnlyKeys()` is empty when all edits are `hot_apply`). When `dirty_` is `false`, `F5`/`R` restarts immediately without confirming.
- **Proposed UX Polish:** List up to 4 dirty keys (highlighting restart-only ones) inside `DrawConfirmRestart()`, and when `ChangedRestartOnlyKeys().empty()`, add a hint `"tip: all changed keys apply live with F2 (no restart needed)"`.
- **Why It Matters:** Users can make an informed choice instead of restarting blindly (or losing unsaved edits) when a live `F2` reload would suffice.

### `TUI-16` — `SetupFlow.cpp` CLI onboarding has numbering gaps and omits API-key/consent status cues
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/cli/SetupFlow.cpp:42-59`, `src/cli/SetupFlow.cpp:86-102`, `src/cli/SetupFlow.cpp:142-151`
- **Current Behavior:** `HotkeyMenuLines()` skips option `3) Keep the current key` when `!has_current`, yet still labels the next options `4)` and `5)` (`1, 2, 4, 5`). `ModelMenu()` hardcodes `9) Skip for now` even when there are only 4–5 models. `SttProviderMenuLines()` names the required env var (e.g., `GNANI_API_KEY`) but does not show whether it is already configured or mention `lwf` TUI key management (`K`) or `stt_consent_accepted`.
- **Proposed UX Polish:** Number menu options sequentially (with `ModelMenu` skip at `rows.size() + 1` or `s`/`0`), and append a concise note in `SttProviderMenuLines()` indicating `K` in the TUI manages secrets in `secrets.env` (`0600`) and cloud providers require consent.
- **Why It Matters:** First-run users see broken menu numbering (`1, 2, 4, 5` or `1..5, 9`) and get no hint on where to enter cloud API keys after picking a cloud provider.

### `TUI-17` — `DrawGroupsItems()` fixed left pane width (`kItemPaneX = 24`) squeezes values at 80 columns and lacks pane dividers
- **Priority:** `P2` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/tui/SettingsMenuModel.h:308`, `src/ui/tui/SettingsMenuModel.cpp:1636-1681`, `src/ui/tui/TuiApp.cpp:880-928`
- **Current Behavior:** `kItemPaneX` is fixed at `24`. At `width = 80`, `value_cols` shrinks to 17 chars (13 when `[!]` is shown), heavily truncating paths like `whisper_model_path`. There is no vertical divider (`│` or `|`) between Groups and Items and no indication of which pane has keyboard focus beyond the `>` cursor.
- **Proposed UX Polish:** Draw a vertical separator column between panes (colored cyan when Items has focus), add `"Groups (n)"` / `"<GroupName> (m)"` column headers, shrink `kLabelCols` slightly on 80-col terminals (widening `value_cols` dynamically when `width > 80`), and show the active key's tooltip/full untruncated value on the status line when idle.
- **Why It Matters:** Long paths and hotkey chords are unreadable at `80x24`, and new users cannot immediately tell whether `j`/`k` will move in Groups or Items.

### `TUI-18` — Status overlay (`i`) lacks live daemon sleep/wake state, active STT provider/language, and `hotkey_ptt` summary
- **Priority:** `P3` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/tui/TuiApp.cpp:1214-1241`
- **Current Behavior:** Pressing `i` (Status) shows daemon PID, session type, hotkey/XTest/toast capabilities, last STT engine, and `Unsaved: yes/no`. It omits the configured `stt_provider`, active language (`whisper_language`/`stt_language`), `hotkey_ptt` binding, active `cleanup_prompt` name, and config/log/secrets file paths.
- **Proposed UX Polish:** Append a concise `Config` section showing `Provider`, `Language`, `PTT hotkey`, `Cleanup prompt`, and `Secrets file` status (set/missing count only, never values), plus a hint line `"r: refresh  L: open log  q/Esc: close"`.
- **Why It Matters:** Gives users a single diagnostic screen (`i`) to verify active configuration without jumping across 4 different groups.

---

## Section 2: Windows GUI Core Shell, Overlay Pill, Theme & Tray

### `GUI-01` — `ApplyImGuiStyle()` compounds `ScaleAllSizes(scale)` without resetting base style
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/theme/ThemePalette.cpp:27-51, 114-116`, `src/ui/MainWindow.cpp:364-368`, `src/ui/Overlay.cpp:347-352`
- **Current Behavior:** `ApplyImGuiStyle()` writes unscaled base values for select fields, then calls `style.ScaleAllSizes(scale)` when `scale != 1.0f`. Any `ImGuiStyle` field not explicitly overwritten (`DisplaySafeAreaPadding`, `TouchExtraPadding`, `CellPadding`, `ColumnsMinSpacing`, `CurveTessellationTol`, `TabRounding`, `SeparatorTextBorderSize`) gets multiplied by `scale` again on every monitor DPI change event (`OnContentScale`). In addition, `ApplyImGuiStyle` sets `style.FontScaleMain = scale` at line 51 while `MainWindow::DrawRail`/`DrawPageChrome` also multiply layout widths/heights manually by `scale`.
- **Proposed UX Polish:** Reset `ImGui::GetStyle() = ImGuiStyle{};` before applying token overrides and calling `ScaleAllSizes(scale)`. Keep `FontScaleMain` synchronized separately from geometry scaling, and verify mixed-DPI transitions (100% → 150% → 125% → 100%).
- **Why It Matters:** Dragging Local WisperFlow between a laptop display and an external monitor progressively warps spacing, padding, and hit targets until restart.

### `GUI-02` — `Overlay::SetSavedPosition()` treats negative `(x, y)` coordinates as "no saved position"
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/Overlay.cpp:248-255`, `src/ui/Overlay.h:52-55`
- **Current Behavior:** `SetSavedPosition(int x, int y)` returns early if `x < 0 && y < 0`, treating that as the unset sentinel. On Windows, secondary monitors positioned to the left of or above the primary display have legitimate negative virtual-screen coordinates (e.g., `(-1200, -400)`).
- **Proposed UX Polish:** Use `std::optional<POINT>` or a sentinel such as `std::numeric_limits<int>::min()` in `SettingsStore` and `Overlay::SetSavedPosition()`.
- **Why It Matters:** Users who drag the overlay pill to a left-hand or upper monitor find it silently snapped back to the primary monitor every time the app restarts.

### `GUI-03` — Rail footer power buttons (`Hide` / `Sleep` / `Quit`) lack spacing, visual hierarchy, tooltips, and quit confirmation
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:549-554, 591-606`
- **Current Behavior:** `Hide`, `Sleep`, and `Quit` are rendered side-by-side with identical default quiet button styling, `ImGui::SameLine()` default 8 px gap, zero tooltips, and no confirmation before `bus_.PostCommand(UiCommandType::Quit)`. Moreover, `bottom_h` (lines 549-550) hardcodes `3.0f * line + 16.0f * scale + 64.0f * scale`, which can misalign or clip buttons at `full_min_h` (520 px) with 12 nav items above them.
- **Proposed UX Polish:** Give `Hide` neutral/primary weight, visually separate `Quit` with subtle `palette.err` text/hover styling, add `SetItemTooltip()` descriptions for all three buttons, add a lightweight `widgets::Modal` quit confirmation when a capture/transcription is in flight (or always, with a "Don't ask again" option), and wrap the nav list in a scrollable child region (`##rail_nav`) so the footer never overlaps nav items at 520 px height.
- **Why It Matters:** Misclicking `Quit` instead of `Hide` or `Sleep` abruptly kills background dictation and drops any in-flight utterance.

### `GUI-04` — Welcome wizard says "Three small steps" for 4 steps, lacks Back/stepper, and dead-ends at Step 3
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:1271-1381`
- **Current Behavior:** Subtitle on line 1272 says `"Three small steps and you are dictating."`, while the steps read `"Step 1 of 4"` through `"Step 4 of 4"`. There is no visual stepper bar and no `Back` button. Step 3 (lines 1341-1368) only lists `models.json` entries as plain `BulletText` and offers `"Skip (I have models)"`—no Download button, no progress indicator, and no Browse button. Step 1 (lines 1278-1324) hides `"Microphone works"` until `level > 0.05f` with no guidance if the mic is muted.
- **Proposed UX Polish:** Update subtitle to `"Four quick steps and you are dictating."`, add a horizontal 4-step indicator (`1 Mic · 2 Hotkey · 3 Model · 4 Try`) and `Back` button on Steps 2–4, keep `"Continue"` visible on Step 1 (disabled with helper tooltip + secondary `"Skip"`), and add `Browse...` + per-model `Download` buttons (using `widgets::ProgressPill` from `src/ui/widgets/Display.cpp:59`) on Step 3.
- **Why It Matters:** New users hit a dead end at Step 3 because the wizard lists models they cannot download or select without closing the wizard and navigating to `Speech`.

### `GUI-05` — Speech page Language `BeginCombo` is unsearchable for 100+ languages
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:980-1083`
- **Current Behavior:** The language selector renders all options from `lang_list_.options` (100+ languages for Whisper/cloud providers) in a flat `ImGui::BeginCombo("##language", preview.c_str())` with no search input, no pinning of `auto` / current selection at top, and `"Custom language / code..."` buried at the very bottom.
- **Proposed UX Polish:** Render a focused `ImGui::InputTextWithHint("##lang_filter", "Search language or code...", ...)` at the top of the combo popup that filters case-insensitively on both `opt.label` and `opt.code`. Pin `auto`/`indic-auto` and the active selection at the top, with an empty-state `"No matching languages — use custom code"` action.
- **Why It Matters:** Scrolling linearly through 100+ items in a small ImGui popup to find a language like Marathi, Japanese, or Portuguese is slow and error-prone.

### `GUI-06` — Speech page Model Path is a bare `InputText` with no Browse button, status badge, or catalog picker
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:888-922`
- **Current Behavior:** Users must manually type or paste an absolute filesystem path into `ImGui::InputText("##model_path", ...)` and blur the field (`IsItemDeactivatedAfterEdit`) before validation runs. There is no `Browse...` button (even though `src/os/FileDialogs.h` exists in the repo), no file-size/existence status badge, and no quick-switch to catalog downloads.
- **Proposed UX Polish:** Place a `Browse...` button inline on the right of `##model_path` wired to the OS file dialog filtered to `*.bin` / `*.gguf`, and display an inline status pill (valid file + size, or error).
- **Why It Matters:** Typing full Windows paths to Whisper model files by hand is high-friction and the most common cause of misconfiguration.

### `GUI-07` — Speech page lacks a live Microphone Test / Level Meter
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:924-978`
- **Current Behavior:** The Speech page lets users pick a `mic_device` and click `Refresh list`, but provides no live level meter or `Test mic` toggle—even though `MicPreview` is already implemented and used in Welcome Step 1 (`src/ui/MainWindow.cpp:1292-1306`).
- **Proposed UX Polish:** Add a `Test microphone` toggle button next to `Refresh list` that starts a scoped `MicPreview` on the currently selected `mic_device` and renders a live `ProgressBar` / level meter with peak indicator (stopped automatically when leaving the Speech page or toggling off).
- **Why It Matters:** Users switching headsets or USB mics currently have to dictate blindly to verify they picked the right input device.

### `GUI-08` — Cloud page lacks expected environment-variable detection and a live "Test connection" button
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:1099-1179`
- **Current Behavior:** Lines 1165-1175 state `"Cloud is active only while the provider API key is present in the environment"`, without naming which environment variable is expected for the selected provider, indicating whether it is currently detected, or offering a `"Test connection"` button. *(See also `PAR-01` for in-app API key storage and `PAR-03` for the missing `stt_cloud_dictionary_off` toggle.)*
- **Proposed UX Polish:** Display the exact expected credential/env-var name for the active provider (`gnani`, `elevenlabs`, `muse`) with a live status pill (`Detected` / `Missing`), and add a `"Test connection"` button that runs a lightweight async API health/language probe showing latency or actionable error feedback (e.g., 401 invalid key vs. network timeout).
- **Why It Matters:** Users enabling cloud STT currently have no way to diagnose why requests silently fall back to local Whisper when a key is misspelled or expired.

### `GUI-09` — Home page Status & Trust cards drift out of sync with Sleep & Cloud state
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:712-752, 768-778`
- **Current Behavior:** While `DrawRail` (lines 556-590) correctly checks `sleep_state_fn_()` and shows `Sleeping` / `Waking up...`, `DrawHomePage` ignores `sleep_state` completely and reports `Ready` (`"Hold the hotkey to dictate."`). Likewise, the `Trust` card (lines 773-774) statically says `"Everything runs on this computer. Cloud speech is off."` even when cloud STT is enabled and consented.
- **Proposed UX Polish:** Extract a shared `ResolveStatus(fsm, settings, sleep_state)` helper used by both `DrawRail` and `DrawHomePage`. Update the `Trust` card dynamically to reflect active `stt_provider` + `stt_consent_accepted` (naming the provider and linking to the Cloud page when active).
- **Why It Matters:** Contradictory status text (`Sleeping` in the left rail vs. `Ready` in the main card) and falsely claiming cloud is off undermine user trust in privacy indicators.

### `GUI-10` — Cleanup page uses raw slider format strings, keeps controls active when disabled, and lacks Reset defaults
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:1181-1226`
- **Current Behavior:** `DrawCleanupPage` embeds labels inside slider format strings (`"skip short: %d words"`, `"give up after %d ms"`), leaves dependent sliders and `Aggressive spoken commands` visually enabled when `cleanup_enabled` is off, and provides no `Reset to defaults` action. *(See also `PAR-02` for Cleanup Prompt mode selection parity.)*
- **Proposed UX Polish:** Place explicit labels above each slider (`Minimum words before cleanup`, `Cleanup timeout (ms)`), wrap dependent controls inside `ImGui::BeginDisabled(!enabled)`, and add a `Reset defaults` button.
- **Why It Matters:** Visual disabled state prevents users from tweaking sliders that currently have no effect, and proper labels improve scannability.

### `GUI-11` — Overlay pill has no `Sleeping` / `Waking` state indicators
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/core/OverlayModel.h:20`, `src/ui/Overlay.cpp:450-546`
- **Current Behavior:** `PillState` only defines `{Hidden, Ready, Listening, Thinking, Done, Paused, Attention}`. Even though `MainWindow::DrawRail` tracks `sleep_state` (`0=Awake, 1=Sleeping, 2=Waking`), the floating overlay pill never distinguishes sleeping or waking from `Ready` or `Paused`.
- **Proposed UX Polish:** Add `Sleeping` and `Waking` to `OverlayModel::PillState`: render `Sleeping` with a dim muted dot + crescent/`z` glyph and `"Sleeping"` label, and `Waking` with an amber (`palette.warn`) pulsing ring (static when `reduce_motion` is true) and `"Waking..."` label.
- **Why It Matters:** Users relying on the floating pill while the main window is hidden get zero feedback when models are unloaded or reloading after pressing the hotkey.

### `GUI-12` — Windows tray menu missing `Sleep`/`Wake` item, live status tooltip, and `settings.Save()` on Enable toggle
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/os/WindowsTray.cpp:22-27, 81-109, 127-149, 253`
- **Current Behavior:** The tray context menu only has `Enable dictation`, `Settings...`, `History...`, `Open logs folder`, `Start with Windows`, and `Quit`. It lacks a `Sleep` / `Unload models` item (unlike `MainWindow::DrawRail` lines 594-601), hardcodes the tooltip to `L"Local WisperFlow"` at line 253 regardless of state, and `kMenuEnable` (lines 84-88) toggles `dictation_enabled` in memory without calling `settings.Save()`.
- **Proposed UX Polish:** Add a `Sleep (unload models)` menu item (disabled or switched to `Wake models` while sleeping/waking) wired via `UiBus`, add `SetTooltipStatus(const std::string& status)` calling `Shell_NotifyIconW(NIM_MODIFY, &data)` on state changes (e.g., `"Local WisperFlow — Sleeping"`), and persist `dictation_enabled` via `settings.Save()` on `kMenuEnable`.
- **Why It Matters:** Users who keep the main window hidden in the tray should have direct access to model sleep, persistent pause toggles, and live hover state.

### `GUI-13` — Privacy & About pages are bare stubs missing folder shortcuts, diagnostics copy, and conditional cloud wording
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:1228-1269`
- **Current Behavior:** `DrawPrivacyPage` only has `Log transcript text` and a static line `"No telemetry. No network calls except explicit model downloads."`—no `Open logs folder` or `Open data folder` buttons, and no link to History retention. `DrawAboutPage` only prints version and a 2-line blurb unconditionally claiming `"All processing stays on this machine."` with no copy-diagnostics button, build/commit info, or docs/license links.
- **Proposed UX Polish:** On `Privacy`: add `Open data folder`, `Open logs folder`, a `Manage history retention` jump link, and conditional cloud wording. On `About`: add `Copy version & diagnostics` (version, active provider, OS, DPI scale), clickable docs/GitHub/license links, and accurate local vs. hybrid cloud disclosure.
- **Why It Matters:** Users troubleshooting issues or auditing privacy currently have to hunt through tray menus or File Explorer to reach logs and config files.

### `GUI-14` — No Light-Mode toggle or OS theme sync despite full `kLightPalette` token support
- **Priority:** `P2` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/theme/ThemePalette.h:64-80`, `src/ui/MainWindow.cpp:64, 105, 111, 225, 367, 374, 419, 483, 491, 536, 541, 560-576, 619, 673, 693-701, 722-735, 830-875, 918, 1165, 1222, 1246, 1353, 1361`, `src/ui/Overlay.cpp:42, 191, 350, 447-570, 669-674`
- **Current Behavior:** `ThemePalette.h` already defines both `kDarkPalette` ("Hunter and Brass") and `kLightPalette` ("Ivory and Navy") with WCAG contrast testing, and `src/ui/widgets/*` accept `const Palette&`. Yet `MainWindow.cpp` and `Overlay.cpp` hardcode `using lwf::ui::kDarkPalette;` everywhere and expose no Theme selector.
- **Proposed UX Polish:** Add a `theme` setting (`system` / `dark` / `light`) in `SettingsStore`, resolve Windows OS preference via `AppsUseLightTheme`, store `const Palette* palette_` on `MainWindow` and `Overlay`, and switch live via `ApplyImGuiStyle(*palette_, scale)`.
- **Why It Matters:** Users in bright environments or with light-mode accessibility needs cannot access a light theme that is already built and contrast-verified in the codebase.

### `GUI-15` — Blurry bitmap font & arbitrary `SetWindowFontScale` scaling
- **Priority:** `P2` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:67, 494-496, 611-613, 717-719, 757-759, 770-772, 782-784, 806-808, 890-892, 926-928, 987-991, 1107-1109, 1146-1148, 1188-1190, 1235-1237`, `src/ui/Overlay.cpp:177-179`, `src/ui/theme/ThemePalette.cpp:49-51`
- **Current Behavior:** `MainWindow` loads no TrueType font and scales ImGui's 13 px default bitmap font up to `18/13` and `28/13` via `SetWindowFontScale`, producing jagged, pixelated headings—especially on 125%–200% Windows DPI displays.
- **Proposed UX Polish:** Load a clean sans-serif TrueType font (e.g., bundled Inter or Windows Segoe UI fallback via `AddFontFromFileTTF`) at crisp rasterized sizes matching `metrics::font_page_title_px` (24), `font_card_title_px` (14), `font_body_px` (13), and `font_mini_text_px` (12), rebuilding cleanly on DPI changes.
- **Why It Matters:** Pixelated bitmap headings immediately undermine visual polish on modern high-DPI Windows monitors.

### `GUI-16` — Keyboard navigation & accessibility gaps in rail nav and duplicate `ToggleSwitch`
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:98-113, 524, 634-657`
- **Current Behavior:** `MainWindow.cpp` defines a private `ToggleSwitch` (lines 98-113) instead of reusing `lwf::ui::widgets::ToggleSwitch` (`src/ui/widgets/Buttons.cpp:140-168`), missing both `ImGuiButtonFlags_EnableNav` and the 2 px focus ring (`DrawFocusRing`). `DrawRail` nav items (line 524) use `ImGui::InvisibleButton` without `ImGuiButtonFlags_EnableNav` or focus outlines. `ToggleRow` (lines 634-657) only makes the 52×32 switch clickable, ignoring clicks on the label text.
- **Proposed UX Polish:** Replace the duplicate `ToggleSwitch` with `lwf::ui::widgets::ToggleSwitch`, add `ImGuiButtonFlags_EnableNav` + focus ring to rail nav items, and allow clicking the `ToggleRow` label area to toggle.
- **Why It Matters:** Keyboard-only and low-vision users cannot tab through navigation or see focus state on toggles.

### `GUI-17` — Overlay partial transcript uses fixed 24-byte tail slice instead of pixel width
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/Overlay.cpp:557-571`
- **Current Behavior:** Line 559 hardcodes `constexpr std::string::size_type kPartialTailBytes = 24;`, slices off the front bytes, backs up to a UTF-8 lead byte, and prepends `"..."`. For narrow Latin letters (`i`, `l`, `t`) this wastes half the 140 px pill; for wide CJK/Indic scripts (3 bytes per code point), 24 bytes can be only ~8 characters—and can still clip off the edges because there is no pixel-width check.
- **Proposed UX Polish:** Measure rendered width with `ImGui::CalcTextSize()` against `display.x - 2.0f * pad`, trimming whole UTF-8 code points (preferring word boundaries) from the left until the string fits cleanly with `"…"`.
- **Why It Matters:** Live streaming text looks choppy and clips unpredictably across different scripts and DPI scales.

### `GUI-18` — Single `validation_error_` string on `MainWindow` couples Speech and Cleanup pages
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.h:186`, `src/ui/MainWindow.cpp:155, 161, 529, 909, 917-919, 1202, 1221-1223`
- **Current Behavior:** `MainWindow` stores a single `std::string validation_error_` shared by both `DrawSpeechPage` and `DrawCleanupPage`. Editing another field on the same page or correcting `model_path` before blur leaves stale error banners visible.
- **Proposed UX Polish:** Split into per-field error strings (`model_path_error_`, `cleanup_error_`) and clear each error as soon as its associated field is edited or becomes valid.
- **Why It Matters:** Eliminates confusing stale error banners when fixing form inputs or switching between settings.

### `GUI-19` — Overlay pill `Listening` bars overlap dot rim, `Done` lacks label, and hide skips fade-in reset
- **Priority:** `P3` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/Overlay.cpp:320-328, 337-339, 454-482, 502-510, 533-547`
- **Current Behavior:** In `Listening` (line 470), the 5 level bars start centered at `center.x + 10.0f * scale - group_w * 0.5f`, overlapping the right edge of the 22 px dot and microphone icon. In `Done` (lines 535-540), no `"Done"` status word is drawn below the dot. When `visual.visible` becomes false (lines 320-325), `fade_alpha_` is not reset to `0.0f`, so the next show skips the fade-in animation.
- **Proposed UX Polish:** Offset the level bars cleanly to the right of the dot (or center them below in place of the label when speaking), add `"Done"` to the status label switch, and reset `fade_alpha_ = 0.0f` when hiding.
- **Why It Matters:** Removes visual clutter during dictation and keeps pill state transitions smooth and consistent.

### `GUI-20` — Overlay drag has no cursor affordance or Reset-Position action
- **Priority:** `P3` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/Overlay.cpp:430-433, 576-635`
- **Current Behavior:** The pill is draggable after moving >4 px, but hovering or dragging never changes the mouse cursor (`ImGuiMouseCursor_Hand` / `ResizeAll`). There is no double-click/context-menu or button in `MainWindow` to reset a misplaced pill back to bottom-center.
- **Proposed UX Polish:** Set `ImGui::SetMouseCursor(ImGuiMouseCursor_Hand)` (or `ResizeAll` while `dragging_`) when `hovered_` is true, and add a `"Reset overlay position"` button on the Home or Speech page.
- **Why It Matters:** Users can immediately tell the pill is movable and easily snap it back if dragged into an awkward corner.

---

## Section 3: Studio Pages (`History`, `Insights`, `Dictionary`, `Snippets`, `Transforms`, `Profiles`) & `SettingsUiModel`

### `STU-01` — History: Per-row Copy/Delete actions and Clear All confirmation with Undo
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/pages/HistoryPage.cpp:88-117`
- **Current Behavior:** Rows in `Draw()` render timestamp, `app_profile`, `entry.text`, and `entry.raw` as static wrapped text only. Users cannot copy an entry to clipboard, delete an individual entry, or clear history from this page.
- **Proposed UX Polish:** Add hover/focus-revealed `Copy` and `Delete` buttons on each row (matching `DictionaryPage.cpp:303-336`). Wire `Copy` to `ImGui::SetClipboardText(entry.text.c_str())` + brief `"Copied"` toast, wire `Delete` to a `widgets::Toast` undo window, and add a `Clear all` button behind a `widgets::Modal` confirmation showing exact entry count.
- **Why It Matters:** The #1 reason users open History is to recover a previous dictation or scrub a sensitive entry; read-only rows force manual re-selection or raw `.jsonl` editing.

### `STU-02` — History: App-profile filter, sort toggle, `Ctrl+F`, and "Load more" pagination beyond 200 rows
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/pages/HistoryPage.h:17-23`, `src/ui/pages/HistoryPage.cpp:35-40, 54-55, 118-125`
- **Current Behavior:** Only a free-text search box (`search_buffer_[256]`) is provided. Results are hard-capped at `kHistoryRowLimit = 200` and the footer prints `"Showing the first 200 entries."` with no pagination, sort toggle, or `app_profile` filter.
- **Proposed UX Polish:** Add an `App` filter dropdown populated from distinct `entry.app_profile` values, a `Sort` toggle (`Newest first` / `Oldest first`), a `Load 200 more` button incrementing `row_limit_` whenever `rows.size() >= row_limit_`, and `Ctrl+F` shortcut focus parity with `DictionaryPage.cpp:165-171`.
- **Why It Matters:** Heavy users quickly exceed 200 dictations and cannot locate older transcripts or isolate dictations from a specific app without opening the raw file.

### `STU-03` — History: Replace hardcoded `.tsv` side-by-side export with Save-As / format & scope selector
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/HistoryPage.cpp:134-158`
- **Current Behavior:** Clicking `Export...` immediately writes `history-export-<epoch>.tsv` into `history_path_`'s parent folder with no dialog, format choice, or indication of whether it exports all rows or filtered search results. The `"Exported"` status disappears after `1.5f` seconds without showing the filename.
- **Proposed UX Polish:** Open a native save dialog (or lightweight modal) offering format (`TSV`, `JSONL`, `Plain text`) and scope (`All entries` vs. `Current search results`), and show a toast with the exported filename and an `Open folder` action.
- **Why It Matters:** Standard UI convention expects a dialog for `Export...`, and users often want `.txt` or `.jsonl` for filtered subsets rather than an unannounced `.tsv` next to internal app data.

### `STU-04` — Insights: Replace hardcoded `"Ctrl + Win"` hotkey string in empty state
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/InsightsPage.h:32`, `src/ui/pages/InsightsPage.cpp:150-152`
- **Current Behavior:** `kEmptyHint` is hardcoded to `"No dictations yet. Hold Ctrl + Win to start."` regardless of the user's configured push-to-talk hotkey.
- **Proposed UX Polish:** Pass the active hotkey display string (or `SettingsStore&`) into `InsightsPage` so the empty state formats the user's actual bound shortcut (falling back to a generic prompt if unset).
- **Why It Matters:** After rebinding the PTT chord, telling a first-time user to press the wrong hotkey breaks onboarding and erodes trust.

### `STU-05` — Insights: Fix reversed `More → Less` heatmap legend and add date/word tooltips & weekday labels
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/InsightsPage.cpp:39-63, 240-245`, `src/ui/pages/InsightsPage.h:136-139, 185-222`
- **Current Behavior:** `DrawLegend()` draws `"More" [4][3][2][1] "Less" [empty]` (descending left-to-right, opposite of standard contribution heatmaps) and places the empty cell *after* `"Less"`. `ActivityWindow` discards per-day counts/dates once mapped into `levels`, so `widgets::ActivityGrid` has no weekday labels and no hover tooltip showing exact date + word count.
- **Proposed UX Polish:** Flip the legend to `"Less" [0][1][2][3][4] "More"`. Retain `std::vector<std::pair<std::string, std::int64_t>> day_details` in `ActivityWindow` so hovering any cell shows e.g. `"2026-12-28 · 342 words"`, and add faint weekday initials (`S M T W T F S`) along the axis.
- **Why It Matters:** Reversed legends misread intensity at a glance, and an unlabeled 5×7 grid gives users no way to inspect which day spiked.

### `STU-06` — Insights: Add Total Words KPI, share percentages on Top Apps, and time-range selector
- **Priority:** `P2` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/pages/InsightsPage.h:45-46, 143-176, 258-280`, `src/ui/pages/InsightsPage.cpp:133-156, 209-217`
- **Current Behavior:** `DrawAveragesRow()` shows only Spoken WPM and Written WPM (`total_words` is computed in `InsightsSummary` line 262 but never rendered as a top-level KPI). `TopAppsFor()` hard-caps at `kTopAppRows = 4` with no `"+N other apps"` summary or `%` share. `SummarizeSnapshot()` aggregates all-time stats with no `7d / 30d / All time` selector.
- **Proposed UX Polish:** Add a compact `7d | 30d | All time` `TabRow` in the header, show `TOTAL WORDS` alongside Spoken/Written WPM, append `" (<X>%)"` to `PillLabel()`, and render a muted `"+N other apps"` line when `by_app.size() > kTopAppRows`.
- **Why It Matters:** Without a time-window filter, early slow dictations permanently dilute WPM averages, and total words is the most motivating headline metric.

### `STU-07` — Dictionary: Make `DictionaryEditorModel::Dedupe()` case-insensitive, conflict-aware on `from`, and fix return value
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/core/SettingsUiModel.cpp:103-118`, `src/core/SettingsUiModel.h:45`
- **Current Behavior:** `DictionaryEditorModel::Dedupe()` uses case-sensitive `std::set<std::string>` for `words` and keys `replacements` on `(r.from, r.to)` instead of `r.from` alone—so `"API" -> "A.P.I."` and `"API" -> "api"` both survive deduplication as conflicting rules. Furthermore, it returns `seen_words.size() + seen_pairs.size()` (remaining count) rather than the number of duplicates removed.
- **Proposed UX Polish:** Fold keys to lowercase before deduping, dedupe `replacements` by normalized `from` (surfacing conflicting `to` targets for user resolution), return a `DedupeResult { remaining, removed, conflicts }`, and apply the same audit to `SnippetEditorModel::Dedupe()` (`SettingsUiModel.cpp:132-140`).
- **Why It Matters:** Conflicting replacements produce non-deterministic dictation substitutions, and returning remaining count instead of removed count misleads any caller showing `"Removed N duplicates"`.

### `STU-08` — Dictionary: Add CSV/TXT bulk import/export, tab counts, and inline duplicate warning
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/pages/DictionaryPage.cpp:164-205, 344-391`, `src/ui/pages/DictionaryPage.h:43-54`
- **Current Behavior:** Users can only add/edit words one at a time via the modal (`Add new`). There are no Import/Export buttons in the toolbar even though `DictionaryStore::Source::Imported` already exists (`DictionaryPage.h:46-47`). The `All` vs. `Personal` tab shows no item counts.
- **Proposed UX Polish:** Add `Import...` (CSV/newline-delimited TXT with preview showing new vs. duplicate vs. conflict count) and `Export...` buttons to `DrawToolbar()`. Display item counts on tab labels (`All (N)`, `Personal (M)`), and show an inline warning in `DrawDialog()` if the entered phrase already exists case-insensitively.
- **Why It Matters:** Onboarding technical jargon, team names, or domain vocabulary one modal at a time is tedious; bulk import/export is essential for migrating across machines.

### `STU-09` — Dictionary: Handle `SetStarred` / `Save()` failures and show subtle row action affordance at rest
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/DictionaryPage.cpp:125, 195, 303-322`
- **Current Behavior:** `store_.Load()` (line 125), `store_.Reload()` (line 195), `store_.SetStarred(...)` (line 320), and `store_.Save()` (line 321) all discard return values with `(void)`. `Star`/`Edit`/`Delete` buttons only render when `hovered || focused` (line 303), giving no visual hint that rows are interactive at rest.
- **Proposed UX Polish:** Surface a toast/inline error banner when `Load()`, `Reload()`, or `Save()` fails, and render a faint star icon or chevron on rows at rest so discoverability does not rely solely on mouse hover.
- **Why It Matters:** Silent save failures make users believe a newly starred or edited word persisted when it was lost on disk.

### `STU-10` — Snippets: Read-only dead end with no file path, "Open snippets.json", "Reload", or expansion preview
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/SnippetsPage.cpp:81-114, 171-197`, `src/ui/pages/SnippetsPage.h:28-35, 81`
- **Current Behavior:** After the KINK-10 port, `SnippetsPage` is strictly read-only (`"Snippets are managed by editing snippets.json"`), yet it provides neither the resolved file path, nor an `Open file` button, nor a `Reload` button. Clicking a row does nothing (line 173), and long expansions are truncated with `"..."` (line 191) with no tooltip or expand view.
- **Proposed UX Polish:** Display the resolved `snippets.json` path, add `Open file` and `Reload` buttons in the header/toolbar, add a hover tooltip or click-to-expand detail pane showing the full untruncated expansion + `Copy expansion` button, and include a minimal JSON example in `kSnippetsEmptyCopy`.
- **Why It Matters:** Telling users `"edit snippets.json"` without showing where the file is, letting them open it, or letting them reload it creates a dead-end workflow.

### `STU-11` — Snippets: Restore validated in-app CRUD with Undo and bulk Import/Export using `SnippetEditorModel`
- **Priority:** `P1` | **Effort:** `L`
- **File(s) & Line(s):** `src/ui/pages/SnippetsPage.h:12-21`, `src/core/SettingsUiModel.h:48-61`, `src/core/SettingsUiModel.cpp:120-154`
- **Current Behavior:** In-app editing, pending-delete-with-undo, and a live `snippet_mode` switcher were removed from `SnippetsPage` because `SnippetStore` only exposes load-time validation, even though `SettingsUiModel::SnippetEditorModel` already exists with `Add`, `Remove`, `Dedupe`, and `Valid` (4000-char cap).
- **Proposed UX Polish:** Add a safe atomic-write persistence path (`AtomicFile`) backing `SnippetsPage` Add/Edit/Delete (reusing `SnippetEditorModel` validation + `DictionaryPage`'s Undo toast pattern), plus a JSON import/export button that runs `Dedupe()` and reports skipped duplicates/conflicts.
- **Why It Matters:** Requiring users to hand-edit JSON to create a voice snippet is a major regression compared to `DictionaryPage` and blocks non-technical users.

### `STU-12` — Transforms: Add inline "Test draft" preview inside the Transform editor sheet
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/pages/TransformsPage.cpp:404-494`
- **Current Behavior:** `DrawEditor()` lets users edit `Name`, `Prompt`, and `Shortcut`, then click `Save` or `Delete`. There is no way to test the unsaved prompt draft from inside the sheet—users must save, close the sheet, paste sample text into `run_buffer_`, click `Run` on the card, wait, and inspect the modal.
- **Proposed UX Polish:** Add a collapsible `"Test draft"` section (or `Test` button) inside `DrawEditor()` that executes the in-memory `edit_prompt_` against `run_buffer_` (or a small inline sample input) and renders a compact diff preview right below without overwriting the saved slot.
- **Why It Matters:** Prompt iteration is trial-and-error; forcing a save-close-run-reopen loop for every tweak wastes time and risks overwriting working prompts with untested drafts.

### `STU-13` — Transforms: Instant Delete with zero confirmation or Undo
- **Priority:** `P0` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/TransformsPage.cpp:486-489, 509-523`
- **Current Behavior:** Clicking `Delete` inside `DrawEditor()` calls `DeleteEdit()` immediately, wiping `name` and `prompt` and calling `store_.Save()` with no confirmation dialog and no Undo toast (unlike `Reset all` at lines 211-213 and 506-540, which has a confirmation modal).
- **Proposed UX Polish:** Trigger a confirmation modal (`"Delete '<name>'?"`) or close the editor and display a `widgets::Toast` with an `Undo` action that restores the saved `TransformStore::Entry` before committing removal.
- **Why It Matters:** One misclick next to the `Save` button permanently destroys a carefully engineered 8,000-character prompt with zero recovery path.

### `STU-14` — Transforms: Opted-out grid dimming without explanation & opaque run error message
- **Priority:** `P2` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/pages/TransformsPage.cpp:236-252, 314-317, 690-694`, `src/ui/pages/TransformsPage.h:31-33`
- **Current Behavior:** When `!OptIn()`, the entire transform grid renders at `0.5f` alpha and `Run` buttons are disabled with no explanatory caption. On run failure, `PollRunResult()` displays the generic toast `"Transform returned no text"` for all failure modes (missing API key, unknown name, network error, LLM timeout).
- **Proposed UX Polish:** Render a compact one-line helper hint above the grid when `!OptIn()` (`"Turn on Opt in above to enable shortcuts and Run."`), and thread a specific error string from `TransformManager::ExecuteTransform` into `OnRunComplete` so the toast names the real cause.
- **Why It Matters:** Dimmed disabled UI without a caption looks broken, and `"returned no text"` gives users no actionable hint on how to fix a misconfigured LLM provider.

### `STU-15` — Profiles: Add live foreground-app matcher, Open/Reload buttons, example empty state, and cross-platform path join
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** `src/ui/pages/ProfilesPage.h:57-64, 73`, `src/ui/pages/ProfilesPage.cpp:54-63, 78-87, 136-143`
- **Current Behavior:** `ProfilesPage` is read-only (`"app_profiles.json"` is file-managed) with no `Open file` or `Reload` button and no way to test which profile matches a given window title or process name. `ProfileFilePath()` (`ProfilesPage.h:63`) hardcodes `"\\"` instead of `std::filesystem::path`. Empty state (`ProfilesPage.cpp:83`) shows only `"No profiles."` with no schema example.
- **Proposed UX Polish:** Add a `"Test app matching"` bar accepting a sample process name / window title (plus a `"Capture active window"` button) highlighting which profile resolves and why, add `Open app_profiles.json` and `Reload` buttons, use `std::filesystem::path` in `ProfileFilePath()`, and include a minimal example rule in the empty state.
- **Why It Matters:** Writing regex rules for `app_profiles.json` blindly is error-prone; a live matcher + Reload button lets users verify rules immediately without restarting.

---

## Section 4: Cross-Platform GUI ↔ TUI Feature Parity Gaps

### `PAR-01` — Cloud API Key Manager (`K` in Linux TUI) is completely missing in Windows GUI
- **Priority:** `P0` | **Effort:** `M`
- **File(s) & Line(s):** Linux TUI: `src/ui/tui/TuiApp.cpp:409-413, 1042-1044, 1118, 1252`, `src/ui/tui/SettingsMenuModel.h:45, 54, 370`. Windows GUI: `src/ui/MainWindow.cpp:1099-1179` (`DrawCloudPage`).
- **Current Behavior:** Linux TUI provides a first-class API key manager (`K` key → `PickerKind::ApiKey`) that writes keys safely to `secrets.env` (`0600`) and never touches `config.json`. Windows GUI's `DrawCloudPage()` only prints `"Cloud is active only while the provider API key is present in the environment."` with no way to view, enter, update, or clear keys in-app.
- **Proposed UX Polish:** Add a `Cloud API Keys` card on `DrawCloudPage()` showing masked configured status (`Set` / `Not set`) for each provider (`gnani`, `elevenlabs`, `muse`, `openrouter`), masked `InputTextFlags_Password` fields backed by Windows Credential Manager / `secrets.env` (never `config.json`), and `Save` / `Clear` actions.
- **Why It Matters:** Windows GUI users selecting a cloud provider have no in-app way to configure or verify their API key and must edit OS environment variables manually.

### `PAR-02` — Cleanup Prompt Modes (`P` in Linux TUI) are missing in Windows GUI
- **Priority:** `P1` | **Effort:** `M`
- **File(s) & Line(s):** Linux TUI: `src/ui/tui/TuiApp.cpp:416-420, 444-452, 767-770, 1044, 1120, 1253`, `src/ui/tui/SettingsMenuModel.h:46, 54, 98-99, 129, 381`. Windows GUI: `src/ui/MainWindow.cpp:1181-1226` (`DrawCleanupPage`).
- **Current Behavior:** Linux TUI has an interactive cleanup LLM prompt manager (`P` key → `PickerKind::CleanupPrompt`) supporting built-in prompt modes and custom prompts that apply live. Windows GUI's `DrawCleanupPage()` exposes only `cleanup_enabled`, `cleanup_min_words`, `cleanup_timeout_ms`, and `spoken_commands_aggressive`—no prompt mode or custom prompt UI.
- **Proposed UX Polish:** Move the prompt-mode core storage out of `os/LinuxCleanupPrompts.{h,cpp}` into `src/core/` and expose a `Cleanup Prompt` card on `DrawCleanupPage()` allowing Windows users to pick modes, create/edit custom prompts, and apply changes live.
- **Why It Matters:** Windows users cannot customize dictation cleanup style (e.g., concise vs. verbatim vs. email) even though the feature is already built and shipped on Linux TUI.

### `PAR-03` — Missing `stt_cloud_dictionary_off` toggle and misleading `"web GUI"` copy on Windows GUI Cloud page
- **Priority:** `P1` | **Effort:** `S`
- **File(s) & Line(s):** `src/ui/MainWindow.cpp:1168-1174` (`DrawCloudPage`)
- **Current Behavior:** `DrawCloudPage()` tells users: `"set stt_cloud_dictionary_off in config.json (or the web GUI's Cloud page) to send audio only - applied after restart."` There is no toggle for `stt_cloud_dictionary_off` on the page, and the text directs Windows desktop users to a `"web GUI's Cloud page"`.
- **Proposed UX Polish:** Add a `ToggleRow("Send personal dictionary terms to cloud provider", !dict_off, ...)` directly inside `card_cloud_consent` wired to `settings_.SetBool("stt_cloud_dictionary_off", ...)` with `restart_needed_ = true`, and remove the confusing `"web GUI"` reference.
- **Why It Matters:** Privacy-conscious users opting into cloud STT currently have to hand-edit `config.json` just to keep their personal dictionary off third-party requests.

### `PAR-04` — 6 Studio Pages exist in Windows GUI but have zero interactive TUI surface on Linux
- **Priority:** `P2` | **Effort:** `L`
- **File(s) & Line(s):** Windows GUI: `src/ui/MainWindow.h:24-25, 136-141, 156-161`. Linux TUI: `src/ui/tui/TuiApp.cpp:409-420, 1252-1253`.
- **Current Behavior:** Windows GUI provides 6 dedicated Studio pages (`History`, `Insights`, `Dictionary`, `Snippets`, `Transforms`, `Profiles`) in the left rail. Linux TUI exposes settings, API keys (`K`), and cleanup prompts (`P`), forcing Linux users onto CLI subcommands (`LibraryCommand`) or raw JSON/JSONL files for all 6 Studio surfaces.
- **Proposed UX Polish:** Phase in compact ncurses sub-views in `TuiApp.cpp` reusing existing core models (`VisibleEntries`, `SummarizeSnapshot`, `DictionaryStore`, `SnippetStore`, `TransformStore`, `AppContextResolver`): start with `H` (History search + yank to clipboard) and `I` (Insights summary table + ASCII heatmap), followed by `D` (Dictionary add/search/delete) and read-only `S`/`T`/`A` browsers.
- **Why It Matters:** Linux users lack visual parity with Windows for everyday inspection tasks (reviewing recent dictations, checking WPM, managing dictionary terms) without memorizing CLI flags.

---

## Section 5: Recommended Execution Waves

### Wave 1 — P0 Bug Fixes & High-ROI Quick Wins (Effort: `S` items, ~1–2 days)
- **Linux TUI:** `TUI-01` (wire `Z`/`Q` in `WireHotkeyCapture()`), `TUI-02` (`DrawEditor()` label & `editor_mode_` reset), `TUI-03` (`Q` double-press confirmation), `TUI-04` (Help overlay `80x24` clipping), `TUI-05` (80-col key bar + picker-specific bars), `TUI-08` (restore cursor/page on `g`/`m` cancel), `TUI-09` (global `[N unsaved]` + no-op edit check), `TUI-10` (wire unused color pairs 3 & 4), `TUI-12` (log viewer scrolling + UTF-8 safe width).
- **Windows GUI:** `GUI-01` (DPI style reset), `GUI-02` (negative multi-monitor overlay coords), `GUI-03` (rail footer hierarchy/tooltips/confirm), `GUI-05` (language combo search filter), `GUI-07` (Speech live mic meter), `GUI-09` (Home Status/Trust sync), `GUI-10` (Cleanup labels/disabled state/Reset), `GUI-11` (Overlay `Sleeping`/`Waking` states), `GUI-12` (Windows tray `Sleep` + dynamic tooltip + persist enable), `PAR-03` (`stt_cloud_dictionary_off` toggle).
- **Studio Pages:** `STU-04` (Insights dynamic hotkey), `STU-05` (Insights legend flip + tooltips), `STU-07` (Dictionary case-insensitive dedupe/conflicts), `STU-10` (Snippets Open/Reload/expand), `STU-13` (Transforms Delete confirmation/Undo).

### Wave 2 — Core UX & Cross-Platform Parity Upgrades (Effort: `M` items, ~3–4 days)
- **Linux TUI & Tray:** `TUI-06` (picker `/` search, `[cursor/total]`, `▲`/`▼`, `✓`), `TUI-07` (full cursor editing + inline validation), `TUI-11` (`LinuxTray` Sleep item & `Sleeping` state), `TUI-17` (pane divider + responsive widths).
- **Windows GUI & Parity:** `PAR-01` (Cloud API Key Manager in Windows GUI), `PAR-02` (Cleanup Prompt Modes in Windows GUI), `GUI-04` (Welcome wizard 4-step stepper + Step 3 Browse/Download), `GUI-06` (Speech Model Browse button), `GUI-08` (Cloud live connection test + env-var detection), `GUI-14` (Light-mode / OS theme sync), `GUI-15` (TrueType font loading).

### Wave 3 — Studio Depth & Linux TUI Studio Views (Effort: `M`–`L` items)
- **Studio Pages:** `STU-01` (History Copy/Delete/Clear All), `STU-02` (History App filter/Sort/Pagination), `STU-06` (Insights Total Words + time-range), `STU-08` (Dictionary bulk CSV/TXT import/export), `STU-11` (Snippets in-app CRUD + Undo), `STU-12` (Transforms inline Test draft), `STU-15` (Profiles live app matcher + Open/Reload).
- **Linux TUI Parity:** `PAR-04` (interactive `H` History, `I` Insights, `D` Dictionary sub-views in TUI).

### Wave 4 — Quality-of-Life & Visual Polish (`P2`/`P3` finish)
- `TUI-13`, `TUI-14`, `TUI-15`, `TUI-16`, `TUI-18`, `GUI-13`, `GUI-16`, `GUI-17`, `GUI-18`, `GUI-19`, `GUI-20`, `STU-03`, `STU-09`, `STU-14`.
