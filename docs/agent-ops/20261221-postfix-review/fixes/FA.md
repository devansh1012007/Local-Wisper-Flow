# FA fix report — report/doctor/status/autostart cluster (P0 wave, 2026-12-21)

Agent: FA (solo wave A1). Files touched (all within the assigned ownership):
`src/core/HistoryStore.cpp`, `src/core/MessageCatalog.h/.cpp`, `src/cli/StatusCommand.h/.cpp`,
`src/cli/Doctor.h/.cpp`, `src/cli/Autostart.h/.cpp`, `src/cli/Mains.cpp`, `src/cli/ModelCommand.h`,
`tests/test_report_redaction.cpp` (new), `CMakeLists.txt` (test registration only).
Nothing committed; tree left dirty for the orchestrator. `src/main.cpp` was NOT touched
(owned by cluster FH — see "Deviations").

## P0 / U1 — `report` wiped history.jsonl and leaked transcripts (FR-14)

Root cause exactly as briefed: `HistoryStore`'s ctor ran `CompactLocked` unconditionally;
with `max_age_days=0` the cutoff was `now`, erasing every entry, then `max_entries=0`
erased the rest, and the survivor list (empty) was renamed over the on-disk file. The
emptied in-memory list also made `redaction_phrases` empty, so the log tail printed
transcripts verbatim.

Fix (defense in depth, both layers):

1. `src/core/HistoryStore.cpp:36-39` — the ctor compacts **only when `enabled_`**: a
   disabled store is READ-ONLY (it cannot `Append`, so startup compaction was dead work
   that could only destroy data). Construction-site audit (as instructed):
   - `src/main.cpp:1043` (daemon, Linux) and `src/main.cpp:452` (Windows) both pass
     `config.Store().GetBool("history_enabled")` with schema-clamped retention
     (10..100000 entries / 1..3650 days). Neither constructs `enabled=false` *and*
     relies on startup compaction — when history is disabled the daemon must not touch
     the file either (same read-only semantics). `HistoryStore::SetEnabled` has no
     production caller (grep-verified), so no other path depends on ctor compaction.
2. `src/core/HistoryStore.cpp:86-105` — `CompactLocked` defensive semantics:
   `max_age_days_ <= 0` skips the age erase entirely; `max_entries_ <= 0` skips the
   count cap. Degenerate args can never wipe. Everything else (tmp+rename, fsync,
   short-write/failure handling) untouched. This also protects the every-100th-append
   compaction path.
3. `src/cli/StatusCommand.h/.cpp:99-119` — the phrase gathering left in `ReportMain` is
   extracted into a pure, testable helper `RedactionPhrasesFromHistory(const HistoryStore&)`
   (the review's suggested regression seam); `ReportMain` (`Mains.cpp:370-385`) now calls
   it over the same read-only construction, which is now safe by (1)+(2).

Tests: `tests/test_report_redaction.cpp` — "read-only construction leaves history.jsonl
byte-identical (P0)" (byte-compare + mtime-compare of the file around the exact
`ReportMain` construction), "degenerate retention args mean unlimited, never wipe (P0)",
"a positive count cap still compacts to the newest entries", "RedactionPhrasesFromHistory
collects text and raw", "report renders [redacted] for transcripts planted in the log
tail (FR-14)".

## U2 (P1) — every report carried a false "[FAIL] data dir <missing>"

`ReportMain` built its own `DoctorInputs` and never set `data_dir_mode`/`config_mode`, so
`Diagnose`'s required permission row rendered `""` as `<missing>` with a bogus chmod.

Fix: the shared input-gathering is factored into `GatherDoctorInputs(data_dir, config_path)`
(`Mains.cpp:180-218`) used by both `DoctorMain` (`Mains.cpp:223`) and `ReportMain`
(`Mains.cpp:365`): session, caps, build flags, config load state, model path resolution,
permission modes, autostart unit presence. The two surfaces can no longer drift. The
permission check is now REAL in every generated report (verified live: the report reads
`[ok] data dir permissions: data dir 0700`).

Tests: "U2: real permission modes render an ok data-dir row, no <missing>" (Diagnose +
FormatChecks over the wired inputs; asserts no `<missing>` anywhere).

