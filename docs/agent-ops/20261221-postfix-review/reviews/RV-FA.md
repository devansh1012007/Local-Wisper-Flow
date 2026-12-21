# RV-FA — review of 9b440fa (report/doctor/status/autostart cluster)

Reviewer: RV-FA (post-fix wave, 2026-12-21). Under review: commit `9b440fa`
(+25/-6 HistoryStore, +95/-18 StatusCommand, +120/-12 Doctor, +75/-4 Autostart,
+140/-57 Mains, +32 ModelCommand.h, +15 MessageCatalog, new
tests/test_report_redaction.cpp, CMakeLists registration). Method: full diff
read; current tree of every touched file read (all FA files are byte-identical
to 9b440fa at HEAD — only CMakeLists gained other clusters' test
registrations); **live repro of the P0 and the other user-visible fixes with an
isolated home** (`HOME=/tmp/lwf-rvfa-home` + `XDG_DATA_HOME`/`XDG_CONFIG_HOME`/
`XDG_RUNTIME_DIR` redirected, `build/local-wisper-flow`); no shared test runs
(per instructions). Sandbox cleaned afterwards.

Note on the three documented main.cpp deviations: cluster FH's `7c679ff`
landed FA's dispatcher patches verbatim (`ParseReportArgs` at main.cpp:1494,
`ParseInstallArgs` at main.cpp:1520 with `argc>=3`, `Kind::Ok ? 0 : 1` at
main.cpp:1546/1551/1556, `[--yes]` in the usage at main.cpp:1531 and the
`--help` model line at main.cpp:1606). The W08-3/W08-4/W08-8 rows below are
therefore verified against the **current live behavior**, which is the bar that
matters for the wave.

## Checklist verdicts

