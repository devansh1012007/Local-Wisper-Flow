# W12 UX walkthrough — post-fix review (2026-12-21)

Scope: end-to-end UX, live CLI in an isolated home (`/tmp/lwf-w12-home`, `XDG_DATA_HOME`/`XDG_CONFIG_HOME`/`XDG_RUNTIME_DIR` redirected) against the Release core build at `build/local-wisper-flow` (commit `33c377d`), plus read-traces of the TUI (`src/ui/tui/*`) and wizard (`src/cli/SetupFlow.cpp`, `Mains.cpp`) which cannot render in this sandbox (no ncurses). Exclusions honored: D-2/3/4/9/10/12, DONE ledger rows, wave-4 FR-1/FR-2 knowns. No mic/model/audio exists here — those error paths are exactly what was exercised.

## Journey grades (cold start / broken config / doctor / report / TUI / wizard)

- **Cold start: C+** — `status` is an honest state screen with zero "what do I do next"; `--help` and `--trigger` errors are good; `model list` dead-ends on source builds; unexplained E-codes.
- **Broken config: C-** — corruption is silently quarantined; `doctor`'s recovery guidance points at a file that no longer exists.
- **Doctor: B** — broad coverage with exact copy-pasteable fixes, but the triage labels contradict ("[FAIL] … (optional)"), the summary doesn't name the failing required row, and "daemon: not running" renders green.
- **Report: F** — `report` destroys the user's `history.jsonl` and leaks the transcripts it promises to redact (FR-14 broken end-to-end; P0 below).
- **TUI (read-trace): A-** — F2 is discoverable everywhere, save/validate states are honest, small-terminal guard is clear; nits: Ctrl-C is a silent no-op, the log overlay cannot scroll.
- **Setup wizard (read-trace): B+** — every step skippable, EOF never silently accepts a default, re-run is incremental, defaults sensible; prompt-parse quirks only.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| U1 | P0 | bug | src/cli/Mains.cpp:322-323 + src/core/HistoryStore.cpp:76-86 | `report` wipes history.jsonl (data loss) and, with it, FR-14 redaction — transcripts in the log tail print verbatim |
| U2 | P1 | bug | src/cli/Mains.cpp:284-310 (ReportMain) | every generated report carries a false "[FAIL] data dir permissions: data dir <missing>" row with a bogus chmod fix |
| U3 | P2 | edge | Mains.cpp StatusMain / Mains.cpp:172,207 / Doctor.cpp:259-260 / SettingsStore.cpp:157 | corrupt config quarantined silently: `status` looks healthy, `doctor`'s fix names a file already renamed to config.json.bad, and the perms row dangles ("config ") |
| U4 | P2 | ux | src/cli/StatusCommand.cpp:5-36 | cold-start `status` shows three problems (daemon dead, model missing, hotkey none) and no next step; exit 0 |
| U5 | P2 | edge | src/cli/Autostart.cpp:275-281 | `autostart enable` without a systemd user manager exits 1 "enabling failed" while the enable actually succeeded — `autostart status` then says "enabled" |
| U6 | P2 | ux | Doctor.cpp:308-322, 283-294 / Mains.cpp:224-229 | doctor triage output: "[FAIL] … (optional)" is self-contradictory, the summary line doesn't name which required row failed, and "daemon: not running" is a green [ok] |
| U7 | P3 | ux | StatusCommand.cpp:12-15, Mains.cpp:123,579,652, SettingsMenuModel.cpp:388 | E-01/E-02/E-03/E-10/E-15 codes shown to users with no decode, though MessageCatalog.cpp has full text + next steps |
| U8 | P3 | ux | src/ui/tui/TuiApp.cpp:145-222, 409-418, 361-370 | TUI nits: Ctrl-C is a silent no-op in raw mode; log overlay shows only the last screenful with no scroll keys; item values truncated at 20 chars with no ellipsis |
| U9 | P3 | nit | main.cpp:1456 / Mains.cpp:89-91, 666-667, 532 | message nits: mistyped subcommand reported as "unknown flag"; source-build `model list/install` dead-end without a fix hint; setup autostart prompt parses "YES" as no; retry prompt says "enter 1-3" for a 2-option menu |
| U10 | P3 | ux | src/cli/Doctor.cpp (Diagnose) | doctor completeness gaps: no TERM check (TUI cold-open), no `systemctl --user is-enabled` drift probe (autostart status has one), no hotkey-conflict (E-04) probe |