## U3 — corrupt config quarantined silently; stale recovery guidance

Three sub-symptoms, all fixed in my files:

- (a) `status` looked healthy while the load renamed the config: `StatusMain`
  (`Mains.cpp:311-327`) captures `CorruptOnLastLoad()` into
  `StatusSnapshot::config_quarantined` and `FormatStatus` (`StatusCommand.cpp:36-46`)
  prints `config: <path> (corrupt - quarantined to config.json.bad, using defaults)`.
  On later runs, while no config.json exists but the `.bad` lingers, status says
  `(no config - the corrupt one was quarantined to config.json.bad)` —
  `config_bad_lingers` (`Mains.cpp:324-327`).
- (b) doctor's fix named a vanished file: `Doctor.cpp:252-288` — the corrupt row now
  says `corrupt - quarantined to <path>.bad (defaults or the last backup loaded)` with
  fix `fix the JSON in the .bad file and rename it back (mv '<path>.bad' '<path>'), or
  delete it to start from defaults`. The lingering-`.bad` case (earlier run quarantined,
  this run silently loads defaults) is now an explicit failing E-14 row with the same
  rename-back fix (`config_bad_exists`, gathered in `GatherDoctorInputs`, `Mains.cpp:203-208`).
- (c) the dangling `config ` perms row: `config_exists`/`config_mode` are stat'ed
  **after** the ConfigManager load (`Mains.cpp:196-202`), so a file quarantined by the
  load reads as `<missing>`-consistent and the row never recommends chmod on a ghost.

Tests: "U3: a corrupt config row names the quarantine and the rename-back",
"U3: status says the config was quarantined instead of looking healthy",
"U3: doctor keeps telling the truth while the quarantined .bad lingers",
"U3: status flags a lingering config.json.bad and points to next steps".
Live-verified (transcripts below): first doctor run on a corrupt file prints the
quarantine fix; the perms row shows `data dir 0700` with no chmod ghost; later runs
surface the lingering `.bad`.

## U4 — cold-start `status` had no next step

`FormatStatus` (`StatusCommand.cpp:71-81`) appends one conditional footer when any
problem is visible (daemon down, model missing, no engine, quarantined/lingering config):
`next:     local-wisper-flow setup (guided first run); doctor prints exact fix commands`.
Exit code stays 0 (status is informational; `StatusMain` returns 0 unchanged).

Tests: "U4: cold-start status gets a next-step footer; healthy does not".

## U5 + W08-8 — `autostart enable` lied on the half-success; exit codes

`Autostart.cpp` ran `systemctl --user enable --now` as ONE call and treated any nonzero
exit as "enabling failed". The observed failure mode (reproduced live in this sandbox):
enable succeeds ("Created symlink..."), only `--now` fails → user told "failed", exit 1,
while `autostart status` says enabled.

Fix (`Autostart.cpp:229-250` installed-unit branch, `Autostart.cpp:289-311` user-unit
branch): on `enable --now` failure, re-check the enable state with
`systemctl --user is-enabled`. If it reports enabled, the result is `Kind::Ok` with
`autostart enabled; could not start now (<systemctl output>) - it starts with your next
graphical session` (exit 0 — enabling was the user's ask, per the brief's contract).
If enabling itself failed, `Kind::Error` with the detail prefixed by the exact failing
command (`systemctl --user enable --now localwisperflow.service`) — exit 1. The exit-code
contract is documented in `Autostart.h:10-21`.

