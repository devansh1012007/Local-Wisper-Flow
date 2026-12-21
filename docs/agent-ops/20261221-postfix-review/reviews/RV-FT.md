# RV-FT — review of 3269d4d (test-suite hardening cluster)

Reviewer: RV-FT (post-fix wave, 2026-12-21). Under review: commit `3269d4d`
(+586/-28 across 16 test files + the orchestrator-written fixes/FT.md; new
`tests/test_fix_ft.cpp` +332, `tests/test_tui_model.cpp` +91). Method: full
diff read; every touched file re-read at HEAD (all FT test files are
byte-identical to 3269d4d at HEAD — no commit after it touches `tests/`;
6f163de only added the CMakeLists registration of `test_fix_ft.cpp`/`test_fix_fg.cpp`
and edited `scripts/fetch_deps.ps1` *after* the manifest blocks, which matters
because the W09-2 test parses that script — re-run below). No shared test binary
runs, no builds (per instructions). Scratch verification in /tmp: standalone
compiles + runs of `tests/test_fix_ft.cpp` and `tests/test_tui_model.cpp` with
the repo's `_deps` doctest/json headers, a 4-variant negative matrix against
mutated script copies, a 2-arm mutation test against a copied
`SettingsMenuModel.cpp`, and a fork-based pid-collision harness compiled against
the real `tests/test_env.h`.

Note on the FT.md provenance: the orchestrator's summary (fixer context-limited)
matches the landed diff on every substantive row except two small overclaims
flagged below (the W09-3 "every fixed path" wording and the omitted
`test_log.cpp`).

## Checklist verdicts

### W09-3 (P2, reproduced 3/6 concurrent runs failing pre-fix) — VERIFIED for the reported offenders; two residual classes