## Detail (Observed / Why it hurts / Concrete fix / Confidence)

### U1 (P0, bug) — `report` wipes history and leaks transcripts (FR-14 broken end-to-end)

**Observed** (isolated home, seeded `history.jsonl` with 2 entries and a `logs/lwf.log` containing transcript lines as `debug_log_transcripts=true` would write them):

```
$ cat .local/share/LocalWisperFlow/history.jsonl | wc -l   # before
2
$ build/local-wisper-flow report
report written to …/LocalWisperFlow/report.txt (2059 bytes, 0 transcript phrase(s) redacted)
$ wc -l …/history.jsonl                                     # after
0
$ grep transcript: …/report.txt
  2026-12-21T10:00:05Z DEBUG transcript: Hello, world! This is a secret transcript.
  2026-12-21T10:00:09Z DEBUG transcript: Second utterance alpha.
```

Reproduced twice (also with `--out /tmp/…`, which works otherwise). Root cause: `ReportMain` constructs the store read-only-intent but with compaction parameters of zero — `HistoryStore history(path, /*enabled=*/false, /*keep_raw=*/false, /*max_entries=*/0, /*max_age_days=*/0)` (Mains.cpp:322-323). The constructor unconditionally runs `CompactLocked(NowSeconds())` (HistoryStore.cpp:28): with `max_age_days=0` the cutoff is *now* (every past entry erased) and `max_entries=0` keeps none, then the compaction rewrites `history.jsonl` **empty**. `history.Search("", 50)` therefore returns nothing, `redaction_phrases` is empty, and `RedactLine` (StatusCommand.cpp:39-51) is a no-op — the report's "recent log lines (transcripts removed)" section prints the transcripts verbatim. The unit tests (tests/test_status_report.cpp) hand-populate `model.redaction_phrases`, so the wiring is never exercised (Mains.cpp is app-only).

**Why it hurts**: (a) unconditional data loss — `report` is the "attach this for a maintainer" path, and every run destroys the user's transcript history (the daemon's own retention defaults are 1000 entries / 90 days); (b) the README's privacy promise "`report` redacts transcript text from the log tail before writing anything (FR-14)" is false whenever the log tail carries transcript text. Ships in the .deb (ReportMain is build-independent).

**Concrete fix**: make a disabled store never compact — in `HistoryStore::HistoryStore`, call `CompactLocked` only `if (enabled_)` (a disabled store cannot `Append` either, so compaction is dead work), or add an explicit `LoadReadOnly(path)` factory. Regression test: seed a 2-entry `history.jsonl`, construct `HistoryStore(path, false, false, 0, 0)`, assert `Search("",50).size()==2` **and** the file still has 2 lines; then an end-to-end shape test that the gathered phrases actually flow into `redaction_phrases` (extract the phrase-gathering from `ReportMain` into a testable helper).

**Confidence**: certain — reproduced twice live, mechanism read line-by-line.

### U2 (P1, bug) — every report contains a false required-check FAIL

**Observed**: same isolated home, `doctor` says `[ok] data dir permissions: data dir 0700`, but the report generated moments later says:

```
 [FAIL] data dir permissions: data dir <missing>
        fix: chmod 700 '/tmp/lwf-w12-home/.local/share/LocalWisperFlow'
```

(while `ls` shows the dir exists, mode 0700). Root cause: `ReportMain` builds a `DoctorInputs` for the "capability set" section but never sets `data_dir_mode` / `config_mode` (compare `DoctorMain` at Mains.cpp:206-207); `Diagnose`'s permission row (Doctor.cpp:226-246) then renders `""` as `<missing>` and fails a required check. Every report the tool can generate lies about the user's permissions and recommends a pointless chmod.