Deviation (documented, needs FH's `src/main.cpp`): the dispatcher maps
`Kind::NotSupported → exit 0` (`src/main.cpp:1386`), so `enable` without systemctl
still exits 0 although the unit file was written and the detail names the missing
prerequisite. The brief's "NotSupported=1" contract needs this one-line dispatcher
change (cluster FH owns main.cpp; pinned `test_cli_autostart.cpp:214-226` requires the
`Kind::NotSupported` return, so it cannot be faked from Autostart.cpp):

```diff
-  return r.kind == lwf::cli::autostart::Kind::Error ? 1 : 0;   // x3 (enable/disable/status)
+  return r.kind == lwf::cli::autostart::Kind::Ok ? 0 : 1;
```

Tests: "U5: enable reports success when only the --now start failed" (fake systemctl:
enable exits 1, is-enabled exits 0 → `Kind::Ok` + "could not start now"),
"U5: enable fails honestly when enabling itself failed" (everything exits 1 →
`Kind::Error` + "enabling failed (systemctl --user enable --now ...)").
Live-verified (transcript below): the exact W12 repro now prints
`autostart enabled; could not start now (...) - it starts with your next graphical
session`, EXIT=0, and `autostart status` agrees ("enabled").

## U6 — doctor's triage labels and summary

- Failing advisory rows are `[warn]` (with the existing "(optional)" marker, which
  `test_doctor.cpp:221` pins), failing required rows stay `[FAIL]`; state rows
  (session, systemd user manager, daemon) render `[info]` — `CheckResult::informational`
  (`Doctor.h:25`) + `FormatChecks` (`Doctor.cpp:363-401`). "[FAIL] … (optional)" no
  longer exists anywhere.
- The summary names the required failures (`Mains.cpp:277-295`):
  `required checks: FAILED - speech engine (build), config; fix commands above`.
- "daemon: not running" is `[info]` with the start command, not green `[ok]`
  (`Doctor.cpp:321-346`).

Tests: "U6: failing advisory rows are [warn], required rows are [FAIL], state rows [info]".
Live-verified in the doctor transcripts below.

## W08-3 — `report --out=FILE` silently ignored; stray positionals dropped

Implemented: `ParseReportArgs` (`StatusCommand.h:70-79`, `StatusCommand.cpp:157-190`)
accepts both `--out FILE` and `--out=FILE`, keeps last-wins for repeated `--out`, and
fills `.error` with a usage line for a trailing/valueless `--out`, an empty value, or
any unknown argument (positional or flag). Pinned by
"W08-3: ParseReportArgs accepts --out FILE and --out=FILE, rejects the rest".

Deviation (documented, needs FH's `src/main.cpp`): the argv loop that drops
`--out=FILE` and stray positionals lives at `src/main.cpp:1340-1352` (FH's file per the
triage; my brief explicitly excludes main.cpp). Until that block delegates to the
helper, the live behavior is unchanged — verified: `report --out=/tmp/x.txt` still
writes the default path, exit 0. Exact wiring for the main.cpp owner:

```diff
 if (first == "report") {
-    std::string out_path;
-    for (int i = 2; i + 1 < argc; ++i) {
-        if (std::string(argv[i]) == "--out") {
-            out_path = argv[i + 1];
-        }
-    }
-    if (argc >= 3 && std::string(argv[argc - 1]) == "--out") {
-        std::cerr << "usage: local-wisper-flow report [--out FILE]" << std::endl;
-        return 2;
-    }
-    return lwf::cli::ReportMain(out_path);
+    const std::vector<std::string> args(argv + 2, argv + argc);
+    const lwf::cli::ReportArgs parsed = lwf::cli::ParseReportArgs(args);
+    if (!parsed.error.empty()) {
+        std::cerr << parsed.error << std::endl;
+        return 2;
+    }
+    return lwf::cli::ReportMain(parsed.out_path);
 }
```

## W08-4 — `model install --yes` undocumented and position-fragile

Implemented in my files:

- `ModelCommand.h:52-82` — pure `ParseInstallArgs(args)` helper: NAME positional,
  `--yes` accepted in any position, usage errors for flag-only / unknown flags / extra
  names. Pinned by the two "W08-4: ParseInstallArgs" tests.
- `Mains.cpp:421-432` — `InstallMain` refuses a flag-shaped name with the real usage
  (`usage: local-wisper-flow model install [--yes] NAME` + one line documenting what
  --yes does) instead of the old "unknown model: --yes". Live-verified: exit 2 with the
  honest usage.

Deviation (documented, needs FH's `src/main.cpp`): full "flag in any position" behavior
needs the dispatcher (`src/main.cpp:1365-1372`, FH's file) to delegate to the helper:

```diff
 if (action == "install" && argc >= 4) {
-    bool assume_yes = false;
-    for (int i = 4; i < argc; ++i) {
-        if (std::string(argv[i]) == "--yes") {
-            assume_yes = true;
-        }
-    }
-    return lwf::cli::model::InstallMain(argv[3], assume_yes);
+    const std::vector<std::string> args(argv + 3, argv + argc);
+    const lwf::cli::model::ParsedInstall parsed = lwf::cli::model::ParseInstallArgs(args);
+    if (!parsed.error.empty()) {
+        std::cerr << parsed.error << std::endl;
+        return 2;
+    }
+    return lwf::cli::model::InstallMain(parsed.name, parsed.assume_yes);
 }
```

(`argc >= 4` should become `argc >= 3` so `model install --yes NAME` reaches the helper;
also consider adding `[--yes]` to the usage line at main.cpp:1377 and the `--help` model
line at main.cpp:1446 — README row is FI's.)

## U7 — E-codes surfaced without a decode

- `MessageCatalog.h/.cpp` — new `DecodeLine(id)`: `"E-02: <message> Next: <next step>"`,
  `""` for unknown ids (single source of format; `Find` was already exposed).
- `status`: `FormatStatus` (`StatusCommand.cpp:49-69`) appends one decode line per
  E-code the screen itself printed (E-01 engine line, E-02/E-03 model state), straight
  from the catalog. Still one screen (live cold-start output: 14 lines).
- `doctor`: `FormatChecks` (`Doctor.cpp:384-396`) appends `[E-xx: <catalog message>]` to
  the fix line of failing rows that carry a catalog id (the fix line already IS the
  next step).

Tests: "U7: status decodes the E-codes it prints, once per code",
"U7: doctor fix lines carry the decoded catalog message",
"U7: catalog DecodeLine carries id, message and next step".

## U9 (partial, my files only)

- Prompt parsing: `Mains.cpp:162-172` `NormalizeAnswer` (trim + lowercase) used by the
  install consent (`Mains.cpp:481-487`) and the setup autostart prompt
  (`Mains.cpp:738-744`) — "YES"/"Yes "/" yES" now count as yes; empty stays the
  documented default.
- Retry prompt range: `Mains.cpp:601-606` — "enter 1-3" now reflects the offered menu
  (`current > 0 ? 3 : 2`).
- Source-build model dead-end: `Mains.cpp:408-420` `HintMissingCatalog`, printed by
  `ListMain`/`InstallMain` when the catalog is empty AND models.json is missing next
  to the binary ("copy it from the repository root next to the binary (or install the
  .deb)").
- NOT mine (main.cpp, cluster FH): the mistyped-subcommand "unknown flag" message and
  nearest-subcommand suggestion (main.cpp:1456) — explicitly excluded by the brief.

## U10 (partial, cheap rows only)

- TERM row: `DoctorInputs::term` + `Diagnose` row "terminal (TERM)"
  (`Doctor.cpp:348-370`): advisory — unset / dumb / unknown → red with a "run from a
  real terminal (or set TERM=xterm-256color)" fix; otherwise `TERM=<value> (usable by
  the settings TUI)`. `DoctorMain` gathers `$TERM` (`Mains.cpp:241-245`).
- Autostart drift: `Autostart.h:89-94` / `Autostart.cpp:449-467` `ProbeEnabled()`
  (tri-state `systemctl --user is-enabled`), gathered in `DoctorMain`
  (`Mains.cpp:246-257`). The systemd row now distinguishes
  `autostart enabled` / `autostart unit present but not enabled (run: ... autostart enable)`
  / `autostart unit present` / `not configured` (`Doctor.cpp:290-318`); the daemon row
  says `not running - autostart is enabled, so it starts with the next graphical
  session (or run: local-wisper-flow --daemon)` when enabled-but-dead
  (`Doctor.cpp:321-346`). The report deliberately does NOT probe (stays fast) and
  keeps the previous wording. No restructuring of Doctor: two new inputs, extended
  rows.
- NOT done (would need a live X test-grab): the E-04 hotkey-conflict probe.

Tests: "U10: TERM row - unset, dumb and a real terminal",
"U10: autostart drift shows in the systemd and daemon rows",
"U10: ProbeEnabled tri-state from systemctl is-enabled".

## Test registration

`CMakeLists.txt:367-371` — `tests/test_report_redaction.cpp` added to the Linux
`target_sources(lwf_tests ...)` block, next to `test_status_report.cpp`. Nothing else
in that file touched.

## Verification

- Build: warm Release `build/` — `cmake --build build -j2` clean, **0 warnings**
  (G1 warning gate green).
- Full suite: `ctest --test-dir build --output-on-failure` → **1/1 passed**;
  `./build/lwf_tests` → **563 test cases / 13004 assertions, 0 failed** (was 540/561
  cases before my 23 new cases... precisely: 540 cases pre-existing + 23 new = 563).
- `scripts/light-gates.sh` → **ALL GREEN** (G1/G2/G4/privacy/smoke/daemon-smoke).
- New test binary cases filtered:
  `./build/lwf_tests --test-case="*P0*,*count cap*,*byte-identical*,*RedactionPhrases*"` →
  6/6 passed; the rest ran inside the full suite.

## Live P0 repro (the UX agent's scenario, isolated home, final binary)

```
$ rm -rf /tmp/lwf-fa-home && mkdir -p /tmp/lwf-fa-home/.local/share/LocalWisperFlow/logs ...
$ cat > .local/share/LocalWisperFlow/history.jsonl   # 2 seeded entries (text only)
{"ts":1767225600,"text":"Hello, world! This is a secret transcript.","app":"default","dur":1500,"lang":"en"}
{"ts":1767225900,"text":"Second utterance alpha.","app":"default","dur":1200,"lang":"en"}
$ cat > .local/share/LocalWisperFlow/logs/lwf.log    # planted transcripts
2026-12-21T10:00:05Z DEBUG transcript: Hello, world! This is a secret transcript.
2026-12-21T10:00:06Z INFO engine: injected text
2026-12-21T10:00:09Z DEBUG transcript: Second utterance alpha.

$ HOME=/tmp/lwf-fa-home XDG_DATA_HOME=.../.local/share XDG_CONFIG_HOME=.../.config \
  XDG_RUNTIME_DIR=.../run build/local-wisper-flow report
report written to /tmp/lwf-fa-home/.local/share/LocalWisperFlow/report.txt (2337 bytes, 2 transcript phrase(s) redacted)
$ ... report   # run 2
report written to /tmp/lwf-fa-home/.local/share/LocalWisperFlow/report.txt (2337 bytes, 2 transcript phrase(s) redacted)

$ wc -l .local/share/LocalWisperFlow/history.jsonl        # AFTER two reports
2
$ grep -n "transcript\|redacted" report.txt
34:recent log lines (transcripts removed)
35:  2026-12-21T10:00:05Z DEBUG transcript: [redacted]
37:  2026-12-21T10:00:09Z DEBUG transcript: [redacted]
$ grep -c "secret transcript" report.txt
0
$ cmp <seed> history.jsonl && echo "history.jsonl BYTE-IDENTICAL to the seed"
history.jsonl BYTE-IDENTICAL to the seed
```

Before the fix this exact scenario produced "0 transcript phrase(s) redacted" and a
0-entry history.jsonl (reproduced twice by the UX agent). Now: 2 entries survive both
runs byte-identically, 2 phrases redacted, both planted transcripts replaced with
`[redacted]`, clean log line intact.

Other live checks (same isolated home, final binary):

- `status` cold start: `engine: core build (no STT - E-01)` + decode lines
  (`E-01: No speech engine in this build. ... Next: doctor shows the build flag`,
  `E-02: No speech model yet. ... Next: local-wisper-flow setup or model install`) +
  `next:     local-wisper-flow setup (guided first run); doctor prints exact fix commands`,
  EXIT=0.
- Corrupt config, `status` as first command:
  `config: ... (corrupt - quarantined to config.json.bad, using defaults)`; doctor:
  `[FAIL] config: corrupt - quarantined to <path>.bad (defaults or the last backup loaded)`
  + rename-back fix, and the perms row is clean (`[ok] data dir permissions: data dir 0700`,
  no chmod ghost). Later runs: status/doctor surface the lingering `.bad`; doctor's
  summary names it: `required checks: FAILED - speech engine (build), config; fix commands above`.
- `autostart enable` (no systemd user manager): `autostart enabled; could not start now
  (Created symlink ... --now cannot be used when systemd is not running ...) - it starts
  with your next graphical session`, EXIT=0, `autostart status` → `enabled (unit
  localwisperflow.service)`.
- `model install --yes` (flag-first, no FH wiring yet): clean
  `usage: local-wisper-flow model install [--yes] NAME`, EXIT=2 (was "unknown model: --yes").

## Deviations from the brief (and why)

1. **`src/main.cpp` not touched** although W08-3/W08-4's argv loops and W08-8's exit-code
   mapping live there. The brief's ownership list excludes main.cpp (U9's wording makes
   the exclusion explicit; the triage assigns main.cpp to cluster FH). I implemented and
   unit-tested the full parsing logic in my files (`ParseReportArgs`, `ParseInstallArgs`),
   added the CLI-side hardening I could (`InstallMain`'s flag-shaped-name usage error),
   and documented the exact three-line dispatcher patches above for the main.cpp owner.
   Live behavior for `report --out=FILE` / `model install --yes NAME` /
   NotSupported-exit-codes therefore still needs that wiring — called out here so the
   orchestrator can route it.
2. **U6 "(optional)" marker kept** (rather than renamed to "(advisory)"): the existing
   pinned test `test_doctor.cpp:221` requires the literal "(optional)" substring and is
   not in my editable set. The contradiction is resolved by the label instead:
   failing advisory rows are `[warn] … (optional)`, never `[FAIL] … (optional)`.
3. **U10 drift implemented as extended rows, not a new row**: the brief allowed "a
   daemon-unit drift row IF Doctor already has the data plumbing (do NOT restructure
   Doctor)". Doctor had no is-enabled plumbing; the probe exists in my `Autostart.cpp`,
   so I exposed it as `ProbeEnabled()` and folded the state into the existing systemd
   and daemon rows — same information, zero structural change to Diagnose.
4. **Lingering `.bad` surfacing added beyond the letter of U3** (W12's fix sketch
   included it, my brief summarized U3 as "align doctor's fix command with the quarantine
   reality"): without it, the very next doctor run after a quarantine reported
   `config: defaults (no config yet)` and the user never learned their settings sat in
   `.bad`. Now it's an explicit failing E-14 row + a status note.
5. **U9 "YES" fix applied to both prompts in Mains.cpp** (install consent and setup
   autostart); the brief's "report prompt (Mains.cpp:89-91)" points at pre-review line
   numbers — the current file has no prompt inside `ReportMain`; the only Mains.cpp
   y/N prompts are those two, both now normalized.

## Files changed (summary)

| File | Delta | What |
|---|---|---|
| src/core/HistoryStore.cpp | +25/-6 | P0: no compaction when disabled; degenerate retention = unlimited |
| src/core/MessageCatalog.h/.cpp | +15 | U7: `DecodeLine` helper |
| src/cli/StatusCommand.h/.cpp | +95/-18 | U3 status note, U4 footer, U7 decode lines, `RedactionPhrasesFromHistory`, `ParseReportArgs` |
| src/cli/Doctor.h/.cpp | +120/-12 | U6 labels ([warn]/[info], `informational`), U3 quarantine fix + lingering `.bad`, U7 fix-line decode, U10 TERM row + drift |
| src/cli/Autostart.h/.cpp | +75/-4 | U5 enable/--now disambiguation, `ProbeEnabled`, exit-code contract docs |
| src/cli/Mains.cpp | +140/-57 | U2 `GatherDoctorInputs` shared by doctor+report, U3 wiring, U6 summary, U9 prompts/dead-end, W08-4 guard |
| src/cli/ModelCommand.h | +32 | W08-4 `ParseInstallArgs` (pure, testable) |
| tests/test_report_redaction.cpp | new, 23 cases | P0 pins + CLI fix pins |
| CMakeLists.txt | +5 | test registration only |
