# W09 tests — post-fix review (2026-12-21)

Scope: all 73 files under `tests/` (`git ls-files tests/`: 69 .cpp + 4 headers) plus the
test-registration sections of `CMakeLists.txt` (lines 255–392, 730–757). Waived items D-2/D-3/D-4/
D-9 (source-as-text)/D-10/D-12 not re-reported. Everything marked DONE in `docs/PROGRESS.md`
treated as fixed; the three 2026-12-21 operation summaries were skimmed before reporting.

## Live run results

**Fresh Release build** (`cmake -S . -B build-w09 -DCMAKE_BUILD_TYPE=Release`):

- configure 19.6 s; `cmake --build build-w09 --parallel 2`: BUILD_OK, **0 warnings** tree-wide
  (`-Wall -Wextra` via `lwf_enable_warnings` on every project target).
- `ctest --test-dir build-w09 --output-on-failure`: **1/1 ctest entries passed** (`lwf-tests`),
  **16.38 s** total.
- doctest case count via `./build-w09/lwf_tests --count`: **540 cases**, and the full run reports
  **540 passed / 0 failed / 0 skipped, 12,845 assertions, all passed** — matches the wave-4 bar.
- Slowest cases (`--duration=true`): 2.30 s trigger idle-reap, 2.00 s evdev hung-fd poll,
  2.00 s notifier 2 s-runner, 1.70 s evdev replug, 1.51 s clipboard tests. **Nothing anywhere
  near 60 s**; no intermittently failing case across sequential runs (each suite run below is
  a fresh process; 5 sequential full runs all 540/540).

**Debug/-O0 build** (`build-w09-dbg`, `CMAKE_BUILD_TYPE=Debug`) — first run was clean, so run
performed per plan: ctest **1/1 passed, 20.05 s**, **540/540 cases, 0 failed**. This confirms
the FR-1 strcmp fix at HEAD in the build type that originally exposed the bug (was 535/540
per CR-FR row in docs/PROGRESS.md).

**Concurrency probe** (verification harness, not a CI-leg claim): ran the Release and Debug
suites as concurrent process pairs, 3× each (6 suite processes total). **3 of 6 process runs
failed** (1–7 cases each: `apppaths_test.cpp:160/206` thrown
`filesystem error: cannot remove: Directory not empty [/tmp/lwf-cfg-test|lwf-asset-test]`;
`test_cli_autostart.cpp:203–464` log-size/detail assertions). Root cause and fix: finding
W09-3 below. Sequential `ctest` (what CI runs) stays deterministic green.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|----|-----|-----|----------|----------|
| W09-1 | P2 | edge | tests/test_tui_model.cpp:20–62 | No test pins per-key group membership or the group-name list; FR-1-style mis-grouping passes in every CI build type |
| W09-2 | P2 | build | scripts/fetch_deps.sh:38–47 / scripts/fetch_deps.ps1:41–50 (no test anywhere) | .sh/.ps1 sha256+URL pin manifests are hand-duplicated with no offline consistency check — the FR-2 drift class can silently recur |
| W09-3 | P2 | bug | tests/apppaths_test.cpp:153,166,208; tests/test_cli_autostart.cpp:29–31 | Suite is not concurrency-safe: non-pid-scoped fixtures collide across concurrent `lwf_tests` runs (reproduced, 3/6 runs failed) |
| W09-4 | P3 | nit | tests/router_test.cpp vs tests/test_router.cpp; tests/fsm_test.cpp vs tests/test_fsm.cpp | Two orphan-wired file pairs duplicate each other, incl. one byte-identical test case and twin hand-maintained exhaustive FSM tables |

## Detail

### W09-1 (P2, edge): FR-1 grouping regression is only pinned incidentally

**What.** `tests/test_tui_model.cpp` "the model groups cover every schema key exactly once"
(lines 20–62) walks every group and asserts each non-hidden schema key appears **exactly once
somewhere** (`rows.count(entry.key) == 1`, line 57). No test in the suite asserts *which* group a
key belongs to, or pins the group-name list (`{"Hotkeys", "Speech & STT", "Dictation behavior",
"Cleanup & commands", "History & privacy", "Linux daemon", "Advanced"}` —
`src/ui/tui/SettingsMenuModel.cpp:27–47`).