**Why it hurts**: the report is the diagnostic-of-record a maintainer triages from and asks the user to run; a phantom required FAIL sends both sides chasing a nonexistent permissions problem, and undermines trust in the artifact overall.

**Concrete fix**: in `ReportMain`'s input block, mirror `DoctorMain`: `in.data_dir_mode = ModeString(data_dir); in.config_mode = ModeString(config_path);` (factor the two input-gathering blocks into one helper so they cannot drift again). Pin with the same test seam `test_doctor.cpp` already uses (mode strings are pure inputs).

**Confidence**: certain — observed in both generated reports; wiring gap read directly.

### U3 (P2, edge) — corrupt config is quarantined silently; recovery guidance points at a vanished file

**Observed** (seeded `{ this is not json ]]` as `config.json`, then ran commands):

- `status` first: output is byte-identical to a healthy defaults install (no mention of corruption), exit 0 — and afterwards `config.json` is gone, replaced by `config.json.bad` (SettingsStore.cpp:157 renames on parse failure; the no-`.bak` path applies defaults with **no log line at all**).
- `doctor` as the *first* command on the corrupt file prints `[FAIL] config: corrupt - defaults were loaded` (good) but the fix is stale the moment it is printed: `fix: edit …/config.json (or delete it to regenerate)` — that file was just renamed to `config.json.bad` by doctor's own `ConfigManager` load.
- Same run, the permissions row dangles because inputs are sampled across the quarantine: `config_exists` is captured before the load (Mains.cpp:172) and `config_mode` after it (Mains.cpp:207):

```
 [FAIL] data dir permissions: data dir 0700, config 
        fix: chmod 700 '…/LocalWisperFlow' && chmod 600 '…/LocalWisperFlow/config.json'
```