**(a) Every fixed shared path in the modified files is pid-scoped.** Verified
hunk-by-hunk across all 16 test files the commit touches (the 15 in the
checklist plus `tests/test_log.cpp`, which FT.md's file list omits — nit N4):
`apppaths_test.cpp:153/170/216` (`lwf-data-test-<pid>`, `lwf-cfg-test-<pid>`,
`lwf-asset-test-<pid>`), `test_cli_autostart.cpp:33` (`lwf_autostart_<pid>_<n>`),
`test_atomicfile.cpp:16`, `test_crash.cpp` (all 6 base dirs), `test_dictionary.cpp:77/99`
(dictstore bak/nobak), `test_env.h:50-65` (shared `PidToken()` + pid-scoped
`TempPath`), `test_history.cpp:19/185` (also replaced a hardcoded `"/tmp"`),
`test_history_page.cpp:20`, `test_log.cpp:23`, `test_model_command.cpp:25`,
`test_privacy.cpp:20`, `test_report_redaction.cpp:45`, `test_resilience.cpp:79`,
`test_settings.cpp:25`, `test_statsstore.cpp:26/388`,
`test_transformstore.cpp:14`. The shared-helper change is the right
centralization: every `lwf_test::TempPath` user (onboarding, snippets,
appcontext, overlay_settings_ui, linux_keysym, tui_model) gets pid-scoping for
free.

**(b) No pinning assertion was weakened.** Every removed line in the diff is a
path construction (verified by extracting all `-` lines: 27 of 27 are path
expressions or the old `TempPath` body; zero CHECK/REQUIRE lines touched). The
only assertions in the diff are new ones (`test_fix_ft.cpp`, the new
`test_tui_model.cpp` case).

**(c) Missed offenders found by the sweep** (grep of `tests/` for fixed `/tmp`
or home-dir paths without a pid component, plus every `temp_directory_path()`
call site — all 48 checked):

1. `tests/test_dictionary.cpp:29` — `(path("/tmp") / "lwf_dict")`, a fixed,
   non-pid dir **in a file this commit touched** (the fixer migrated lines
   77/99 but missed line 29), and a kink-9 hardcoded-`/tmp` violation on top.
   It writes `bare.json`/`words.json`/`modern.json`/`bad.json` via `WriteFile`
   with no `remove_all`. Practical harm is low — the writes are idempotent
   same-content files, loads are independent, and the failure asserts
   (`CHECK_FALSE(Load(...))`) hold whether the corrupt file was quarantined by
   this process or already renamed by the peer — but the pattern is exactly the
   class W09-3 bans. This is the one in-scope sweep miss.
2. `tests/test_fix_fb.cpp:53-56` and `tests/test_fix_fg.cpp:51-54` —
   `("lwf_fix_fb_" + name)` / `("lwf_fix_fg_" + name)` with
   `remove_all` + `create_directories`: the byte-for-byte W09-3 collision
   pattern, newly introduced in this same wave by the FB and FG fix agents
   (their own files, not FT's diff — but they falsify the commit message's
   "fixture paths pid-scoped suite-wide / concurrent lwf_tests runs no longer
   collide" claim: a concurrent pair can still race on these dirs).
   `test_fix_fc.cpp` did scope its dirs; FB/FG did not.
3. `tests/test_hotkey.cpp:523/545` — fixed `/tmp/lwf_bind_test.json` /
   `lwf_bind_fkey_test.json`. **Benign**: `SettingsStore` never writes these
   (no auto-save — `Save()` is explicit, no writing dtor; `SetInt` is
   in-memory only, verified in `SettingsStore.cpp:360-395`), so the paths are
   never created and cannot collide. Cosmetic pattern leftover only.
   (`test_report_redaction.cpp:632-642`'s `/tmp/r.txt` strings are parsed
   argv values, never opened — not offenders.)

**(d) Live proof the paths cannot collide across processes** (scratch harness
`/tmp/rv-ft/pid_scope_harness.cpp`, compiled against the real `tests/test_env.h`
via `-I<repo>/tests`, replicating the migrated fixtures' path-creation logic
verbatim: apppaths' three dirs, TempHome, test_settings/test_atomicfile dirs,
TempModels, histpage, dictstore_bak, plus the shared `TempPath`):

- HEAD logic, 6 concurrent forked children doing the full
  `remove_all → create_directories → marker → overlap(400 ms) → verify`
  lifecycle, 3 rounds: **0/6 collisions every round**, and every computed path
  passed the structural check `path.find(own getpid) != npos`.
- Pre-fix control arm (same harness, the fixed names from `git show 3269d4d^`):
  **6/6 children collided all 3 rounds** (markers wiped/clobbered by peers'
  `remove_all`), proving the harness detects real collisions and the fix is
  what removes them.
- Fork safety spot-check: the only forking test (`test_crash.cpp:186-243`)
  computes `lwf_crash_marker_test_<pid>` **in the parent before `fork()`**, so
  the child inherits the string rather than recomputing it under its own pid —
  the crash-marker path is shared parent↔child by design and still works
  (verified by reading the case; it also cleans up at the end).

### W09-1 (P2) per-key TUI group membership — VERIFIED (live-proven stronger than requested)

The new case `"per-key group membership is pinned (W09-1)"`
(`tests/test_tui_model.cpp:83-169`) pins, by KEY:

- **(a)** the group-name list in build order (`REQUIRE(model.group_names() ==
  pinned_names)` at :101 — the seven names match `kGroupSpecs` +
  Advanced in `SettingsMenuModel.cpp:18-47`);
- **(b)** a full key→group map built by walking every group's item rows,
  each key required to appear exactly once (:114);
- **(c)** per-key membership for the first and last member of every curated
  group plus a `daemon_toasts` pin for "Linux daemon" (:117-130) — cross-checked
  against the actual `kGroupSpecs` rows and `SettingsStore` schema by hand:
  53 schema keys = 44 spec-claimed + 6 hidden + 3 advanced, exact match on
  every pinned pair;
- **(d)** the Advanced catch-all pinned to **exactly**
  `{schema_version, hotkey_code, quiet_speech_boost}` (:152-157) — any key that
  falls out of a spec row lands here and fails;
- **(e)** the hidden classes (R17-3 `use_remote`/`remote_endpoint` + W06-9
  Windows-only `reduce_motion`/`mini_x`/`mini_y`/`first_run`) pinned absent from
  every group (:159-166) while remaining in the schema — the dedicated
  platform-hiding case at `tests/test_tui_model.cpp:758-794` (W06-9) pins the
  schema-presence half and the narrow-filter half (`schema_version`/
  `hotkey_code` stay in Advanced); the new case ties both hidden classes into
  the same membership map.

**Would the pre-FR-1 pointer-compare bug have failed this? YES — proven live,
not just reasoned.** Scratch runs (`/tmp/rv-ft`, standalone compile of
`tests/test_tui_model.cpp` with `SettingsStore.cpp`/`AtomicFile.cpp`/`Log.cpp`/
`SettingsMenuModel.cpp`/`LinuxKeysym.cpp`, doctest main):

- Clean HEAD: **19 cases / 334 assertions, all passed**.
- **Mutation B — the literal pre-FR-1 bug restored** (`schema[i].key == key`
  pointer compare instead of `strcmp`, in a /tmp copy of
  `SettingsMenuModel.cpp`, compiled `-O0` to reproduce the no-literal-pooling
  shape): the new W09-1 case **FAILS** (13/19 cases pass; the old "groups cover
  every schema key exactly once" coverage case **still passes** — every key
  listed exactly once, just all in Advanced — confirming W09-1's original
  analysis that the coverage test is blind to this bug and the new pin is not).
  Because the pins assert membership by KEY (string), the failure is guaranteed
  in every build type — the -O0/Release sensitivity class is gone.
- **Mutation A — a one-key partial regression** (typo `hotkey_pttX` in one
  `kGroupSpecs` row in the /tmp copy): new case fails at both :138 (membership
  CHECK) and :156 (Advanced-set CHECK), while the coverage case still passes.
  This is the "typo in one kGroupSpecs row" scenario W09-1 named, previously
  invisible to the whole suite in optimized CI legs.

### W09-2 (P2) fetch_deps .sh/.ps1 manifest consistency — VERIFIED (incl. 4-variant negative matrix)

`tests/test_fix_ft.cpp` (332 lines, registered at `CMakeLists.txt:346` by FJ's
6f163de — so it *is* in the 603-case suite run) parses **both scripts as text**
(`ReadSourceFile` via `LWF_SOURCE_DIR`, D-9 convention, :51-60) and pins:

- **(a) Manifest sets compared both directions** (:276-286): every `.sh` pin
  must exist in the `.ps1` with the *same hash* (`REQUIRE(ps1_manifest.count)
  + CHECK(at(name)==sha)`), every `.ps1` pin must exist in the `.sh`
  (`REQUIRE(sh_manifest.count)`), and the sizes must match. Today the
  manifests fully overlap (8 = 8, incl. `grpc-v1.71.0.tar.gz` and
  `llama-b10603.tar.gz`), so the strictest form holds — no entry may be
  one-sided at all. Parsers bind to the real block shapes
  (`WANT_SHA=( … )`, `$wantSha = @{ … }`, `DEPS=( … )`, `$deps = @( … )`),
  handle CRLF, and the `REQUIRE_FALSE(manifest.empty())` guards plus the
  size-equality CHECK make a silent format-drift-to-empty or partial parse
  fail rather than pass vacuously.
- **(b) grpc/llama scalars + substituted default URLs** (:224-263):
  `GRPC_TAG`/`GRPC_COMMIT`/`LLAMA_TAG` equality across scripts, and the
  default URLs *with those scalars substituted in* compared — the .ps1
  template gets the .sh's commit/tag substituted, so a tag-archive-on-one /
  commit-archive-on-the-other divergence (the literal FR-2 shape) must fail.
- Bonus beyond the checklist: the DEPS `name|url|target` lists compared both
  directions (:312-332) and the D-7 property offline ("every artifact each
  script fetches carries a manifest pin" — llama-\<tag\>, grpc-\<tag\> + all
  DEPS names, :288-309).

**(c) Standalone run** (compiled in /tmp with the repo's
`build-w09-dbg/_deps` doctest + json headers, `-DLWF_SOURCE_DIR=<repo>`):
**3 cases / 99 assertions, all passed** — against HEAD's scripts, i.e. *after*
6f163de edited `fetch_deps.ps1` (its edits are in the cache-integrity block
below the manifest, so the parsers are unaffected — the run proves it).

**(d) Negative test, 4 variants** (mutated script copies in /tmp, one compile
per variant, nothing in the repo touched):

| mutation (copy only) | result |
|---|---|
| one sha256 char flipped in the `.sh` zlib pin | **FAIL** — `CHECK(ps1_manifest.at(name)==sha)` :279 |
| `GRPC_COMMIT` bumped in the `.sh` only | **FAIL** — scalar `CHECK` :237 |
| `re2` pin dropped from the `.ps1` only | **FAIL** — `REQUIRE(ps1_manifest.count(name)==1)` :278 |
| `.ps1` grpcUrl switched to the *tag* archive (the literal FR-2 shape) | **FAIL** — substituted-URL `CHECK` :253 |

All four drift classes are caught. (Aside confirmed: the third grpc pin W09-2
mentioned — CMakeLists FetchContent — was aligned to the same commit by W10-3
at HEAD, `CMakeLists.txt:586`, so the trio is consistent; the FT test pins only
the .sh↔.ps1 pair, which is its checklist scope.)

### W09-4 (P3) duplicate orphan-wired pairs — VERIFIED (no-deletion decision correct)

Byte-compare results (`cmp`):

- `tests/router_test.cpp` vs `tests/test_router.cpp`: **not** byte-identical
  (65 vs 101 lines; differ from char 1).
- `tests/fsm_test.cpp` vs `tests/test_fsm.cpp`: **not** byte-identical
  (127 vs 159 lines; diverged table shapes — fsm_test's table carries expected
  target states, test_fsm's is `Row{source,trigger,accepted}` accept/reject).

Neither *file pair* is a byte-dupe, and the triage rule is exactly
"FT removes only if byte-dupes; renames are churn (waive the rename half)"
(TRIAGE.md:37-38). So the waiver does **not** contradict the policy — nothing
met the deletion bar. Fragment level, for the record: the "router uses local
when use_remote is false" case *is* byte-identical (router_test.cpp:55-59 ==
test_router.cpp:73-77) and the `Scripted` fake class body is identical modulo
surrounding includes; the "falls back to local when remote fails" case is
*not* byte-identical (differs at char 256) — the W09 report's "byte-identical"
claims were slightly overstated for those two fragments, but whole-file dupes
were never claimed and the keep decision stands on the whole-file facts. Both
pairs remain wired in `lwf_tests` (unchanged by the commit), matching the
"kept, documented" record.

## New nits (checklist 5)

1. **Per-run /tmp litter (expected cost of the convention, worth tracking).**
   Fixtures that clean up only at case *start* (`remove_all` at the top, no
   end-of-case cleanup) now leave per-pid dirs that no later run reclaims —
   pre-fix, the fixed names were self-healing (the next run's `remove_all`
   reclaimed the previous run's dir). Affected: apppaths (3 dirs), crash (6
   dirs incl. logs + crash-report files), atomicfile, settings, dictionary
   bak/nobak, history (dirs + many `.jsonl`), history_page, statsstore
   (`.json`), report_redaction (`TempPath` files), transformstore, resilience,
   log. Correctly cleaned (RAII/end): cli_autostart (`~TempHome`), 
   model_command (`~TempModels`), privacy, trigger_socket (untouched, RAII).
   Non-blocking (CI runners are ephemeral; `systemd-tmpfiles` cleans /tmp on
   most dev boxes); suggested follow-up: migrate the start-only fixtures to
   the `TempHome`/`TempModels` RAII pattern.
2. **In-scope sweep miss**: `test_dictionary.cpp:29` `/tmp/lwf_dict`
   (low-harm residual, detailed under W09-3(c).1).
3. **Cross-cluster residual**: `test_fix_fb.cpp` / `test_fix_fg.cpp`
   non-pid-scoped fixtures from the same wave's other agents — the
   "suite-wide" claim in the commit message and FT.md overclaims while these
   stand (routing to FB/FG owners).
4. **FT.md doc gap**: the W09-3 row's file list omits `tests/test_log.cpp`
   (8 lines of the diff), and its "every fixed /tmp or home-dir path now
   includes the pid" wording is falsified by nit 2 (and, suite-wide, nit 3).
5. **Comment imprecision (cosmetic)**: the new W09-1 case's comment says "the
   dedicated W06-9 case above" — it is below (:758); and "(c) … first and
   last members included" is imprecise for "Dictation behavior"
   (`sound_volume` is 6th of 7; `inject_delay_ms` is last) — moot in practice
   because the exact Advanced-set pin (d) catches any relocation, as mutation
   A proved.

Verified-clean notes: the shared `test_env.h` `TempPath` change was audited
for blast radius on its 6+ indirect users — no test depends on the old fixed
name across a process boundary (only `test_crash` forks, and it inherits the
parent-computed string, see W09-3(d)); no assertion anywhere in the diff was
weakened; no CMakeLists/registration changes were made by this commit itself
(registration of `test_fix_ft.cpp` landed correctly in FJ's 6f163de).

## Verdict

**APPROVE.** All four findings are genuinely addressed in FT's own scope, with
live evidence: W09-3 by construction plus a 6-process collision harness
(0/6 HEAD vs 6/6 pre-fix control), W09-1 by standalone run plus two mutation
tests (including the literal restored FR-1 bug, which the new pin catches and
the old coverage case still misses), W09-2 by a 4-variant negative matrix that
catches every drift shape including the original FR-2 one, W09-4 by whole-file
byte-compares showing no byte-dupe pair exists (deletion correctly not
applied per triage policy). No regressions found (zero assertions weakened;
standalone runs green). Five new nits, all non-blocking: one low-harm
in-scope sweep miss (`test_dictionary.cpp:29`), the expected per-run tmp
litter, a cross-cluster pid-scoping gap in the FB/FG files (routed to their
owners), and two cosmetic doc/comment items.