**Why it matters.** Under the pre-FR-1 pointer-compare bug at -O0 every key fell into the
catch-all "Advanced" group — and this coverage test still passes in that state (each key is
listed exactly once, just in the wrong group). The four -O0 failures the FR-1 fix closed were
incidental, not direct: `REQUIRE(groups > 1)` (test_tui_model.cpp:71) catches only *total*
flatness, and the three hardcoded-navigation cases (lines 249–253, 310–314, 334–338 assume
group[0].item[0] == `hotkey_ptt`) catch one specific mis-placement. A partial regression (e.g.
a typo in one `kGroupSpecs` row, or a re-introduced pointer compare at -O0 that mis-groups a
subset) passes all 540 cases in every CI leg — all four legs build optimized (Release light
ci.yml:30, Release full ci.yml:98, TSan `-O1` ci.yml:160, MSVC Release ci.yml:309/322), so the
build type that exposed FR-1 is never tested in CI.

**Suggested fix.** Add one case to `tests/test_tui_model.cpp` asserting (a)
`model.group_names()` equals the seven pinned names in order, and (b) per-key membership for a
representative of each spec group plus one Advanced-only key (e.g. `daemon_toasts` listed only
under "Linux daemon", `stt_timeout_ms` only under "Speech & STT", `mic_device` under Advanced)
— pins grouping identically in every build type, killing the -O0/Release sensitivity class.
Optionally also a Debug/-O0 CI leg (W10's call).

**Confidence: high** — both files read end-to-end; behavior reasoned against the documented
FR-1 failure mode (docs/agent-ops/20261221-final-residuals/SUMMARY.md:20) and verified by the
540/540 -O0 run at HEAD.

### W09-2 (P2, build): no consistency check between the .sh and .ps1 dep-pin manifests

**What.** `scripts/fetch_deps.sh` (WANT_SHA array, lines 38–47; DEPS lines 21–28) and
`scripts/fetch_deps.ps1` (`$wantSha` hashtable, lines 41–50; `$deps` lines 23–30) carry the same
8 name|url|sha256 pins hand-duplicated in two languages. Grep of `tests/`, `scripts/`, and
`.github/` finds **zero** cross-references: no test, no light-gates step, no CI step compares
them. Each script self-validates only its *own* pins at runtime, and only the ps1 is executed by
CI (`ci.yml:298`, `release.yml:69`); **no CI leg runs `fetch_deps.sh` at all** — the Linux full
leg lets FetchContent clone its own `GIT_TAG v1.71.0` (CMakeLists.txt:537–543).

**Why it matters.** This is exactly the FR-2 drift class that wave 4 just fixed (ps1 on the
tag archive while .sh used the commit archive; docs/agent-ops/20261221-final-residuals/
SUMMARY.md:21). If a future bump edits one manifest and not the other, both scripts stay
internally consistent, both hash checks pass, both CI legs stay green — while Linux and Windows
build different grpc trees. The CMakeLists default adds a third, unaligned grpc pin (mutable
tag `v1.71.0` vs the commit `4e9357bc…`) on the path the Linux full CI actually takes.

**Suggested fix.** A ~20-line offline check in `scripts/light-gates.sh` (or a dedicated CI
step): extract `name|sha` pairs from `fetch_deps.sh:38–47` and `fetch_deps.ps1:41–50` and diff
the sorted sets; fail on any difference or on a name present in one and not the other. This
also gives D-7's manifest its only offline test surface (per-artifact hash truth stays the job
of the network legs, which is fine).

**Confidence: high** — all three files read end-to-end; absence of any check verified by grep
across tests/, scripts/, .github/workflows/.

### W09-3 (P2, bug): fixed-name fixtures make the suite collide with itself

**What.** Several fixtures use temp paths that are not pid-scoped, so two `lwf_tests`
processes on one machine race on the same paths:

- `tests/apppaths_test.cpp:153,166,208` — fixed dirs `/tmp/lwf-data-test`, `/tmp/lwf-cfg-test`,
  `/tmp/lwf-asset-test`, each `remove_all` + `create_directories` at case start;