- Once any command has quarantined the file, subsequent `doctor` runs report `[ok] config: defaults (no config yet)` — the user never learns their settings were moved, even from doctor. (The quarantine's only log line, when it exists, goes to `/tmp/lwf.log`, because CLI mains never call `Log::Init` and `Log::Write` falls back to the temp dir — Log.cpp:105-108 — not the data-dir log doctor points at.)

**Why it hurts**: a user who hand-edits config.json (the core-build's only settings path — the no-ncurses banner literally tells them to edit it) gets zero feedback that their edits were discarded; the one screen that does mention corruption tells them to edit a file that no longer exists and chmod a ghost.

**Concrete fix**: (a) `StatusMain`: after constructing the ConfigManager, check `CorruptOnLastLoad()` (and the existence of `config.json.bad`) and print `config:  corrupt - quarantined to config.json.bad, using defaults` instead of the bare path; (b) doctor's fix text: `fix: settings were corrupt and saved as config.json.bad - fix the JSON and rename it back (mv config.json.bad config.json), or delete it to start from defaults`; (c) capture `config_mode` before the `ConfigManager` construction (or re-stat after) so the row reads `<missing>`-consistent and doesn't chmod a renamed file.

**Confidence**: certain for all three symptoms (each observed live; ordering read in Mains.cpp).

### U4 (P2, ux) — cold-start `status` gives no next step

**Observed** (fresh isolated home):

```
$ build/local-wisper-flow status
Local WisperFlow 0.1.0
daemon:   not running
session:  headless
engine:   core build (no STT - E-01)
model:    ggml-base.en.bin - missing (E-02)
hotkey:   none
today:    0 dictations, 0 delivered, 0 failed, 0 words
config:   /tmp/lwf-w12-home/.local/share/LocalWisperFlow/config.json
data:     /tmp/lwf-w12-home/.local/share/LocalWisperFlow
EXIT=0
```

A brand-new user sees three problems (daemon dead, model missing, hotkey none) and exit 0, with no pointer to `setup` (the README's "first run" command) or `doctor` (which prints fix lines). Contrast: `--trigger toggle` without a daemon correctly says "is the daemon running? (local-wisper-flow --daemon)". On Wayland without evdev, "hotkey: none" also hides that the `--trigger toggle` fallback is the intended path there.

**Why it hurts**: `status` is the most likely first command after install (it's the "check it works" reflex); as printed it answers "what is the state" but not "what do I do", and the exit code says everything is fine.

**Concrete fix**: one conditional footer in `FormatStatus`, e.g. when no config exists and daemon==0 and model missing: `next: run `local-wisper-flow setup` (guided first run) or `local-wisper-flow doctor` for fix commands`; when session==Wayland and no hotkey backend: append `hotkey fallback on Wayland: local-wisper-flow --trigger toggle`. Keep exit 0 (status is informational).

**Confidence**: high (observed cold and corrupt runs both show the guidance-free shape).

### U5 (P2, edge) — `autostart enable` says "failed" while it actually enabled

**Observed** (sandbox without a systemd user manager; realistic on real boxes from cron/lingering-less contexts):

```
$ build/local-wisper-flow autostart enable
unit file written, but enabling failed: Created symlink '…/.config/systemd/user/graphical-session.target.wants/localwisperflow.service' → '…/localwisperflow.service'.
--now cannot be used when systemd is not running or in conjunction with --root=/--global, refusing.
EXIT=1
$ build/local-wisper-flow autostart status
enabled (unit localwisperflow.service)
```

`Autostart.cpp:275-281` runs `systemctl --user enable --now` as one call and treats any non-zero exit as "enabling failed", dumping systemctl's mixed success+error output (the "Created symlink" line is systemctl *succeeding*). The enable half succeeded — `status` says "enabled" — so the user is told "failed" by one command and "enabled" by the next.

**Why it hurts**: contradictory outcomes destroy trust exactly on the "will it start at login?" question; the message also interleaves a success line under a failure prefix.

**Concrete fix**: split the calls — run `systemctl --user enable` first; if it exits 0 and only the `--now` start fails, re-check and report: `autostart enabled; could not start now (no systemd user manager in this session) - it starts with your next graphical session`. Keep the raw systemctl text only for the true enable failure, prefixed by the failing command: `systemctl --user enable localwisperflow.service failed: <output>`.

**Confidence**: certain for the contradiction (both outputs captured back-to-back); the trigger is an environment edge, hence edge not bug.

### U6 (P2, ux) — doctor's triage labels and summary work against the reader

**Observed** (cold headless run, exit 1): 8 red rows, of which exactly one ("speech engine (build)") is required — but nothing on the screen distinguishes it except the *absence* of the "(optional)" suffix:

```
 [FAIL] speech model: not found (ggml-base.en.bin) (optional)
        fix: local-wisper-flow model install
 …
required checks: FAILED - fix the rows above
```

Three compounding issues: (a) "[FAIL] … (optional)" reads as a contradiction (FAIL, but optional?); (b) the summary "fix the rows above" points at 8 rows when only the required one gates the exit code; (c) ` [ok]   daemon: not running (local-wisper-flow --daemon)` renders a dead daemon with a green check (Doctor.cpp:283-294 hard-codes `row.ok = true`).

**Why it hurts**: doctor is the triage surface; a user with 8 red rows cannot tell which one blocks dictation, and the green "not running" row invites "everything's fine" misreads for the most common real-world failure (daemon not started / crashed).

**Concrete fix**: (a) rename the suffix to "(advisory)" or move it to the row head: ` [adv]  speech model: …`; (b) make the summary name the failures: `required checks: FAILED - speech engine (build); fix commands above (7 advisory rows)` (loop `results` for `required && !ok` names); (c) give the daemon row a third visual state, e.g. ` [idle]  daemon: not running - start: local-wisper-flow --daemon` or mark it `[FAIL] … (optional)` with the start command as its fix line.

**Confidence**: high (output observed; FormatChecks read at Doctor.cpp:308-322).

### U7 (P3, ux) — E-codes surfaced without decode; MessageCatalog exists but isn't consulted

**Observed**: `status` prints `engine: core build (no STT - E-01)` and `model: ggml-base.en.bin - missing (E-02)` (StatusCommand.cpp:12-15; Mains.cpp:123,140); setup prints `(E-02)`/`(E-10)` (Mains.cpp:579,591,601,640-652); the TUI's save status ends `… restart required for: X, Y (E-15)` (SettingsMenuModel.cpp:388). `MessageCatalog.cpp` already holds human text + next steps for E-01..E-15 (e.g. E-02: "No speech model yet. Dictation is unavailable. / local-wisper-flow setup or model install"), and the daemon *does* decode E-01 in its log (main.cpp:1113) — but the CLI printers never consult the catalog, and no user-facing doc (README, installed docs) lists the code table.

**Why it hurts**: codes with no lookup path are noise for exactly the non-technical user the wizard targets; the information is already written, just not wired.

**Concrete fix**: cheapest consistent option — append the catalog next-step once per screen, e.g. status: `model: ggml-base.en.bin - missing (E-02: no speech model - run `local-wisper-flow model install`)`; TUI: drop the raw "(E-15)" and keep the already-human sentence (it already names the keys). Alternatively document the table in the README troubleshooting section and point to it once: `see README "Error codes"`.

**Confidence**: certain (strings read; catalog cross-checked).

### U8 (P3, ux) — TUI nits: Ctrl-C no-op, unscrollable log, silent truncation

Read-trace of `src/ui/tui/TuiApp.cpp`: (a) `raw()` disables ISIG, so Ctrl-C arrives as key 3 and falls through every handler's `default` (HandleKey:217-218, editor:262-270, overlay:286) — a terminal-app reflex does nothing, with no feedback; the quit path is q/F10 only. (b) The log overlay shows only the last `height-4` lines of a 200-line tail (409-418) with no scroll keys ("q: close  L: refresh  F10: quit") — older diagnostic lines are unreachable. (c) Item labels/values are cut at 28/20 chars with no ellipsis (361-370), so a long model path silently masquerades as a short one.

**Concrete fix**: (a) on key 3 set `status_flash_ = "Ctrl-C ignored - press q or F10 to quit (unsaved changes are kept)"` (or treat it as Quit, which already confirms when dirty); (b) add j/k scrolling to the log overlay (offset state, redraw window); (c) append "…" when truncating (`value.substr(0,19) + "…"`).

**Confidence**: high (code-read; TUI cannot render in this sandbox — flagged as read-trace).

### U9 (P3, nit) — CLI message nits

- **"unknown flag" for a mistyped subcommand**: `build/local-wisper-flow statuss` → `unknown flag: statuss (try --help)` (main.cpp:1456) — argv[1] is a subcommand position; fix: `unknown command: statuss (try --help)`.
- **Source-build model dead-end**: `model list` → `warning: models.json not found at …/build/models.json` + `(no models in the catalog - see models.json)`; `model install ggml-base.en.bin` → `unknown model` + empty catalog — no fix hint, though the catalog exists one directory up (repo root; the .deb layout is fine — `CatalogPath()` is exe-relative by design, Mains.cpp:89-91). Fix: extend the warning: `…; copy models.json from the repository root next to the binary (or install the .deb)`.
- **Setup autostart prompt parses "YES" as no** (Mains.cpp:666-667: only "" / y / Y / yes / Yes count): typing "YES" silently skips autostart. Fix: trim + lowercase before comparing.
- **Retry prompt overshoots the menu**: with no current key the menu offers 1-2 but the retry says `enter 1-3:` (Mains.cpp:522,532; ParseChoice max is hard-coded 3). Fix: `enter 1-` << (current > 0 ? 3 : 2).

**Confidence**: certain for all four (first two observed live; last two read).

### U10 (P3, ux) — doctor completeness gaps vs real failure modes

Compared `Diagnose` (Doctor.cpp) against the failure modes a real user hits: covered well — no daemon (informational), no model (E-02/E-03 with hash compare), no mic (sound cards probe), Wayland fallback (E-05 advisory), evdev group (E-06), permissions, corrupt config. Gaps: (a) **wrong TERM / no TERM** — the TUI cold-open dies inside ncurses with the terse `Error opening terminal: <x>.` and no pre-check anywhere (`RunInteractive` gates only on isatty, main.cpp:1300-1304); doctor could probe `TERM` usability (or RunInteractive could catch unset/dumb TERM with `set TERM=xterm-256color or run from a real terminal`). (b) **Autostart drift** — doctor only reports "unit present / not configured" (via `UnitFileExists`/`SystemUnitInstalled`); it never runs `systemctl --user is-enabled` the way `autostart status` does (Autostart.cpp:396-409), so "unit present but disabled" and "enabled but daemon dead" both read as fine. (c) **Hotkey conflict (E-04)** — on an X11 session doctor checks that *a* grab is possible, not that the *configured* key isn't already owned by another app (would need a live test-grab; worth a row if cheap).

**Concrete fix**: add three advisory rows: `terminal (TERM): xterm-256color usable for the settings TUI`, `autostart: enabled|disabled|not configured (systemctl --user is-enabled …)`, and optionally `dictation key: grab test (Right Alt) ok|conflict (E-04: choose a different key in setup)`.

**Confidence**: high for (a)/(b) (code-read of both files), medium for (c) (needs a real X session to validate).

## Verified-clean areas

- **`--help`/`--version`/`--smoke`**: help matches the actual dispatch table in main.cpp (subcommands + flags, all accurate); unknown *flags* get "try --help"; `report --out` with a trailing value and valueless `--trigger` get exact usage errors (R16-3/R16-4 held).
- **`--trigger toggle/cancel` without a daemon**: `daemon not reachable (<socket path>): No such file or directory - is the daemon running? (local-wisper-flow --daemon)` — actionable, names the socket, exit 1.
- **Bare invocation in the core build**: honest banner + the config path + "install libncurses-dev and rebuild for the TUI" — no fake TUI.
- **Report mechanics around the P0**: `--out FILE` writes where asked, output chmod 0600 (Mains.cpp:350), an unwritable target errors cleanly with exit 1; counters section renders "(no usage recorded yet)".
- **Data-dir self-heal**: `chmod 000` on the data dir is silently repaired to 0700 on the next command (DataDir.cpp:77) — no crash, no confusing error; doctor then reports the true state.
- **doctor fix lines**: every red row carries a copy-pasteable command (`model install`, `apt install xclip`, `usermod -aG input`), and the .deb's system-wide unit is correctly counted as present (R14-2).
- **TUI (read-trace)**: F2=save is discoverable on every page (key bar, TuiApp.cpp:475), Help overlay, status overlay "Unsaved: yes (F2 saves)"; validation failures keep the draft and surface "invalid value for <key>"; integer clamping is announced ("clamped to [min, max]"); quit-with-changes double-press names F2; small terminal shows exact "need 80x24" message; EOF/ERR quits with exit 2 when dirty; endwin() on every path; NO_COLOR and ESCDELAY handled.
- **Wizard (read-trace)**: closed stdin = skip, never a silent default (R14-3/R14-7 held in all five steps); model step 9=skip is explicit; the key step saves immediately (Ctrl-C loses nothing completed) and re-runs are incremental ("current: …", "3) Keep the current key"); the download consent names host + size; the final doctor pass + "hold your key, say hello" tells the user what success feels like.
- **Message hygiene sweep**: no ALL-CAPS shouting, no truncated/ellipsized CLI messages, no fprintf(stderr) outside the catalogued sites; terminology (engine/model/provider, dictation key vs hotkey) is consistent across CLI and TUI; `model install` refuses unpinned entries with an exact reason (FR-03) and reports config-save failures honestly (R14-5).