### U1 (P0) — `report` wiped history.jsonl and leaked transcripts (FR-14) — VERIFIED
Live repro (independently reproduced, fixer's exact scenario): seeded
`history.jsonl` with 2 entries + `logs/lwf.log` with two planted transcript
lines, ran `report` **twice**:
- `history.jsonl` after both runs: **2 lines, md5 identical to the seed, `cmp`
  byte-identical** (`55a164e80cb05bc247937a1777155c44` before and after).
- Console: `(2337 bytes, 2 transcript phrase(s) redacted)` both runs.
- Report body: both transcripts render `DEBUG transcript: [redacted]`; the
  clean line `INFO engine: injected text` survives; `grep -c "secret
  transcript"` → 0; `grep -c "Second utterance alpha"` → 0.
Code, both layers: ctor compacts only `if (enabled_)`
(src/core/HistoryStore.cpp:36-38) — a disabled store cannot `Append` either, so
startup compaction was destroy-only dead work; `CompactLocked` treats
`max_age_days_ <= 0` / `max_entries_ <= 0` as "skip" (HistoryStore.cpp:93,
:102), so degenerate args can never wipe. Construction-site audit confirmed:
both app sites (src/main.cpp:1106-1110 Linux daemon, :460-464 Windows) pass
config-clamped positives (SettingsStore.cpp:80-83: entries min 10, age min 1),
and `SetEnabled` has no production caller — nothing else relied on ctor
compaction. The phrase gathering is extracted to
`RedactionPhrasesFromHistory` (StatusCommand.cpp:99-117) called by ReportMain
over the read-only store (Mains.cpp:383-385). Tests pin all of it
(byte-identical + **mtime-unchanged** compare, degenerate-args, positive-cap,
phrase collection, e2e redaction).

### U2 (P1) — false "[FAIL] data dir <missing>" in every report — VERIFIED
Live: the generated report reads `[ok] data dir permissions: data dir 0700`
(no `<missing>`, no bogus chmod). Code: the input block is factored into
`GatherDoctorInputs` (Mains.cpp:180-215) used by both DoctorMain (:223) and
ReportMain (:365), and it sets `data_dir_mode`/`config_mode` (:200-202) — the
two surfaces cannot drift again. Test "U2: real permission modes render an ok
data-dir row, no <missing>" asserts the row and scans the formatted output.

### U3 (P2) — corrupt config quarantined silently; stale recovery guidance — VERIFIED
All three sub-symptoms, live, with a planted `{ this is not json ]]`:
- (a) `status` as FIRST command: `config: <path> (corrupt - quarantined to
  config.json.bad, using defaults)`; second run (lingering .bad, no
  config.json): `(no config - the corrupt one was quarantined to
  config.json.bad)`. `config_quarantined` captured at Mains.cpp:318,
  `config_bad_lingers` at :324-327.
- (b) doctor FIRST on corrupt: `[FAIL] config: corrupt - quarantined to
  <path>.bad (defaults or the last backup loaded)` + `fix: ... rename it back
  (mv '<path>.bad' '<path>'), or delete it` (Doctor.cpp:258-268). The lingering
  case is an explicit failing E-14 row (Doctor.cpp:271-283) — live: `required
  checks: FAILED - speech engine (build), config`.
- (c) perms row: exists/mode are stat'ed AFTER the load
  (Mains.cpp:200-202, comment :196-199), so no `config ` ghost chmod — live
  output shows a clean `[ok] data dir permissions: data dir 0700` in both the
  corrupt and lingering cases. The lingering-.bad row is beyond the letter of
  U3 but documented as deviation #4 and is a strict improvement.
Four tests pin the strings.

### U4 (P2) — cold-start `status` had no next step — VERIFIED
Live cold start: footer `next:     local-wisper-flow setup (guided first run);
doctor prints exact fix commands`, EXIT=0 (informational contract kept).
Condition (StatusCommand.cpp:75-81): daemon down / model missing / no engine /
quarantined / lingering .bad. Test pins footer-present-cold and
absent-when-healthy.

### U5 (P2) — `autostart enable` lied on the half-success — VERIFIED
Live, the exact W12 environment (systemctl present, no user manager):
`autostart enable` → `autostart enabled; could not start now (Created symlink
... --now cannot be used when systemd is not running ...) - it starts with
your next graphical session`, **EXIT=0**, and `autostart status` agrees
(`enabled (unit localwisperflow.service)`, EXIT=0) — the contradiction is
gone. Code: both branches re-check `systemctl --user is-enabled` before
declaring failure (Autostart.cpp:237-249 installed-unit, :297-310 user-unit);
a true enable failure names the exact failing command. Two fake-systemctl
tests pin Kind::Ok-with-"could not start now" and Kind::Error-with-command.

### U6 (P2) — doctor triage labels and summary — VERIFIED
Live: failing advisory rows are `[warn] ... (optional)`, failing required rows
`[FAIL]` (no [FAIL]+optional anywhere), state rows `[info]` — `daemon: not
running (start: local-wisper-flow --daemon)` is no longer a green [ok].
Summary names the required failures: `required checks: FAILED - speech engine
(build), config; fix commands above` (Mains.cpp:283-295). `CheckResult::
informational` (Doctor.h) + label table in FormatChecks (Doctor.cpp:385-398).
The pinned `test_doctor.cpp:221` "(optional)" substring is preserved (deviation
#2, reasonable). Test pins the label matrix.

### U7 (P3) — E-codes surfaced without a decode — VERIFIED
Live: `status` appends one decode line per code it printed
(`E-01: No speech engine in this build. ... Next: doctor shows the build flag`,
`E-02: ...`), from `catalog::DecodeLine` (MessageCatalog.cpp:129-135; unknown
id → "", single format source). Doctor fix lines carry `[E-xx: <message>]`
(Doctor.cpp:405-411). One-screen contract kept: 13 lines live (test asserts
<= 16). JSON-consumer check: status/doctor output is plain human text and
**nothing parses it** — grep of scripts/ (incl. light-gates.sh) and packaging/
finds no consumer of `status`/`doctor`/`report` stdout. Three tests.

### U9 (partial, FA's files only) — VERIFIED
- Prompt parsing: `NormalizeAnswer` (trim+lowercase, Mains.cpp:162-172) used
  by the install consent (:497-503) and the setup autostart prompt (:755-760) —
  "YES"/"Yes " now count as yes; empty keeps the documented default.
- Retry prompt range: `enter 1-` << (current > 0 ? 3 : 2) (Mains.cpp:621).
- Source-build dead-end: `HintMissingCatalog` (Mains.cpp:413-418) live-printed
  on `model list`/`model install` with an empty catalog ("copy it from the
  repository root next to the binary (or install the .deb)").
The main.cpp items (mistyped-subcommand wording, README row) were explicitly
excluded from FA's brief — the "unknown flag: statuss" wording is still open
in main.cpp:1616 (FH's scope, not FA's; flag for the orchestrator).

### U10 (partial, cheap rows only) — VERIFIED
- TERM row (Doctor.cpp:345-365): live-rendered both fail shapes (`TERM is not
  set`, `TERM=dumb has no cursor control`) as `[warn]` with a fix, and
  `TERM=xterm-256color` → ok (test-pinned tri-state).
- Autostart drift: `ProbeEnabled` tri-state (Autostart.cpp:449-467) gathered in
  DoctorMain only when a unit exists (Mains.cpp:252-263); systemd row
  distinguishes enabled / present-but-not-enabled (+enable command) / present
  (Doctor.cpp:301-311), daemon row explains enabled-but-dead (:333-338). The
  report deliberately skips the probe (stays fast — GatherDoctorInputs has no
  probe; only DoctorMain adds it), as documented.
- The E-04 hotkey-conflict probe was explicitly out of scope (needs a live X
  test-grab) and is honestly declared NOT-done. Tests: TERM, drift rows,
  ProbeEnabled tri-state with a fake systemctl.

### W08-3 — `report --out=FILE` silently ignored; stray positionals dropped — VERIFIED
At 9b440fa: `ParseReportArgs` (StatusCommand.cpp:157-184) + pinning test
(both spellings, last-wins, trailing `--out`, empty `--out=`, stray positional,
extra positional — all exit-2 usage). The main.cpp wiring FA could not do was
landed by FH (7c679ff, main.cpp:1485-1499). Live now: `report
--out=/tmp/rvfa/eq.txt` writes the named file (exit 0); `report garbage` /
`report --out` / `report --out=` → usage, exit 2. R16-3 (trailing --out)
preserved. Nothing the README documents is rejected (README:77 documents only
`report [--out FILE]`).

### W08-4 — `model install --yes` undocumented and position-fragile — VERIFIED
At 9b440fa: `ParseInstallArgs` (ModelCommand.h:52-82) + two tests, plus
InstallMain's flag-shaped-name usage guard (Mains.cpp:437-448). FH landed the
dispatcher (main.cpp:1511-1527), the usage line (:1531) and the `--help` model
line (:1606). Live: `model install --yes ggml-base.en.bin` parses (proceeds to
the real catalog flow, no more "unknown model: --yes"); `model install --yes`
→ usage exit 2. Follow-up (FI's row, not FA's): README.md:78 still lacks
`--yes`.

### W08-8 — autostart exit 0 on NotSupported — VERIFIED (via the documented deviation path)
FA implemented the honest `Kind` semantics + the exact dispatcher patch in
FA.md (deviation #1); FH applied it verbatim (main.cpp:1546/1551/1556:
`Kind::Ok ? 0 : 1`) and FA's Autostart.h:11-21 documents the contract. Live
with systemctl removed from PATH: `enable` → "unit file written ... but
systemctl was not found", **EXIT=1**; `status` (unqueryable) → EXIT=1;
`disable` → EXIT=1. Determinable states stay Ok/exit 0 (`autostart status`
→ "enabled", EXIT=0). Matches W08-8's suggested contract (non-zero only for
unqueryable/partial).

## Regressions checked (none found)

- **enabled_-gated ctor compaction vs the every-100-appends compaction**:
  `Append` still calls `CompactLocked` every 100 appends; the new `>0` gates
  only change behavior for degenerate args, which no enabled store can have
  (both app sites pass schema-clamped positives; SettingsStore.cpp:80-83).
  The "positive count cap still compacts to the newest entries" test pins the
  working case. No existing test constructs HistoryStore with 0/0 (grep of
  tests/ — all use positive values), so no pinned semantics flipped.
- **ParseReportArgs vs documented surface**: only `--out FILE`/`--out=FILE`
  accepted; README/--help document nothing else for `report`. The old
  last-wins and trailing-`--out` (R16-3) behaviors are preserved and pinned.
- **One-screen contracts**: status = 13 lines live (test asserts <= 16);
  doctor has no one-screen contract (it is the multi-row triage surface), and
  its new rows are additive (2 new rows: TERM; drift folded into existing
  systemd/daemon rows, not restructured — per the brief's constraint).
- **E-code decode vs output consumers**: nothing parses status/doctor text
  (scripts/ incl. light-gates.sh, packaging/, no JSON consumer exists).
- **Pre-existing pins**: FA did not touch test_doctor.cpp /
  test_status_report.cpp / test_cli_autostart.cpp (verified via
  `git diff 9b440fa~1 9b440fa --stat`); their pins ("(optional)",
  `[FAIL] speech model`, `config:   ` prefix, Kind::NotSupported returns) are
  all compatible with the new output — consistent with the orchestrator's
  589/589 green.
- **23 new tests**: counted 23 TEST_CASEs in tests/test_report_redaction.cpp
  (registered at CMakeLists.txt:374, Linux block); read in full — each
  asserts the claimed behavior (byte+mtime compare, label matrix, decode
  strings, parser accept/reject tables, fake-systemctl Kind outcomes,
  tri-state probe), no vacuous assertions.

## New nits found (non-blocking)

1. **Stale exit-code contract comment** — src/cli/Autostart.h:11-21: says the
   dispatcher maps "NotSupported -> 0 as of the 2026-12-21 review" and points
   to "fixes/FA.md for the dispatcher-side change". FH's 7c679ff wired
   `Kind::Ok ? 0 : 1`, so NotSupported now exits 1 — the comment contradicts
   the live behavior at HEAD and should be updated (a docs-pointer from
   product source into agent-ops is also fragile). Accurate when FA wrote it;
   invalidated downstream — 2-line fix.
2. **Cosmetic** — src/cli/Autostart.cpp:241-243 and :300-303: the Ok detail
   embeds systemctl's multi-line output inside parentheses, so the closing
   `)` + " - it starts with your next graphical session" lands alone on a new
   line (visible in live output). Honest but rough; a trim/newline-flatten
   would tidy it.
3. **Cosmetic** — src/cli/Mains.cpp:415: the new `hint:` message prefix is
   unique in the codebase (other advisories use `warning:` or plain text);
   consider aligning the style.

Observations routed to other owners (not FA defects): README.md:78 still lacks
`--yes` (FI); U9's main.cpp item "unknown flag: statuss" still open (FH,
main.cpp:1616); U10's E-04 hotkey-conflict probe remains the acknowledged gap
(needs a live X test-grab).

## Verdict

**APPROVE.** Every checklist item is genuinely fixed and verified — the P0 by
independent live repro (byte-identical history after two `report` runs,
redaction working end-to-end), the rest by code trace + live runs + 23
asserting regression tests; the three documented deviations were all closed by
FH's verbatim application of FA's patches, re-verified live here. No
regressions found. Three new nits, all non-blocking (one stale comment, two
cosmetic).