- `tests/test_cli_autostart.cpp:29–31` — `TempHome` uses `"lwf_autostart_" + counter_++` where
  the counter is *process-local*, so two processes both create `/tmp/lwf_autostart_0`, `_1`, …
  and append to the same fake-systemctl `ctl.log` (asserted on at lines 205, 241, 269, 286,
  343, 464), with `remove_all` in the destructor (line 43) deleting the other process's home
  mid-case;
- same class, lower blast radius: fixed-name files via `lwf_test::TempPath()`
  (tests/test_env.h:38) in test_history.cpp:47+, test_statsstore.cpp:90+, test_tui_model.cpp:15,
  test_history_page.cpp:16–20, test_snippets.cpp, test_onboarding.cpp, test_appcontext.cpp:38,
  test_dictionary.cpp:60, test_overlay_settings_ui.cpp:114, test_linux_keysym.cpp:175, and
  `tests/test_model_command.cpp:21–22` (`"lwf_models_" + counter`).

**Reproduction (this review).** 3× (Release + Debug) concurrent pairs, 6 suite processes:
`rel1` 539/540, `dbg1` 533/540, `dbg3` 533/540 failed; `rel2/rel3/dbg2` 540/540. Failing cases:
apppaths_test.cpp:160 & 206 (thrown `filesystem error: cannot remove: Directory not empty`)
and six test_cli_autostart cases (shared-home log/size assertions). One transient in a fourth
run: test_history_page.cpp:66 `REQUIRE_FALSE(header.empty())` — a source-file read came back
empty under load; not root-caused, noted for honesty.

**Why it matters.** The project treats concurrent suite runs as a supported scenario —
`tests/test_linux_downloader.cpp:55–58` says pid-scoped scratch dirs exist precisely because
"two concurrent lwf_tests runs (CI + a TSan job) cannot collide or delete each other's
fixtures", and REV-2 in docs/PROGRESS.md:225 records the same class being fixed for the
FakePath users (tests/test_linux_notifier.cpp:33, tests/test_linux_injector.cpp:57 are now
pid-scoped). The fix was piecemeal; the remaining files above still collide, and the
reproduction shows real case failures, not just a theoretical race. Sequential `ctest` is
unaffected (single test entry), so CI stays green — this bites exactly when a dev/agent runs a
second tree's suite while CI or light-gates runs another (the 12-agent sweep doing fresh
build+ctest in parallel trees is a live example).

**Suggested fix.** Make `TempHome` pid-scoped (test_cli_autostart.cpp:29–31: add
`std::to_string(::getpid())` like test_linux_notifier.cpp:33), and rename the three apppaths
dirs to include pid (apppaths_test.cpp:153, 166, 208). Optionally centralize: make
`lwf_test::TempPath` (tests/test_env.h:38) pid+counter-scoped and migrate the fixed-name users
to it in one sweep, matching the documented downloader-test convention.

**Confidence: high** — root causes cited by line, reproduced with exact counts above.

### W09-4 (P3, nit): duplicated orphan-wired test files

**What.** Two pairs of files wired into `lwf_tests` (D-9 orphan wiring, CMakeLists.txt:316–335)
test the same subjects:

- `tests/router_test.cpp` vs `tests/test_router.cpp` — both test `core/ProviderRouter.h` with a
  byte-identical `Scripted` fake (router_test.cpp:12–33 == test_router.cpp:10–31). The case
  "router falls back to local when remote fails" is byte-identical (router_test.cpp:37–45 ==
  test_router.cpp:65–71), as is "router uses local when use_remote is false"
  (router_test.cpp:55–59 == test_router.cpp:73–77); "router prefers remote when healthy"
  (router_test.cpp:47–53) near-duplicates "router uses remote first when configured"
  (test_router.cpp:79–84).
- `tests/fsm_test.cpp` vs `tests/test_fsm.cpp` — both contain a full hand-maintained exhaustive
  6-state × 8-trigger table for `core/DictationFSM.h`: fsm_test.cpp:67–127 (with expected
  target states) and test_fsm.cpp:60–159 (accept/reject only). The walk-cycle and
  reject-invalid cases also overlap (fsm_test.cpp:45–65 vs test_fsm.cpp:8–36).

**Why it matters.** A behavior change in ProviderRouter or the FSM must now be applied in two
places in two styles; the twin exhaustive tables can silently drift (they currently agree —
cross-checked row by row).

**Suggested fix.** Merge the unique cases (router_test.cpp:61–65 null-remote, fsm_test.cpp's
target-state column) into test_router.cpp / test_fsm.cpp and delete the `*_test.cpp`
duplicates, or keep one exhaustive FSM table only (fsm_test.cpp's, extended with targets).

**Confidence: high** — all four files read end-to-end; duplication verified byte-for-byte for
the two named cases.

## Verified-clean areas

- **Registration**: all 73 `tests/` files accounted for — 67 .cpp in `lwf_tests`
  (CMakeLists.txt:257–391, including the Linux-only block), `main.cpp` (its entry point),
  `vad_selftest.cpp` in the conditional `vad-selftest` target with `add_test` +
  `SKIP_RETURN_CODE 77` in the same conditional (CMakeLists.txt:730–757, absent-not-failing in
  light builds by design), 4 headers. Both ctest entries carry
  `WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"` (CMakeLists.txt:342, 755–756). The bench
  binaries (lwf-bench, lwf-cloud-bench) are intentionally not ctest entries.
- **D-11 resume/preflight**: `tests/test_linux_downloader.cpp` — 19 cases pinning
  ComputeResumeOffset (stale-partial, resume-at-EOF), ExistingPartBytes (incl. a directory
  planted at the .part path), the strict-`>` preflight boundary and the pinned 64 MiB floor,
  RemainingDownloadBytes (the ENOSPC completable-resume rework scenario), and every
  PlanResumeRecovery verdict incl. the libcurl-8.14.1-verified 416/range shapes. The curl-side
  wiring is honestly documented as offline-untestable (no loopback-CA surface).
- **README command surface**: setup (test_setup_flow.cpp, incl. the empty-catalog spin guard
  R14-3), doctor (test_doctor.cpp — E-01/E-02/E-03/E-05/E-14, required-vs-advisory, exact fix
  strings, exit contract), status/report (test_status_report.cpp — full line contract + FR-14
  plant-phrase redaction), model (test_model_command.cpp — verified/mismatch/unpinned states,
  install-refusal, host naming), autostart (test_cli_autostart.cpp vs fake systemctl),
  `--trigger` (test_trigger_socket.cpp — parse incl. case/separator strictness, socket 0600
  placement, XDG validation N-4, round-trips, 16-deep queue cap with honest busy, idle reap).
  Only main.cpp's thin argv dispatch chain (src/main.cpp:1319–1430) is untested — it delegates
  to the pinned `*Main()`s; noted, not a finding.
- **Consent gate**: consent_test.cpp — all four verdicts, per-provider env names, case
  sensitivity, every-provider loop.
- **Cloud fallback-to-local promise**: stt_router_test.cpp ("falls back to local after a cloud
  failure", consent/key/provider triads, cancelled ≠ fallback, cleanup always local) + the
  per-provider error-taxonomy tests (gnani/elevenlabs/muse/test_openrouter through transport
  fakes).
- **Weak-test sweep**: no assert-true patterns (the lone `CHECK(true)` at test_engine.cpp:230
  is the deliberate `#else` no-op of a Linux-only probe); no mock-testing-itself patterns
  (fakes feed real subjects in every file reviewed); log assertions target the subjects' own
  contract strings (catalog IDs, doctor detail rows, recorded argv) rather than churny log
  lines; timing margins use `steady_clock` (src/cli/TriggerSocket.cpp:191) and poll-with-deadline
  (test_worker.cpp, ci daemon smoke), max case 2.30 s; rerun-flake hardening present
  (V0ConfigFixture seeds only-if-missing, apppaths ConfigStash, R22-1).
- **Build**: fresh Release tree builds with **0 warnings** under `-Wall -Wextra`; suite green
  540/540 in both Release and Debug at HEAD.
