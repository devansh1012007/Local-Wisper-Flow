# Ubuntu 24.04 Production Plan — Execution Plan for the Production & Polish Spec

| Field | Value |
|---|---|
| Repository | github.com/devansh1012007/Local-Wisper-Flow |
| Branch | `linux/ubuntu-24.04` |
| Verified at | `cb0389e` (docs(progress): record artifact-purge history rewrite), 2026-11-29 |
| Inputs | `docs/UBUNTU_PROD_SPEC.md` (owner draft, 2026-11-29, verbatim snapshot), the Ubuntu critical audit (IDs preserved by the spec), live code re-verification, baseline build evidence |
| Method | Five parallel read-only verification agents (P0, P1-OS, P1-runtime/CI, P2 surface, baseline build) anchored to `cb0389e`; results condensed into Sections 1–3 |
| Status | Ready for execution. Owner decisions D-1/D-2/D-4 (+ new D-8/D-9) gate the P2 phase (Section 5) |
| Evidence | `docs/agent-ops/20261129-ubuntu-prod/baseline.txt` (build/test/gates log) |

---

## 0. How to use this plan

1. The **spec** (`docs/UBUNTU_PROD_SPEC.md`) defines *what and why*: personas, jobs, FR-01..FR-19, UX surfaces, phase intent. This plan defines *how*: verified state, work lanes, sequencing, gates, and sub-agent assignments. Task IDs and acceptance criteria are the spec's; this plan only adds, corrects, and orders them.
2. Every claim below was re-verified at `cb0389e` with file:line evidence (Section 1). Where the spec's anchors drifted, Section 1.4 gives corrections — implementers should cite the corrected anchors.
3. Rules in `AGENTS.md` apply in full (digest in Section 6). The two hardest: one `docs/PROGRESS.md` row per task with gates run; never invent model URLs or SHA-256 values.
4. Scope guardrails are the spec's Section 9 (no Windows feature work, no cloud STT on Linux, no telemetry, no root/uinput injection, English only, Ubuntu 24.04 amd64 only).

---

## 1. Verified baseline at `cb0389e`

### 1.1 Verdict summary

| Spec phase | Items | Verdict at `cb0389e` |
|---|---|---|
| P0 (blockers) | P0-1 .. P0-7 | **7/7 CONFIRMED**. Two are worse than the spec states: P0-4 (crash marker is effectively *never created* — unterminated `char path[600]` fed to `open()`, not merely truncated) and P0-5 (history is dead on **both** platforms, not just Linux — `RecordHistory` has zero call sites and `IEngineSink` has no result hook, so the spec's "preserve the existing Windows RecordHistory" is a false premise). |
| P1 (trust) | P1-1 .. P1-18 | **18/18 CONFIRMED**, five with adjustments: P1-1 (also the *default* `Ctrl+Win` PTT binding is dead on X11), P1-12 (spec's two anchors are swapped), P1-16 (regression is bigger — Windows release pipeline broken), P1-17 (five matrix rows T04–T08 lack evidence, not four), P1-18 (structural: the listener/evdev sources are not compiled into the test target at all). |
| P2 (product surface) | command surface + FR-01..FR-19 | CLI is ~90% NOTHING: the binary parses exactly `--daemon`, `--smoke`, `--version`, `--help`, and no-flags-TUI (`src/main.cpp:1092-1132`). No subcommand dispatch exists. Reusable assets listed in Section 1.5. |

### 1.2 Build and gate baseline

Stand-in environment (no Ubuntu 24.04 box in this sandbox): Debian 13 trixie, gcc 14.2, CMake 4.4.5 (pip), `-j2`, X11 core headers from the system, `libxtst/libncurses/libxi` dev packages extracted into a local sysroot (no root). Full log: `docs/agent-ops/20261129-ubuntu-prod/baseline.txt`.

| Gate | Result | Key numbers |
|---|---|---|
| Configure (light/default build) | PASS | 19 s; `LWF_HAVE_X11`, `LWF_HAVE_XTST`, `LWF_HAVE_CURSES` all defined |
| Build (G1) | PASS | ~78 s at `-j2`; **zero `warning:` lines**; targets `local-wisper-flow` (1.05 MB), `lwf_tests`, `lwf-bench`, `lwf-cloud-bench` |
| ctest (G2, incl. G5 config_v0) | PASS | 245/245 doctest cases, 10487/10487 assertions |
| Hygiene (G4) | PASS | `hygiene: OK` (`--self-test` not run — it plants offender files) |
| Smoke | PASS | banner contract matches CI (`hotkey=165 model=ggml-base.en.bin stt_provider=local stt_consent=false`), exit 0 |
| `--daemon` | NOT RUN | no display in sandbox; CI's headless daemon smoke unverified here |
| **Privacy (`check_no_network.sh`)** | **FAIL at HEAD** | 7 ofstream hits outside the allowlist → **UP-B1**, see below. Source-level: fails on every machine, so the CI `linux-ubuntu-24` job is red at this HEAD |

### 1.3 New findings register (beyond the spec)

**Blockers found by verification:**

- **UP-B1 — privacy gate is red at HEAD.** `scripts/check_no_network.sh` fails on 7 file-write hits outside its allowlist: `src/core/AtomicFile.cpp:12`, `src/core/TransformStore.cpp:496`, `src/core/StatsStore.cpp:312`, `src/core/DictionaryStore.cpp:430`, `:465`, `:717`, `src/core/ApiKeyStore.cpp:128`. The allowlist covers only CrashReporter/HistoryStore/Log/SettingsStore. This contradicts the S9 ledger note ("check_no_network.sh OK") — most likely the stores grew after the gate last ran. Triage first: either extend the allowlist for the text stores (each with a one-line justification, matching the gate's existing pattern) or route the stores through the allowlisted writers. Until then **no CI leg can go green**, which blocks every other workstream's acceptance gate.
- **UP-B2 — Windows release pipeline is broken at HEAD.** The branch dropped `set_target_properties(local-wisper-flow PROPERTIES OUTPUT_NAME LocalWisperFlow)` and `WIN32_EXECUTABLE TRUE` (both present at the merge-base and on `main`), while `.github/workflows/release.yml:104`, `scripts/package_windows.ps1:42-44`, and `installer/lwf.iss:41` all expect `build/Release/LocalWisperFlow.exe` (GUI subsystem). HEAD's `ci.yml` also removed main's windows-2022 job. Restoring the two target properties (or adapting the whole release chain) is a prerequisite for gate G-W honesty. Extends spec P1-16.

**New findings folded into existing items** (evidence in Section 3 cards):

| ID | Finding | Folded into |
|---|---|---|
| UP-N1 | Default PTT binding `Ctrl+Win` (`HotkeyBinding.cpp:191`) never fires on X11 — same mechanism as chords; the *out-of-the-box* hotkey is dead | P1-1 (+ new decision D-8) |
| UP-N2 | Learn mode `XGrabKeyboard`s the whole keyboard with no cancel key and no timeout (`LinuxHotkeyListener.cpp:402-412`) — a hesitant user has every keystroke swallowed system-wide | New P1 item (Lane B) |
| UP-N3 | No `XInitThreads` while two Xlib displays are used from two threads (listener worker + injector on engine thread) — latent Xlib race | P0-7 |
| UP-N4 | Listener's own poll loop ignores `POLLERR`/`POLLHUP` on the X connection fd (`LinuxHotkeyListener.cpp:416-420`) — same pattern as evdev spin | P0-7 |
| UP-N5 | Light-build hotkey press actively misleads: `NullAudioCapture` → engine logs "tap ignored: recording too short" (`DictationEngine.cpp:376-379`); "ready" toast also fires with *no hotkey backend at all* (`main.cpp:1017-1019` unconditional vs `:1036` guard) | P0-1 |
| UP-N6 | evdev device sort is lexical, so `event10` precedes `event2`; with ≥11 devices the cap of 8 cuts arbitrarily | P1-4 |
| UP-N7 | 32 orphan test files (~324 doctest cases) are never compiled — `tests/` has ~569 cases in 69 files but `lwf_tests` compiles only 38 files (~245 cases); orphans include `vadgate_test.cpp`, `test_dictionarystore.cpp`, `test_statsstore.cpp`, all UI-page tests | New decision D-9 (Lane D) |
| UP-N8 | `vad-selftest` target is defined (`CMakeLists.txt:460-465`) but never `add_test`'d — even with ONNX in CI it would not run under ctest | P1-15 |
| UP-N9 | `silero_vad.onnx` is fetched from a mutable `master` ref with no hash pin (`install_ubuntu_deps.sh:50-55`) — weaker than the ONNX tarball it sits next to | P1-7 |
| UP-N10 | SIGHUP reload is more incomplete than the spec states: hotkey bindings, snippet *entries*, and the dictionary are never reloaded; `EngineSettings` is copied by value into the engine with no setter, so `min_hold_ms`/`max_recording_ms`/`streaming_*` also lie about `hot_apply` | P1-8 / P1-5 |
| UP-N11 | Repo root tracks `config.json` (ships `hotkey_code:165`) and `transforms_test_tmp.json` (leaked test output); `ConfigPath` imports `config.json` from the exe dir on first run (`main.cpp:825-839`) — a packaged `.deb` would silently seed every user's config | Packaging prep (Lane E); replaces obsolete P2-12 |
| UP-N12 | `ConfigManager::Save()` returns `void` (`ConfigManager.h:17`) — FR-17's "failed save keeps the unsaved flag" is structurally impossible until a failure channel is plumbed | P2-9 |
| UP-N13 | `TuiApp` editor accepts only ASCII (`key >= 32 && key < 127`, `TuiApp.cpp:184`) and backspace pops one *byte* (`:172-177`); no quit-confirm, no resize handling, no NO_COLOR | P2-9 (confirms spec L1) |
| UP-N14 | README's Linux section builds only the light binary and never mentions `--daemon`, the TUI, or `docs/UBUNTU_*.md`; `docs/ARCHITECTURE.md` still calls the Linux binary a "stub" | Docs task in P2 (spec Step 8 checklist) |
| UP-N15 | `docs/UBUNTU_TEST_MATRIX.md` T08 claims the crash marker is "agent-verified" — impossible at HEAD per P0-4; T07's expected result asserts hot-apply behavior the code doesn't have | P1-17 |
| UP-N16 | A grabbed chord key is consumed and never replayed, so users lose keystrokes *and* get no dictation | P1-1 |
| UP-N17 | `WriteAll` writes stdin to a *blocking* pipe with no deadline and swallows partial writes; the 2 s tool timeout starts only after the write completes (`LinuxProcess.cpp:59-83, 144-145`) | P1-12 |

**Correction to the verification record:** one verification pass initially reported `.github/` as absent at HEAD; `git ls-files` confirms `.github/workflows/ci.yml` and `release.yml` **are present and were analyzed in full** (P1-14/P1-15 evidence is against the real files).

### 1.4 Anchor corrections for the spec (use these when implementing)

| Spec item | Spec anchor | Corrected anchor at `cb0389e` |
|---|---|---|
| P1-2 | `LinuxHotkeyListener.cpp:155-166, 334-336` | grab computation `:119-190` (no role filter), install `:333-336`, release `:434-436`, armed flag `:268-271` |
| P1-6 | `LinuxTextInjector.cpp:275-328` | clipboard path `:211-282`, `RestoreClipboardLater` `:305-329` |
| P1-8 | "saved; daemon reloaded" at `TuiApp.cpp:338` | string lives at `SettingsMenuModel.cpp:289`; `TuiApp.cpp:338` is the `*` help legend |
| P1-12 | argv-after-fork `:70-81`, silent write `:120-127` | **swapped**: argv-after-fork = `:120-127`, silent/blocking write = `:59-83` |
| P1-16 | `CMakeLists.txt:452-474` | block spans `:435-478`; regression also includes dropped `OUTPUT_NAME`/`WIN32_EXECUTABLE` |
| P1-17 | rows T04, T05, T07, T08 | rows **T04–T08** (five) |
| P0-5 | "preserve the existing RecordHistory on Windows" | no live Windows history path exists; both platforms fixed by the same sink hook |

All other spec anchors (CMakeLists.txt:16; main.cpp:753/904/1017-1019/116/805/1023-1033; LinuxProcess.cpp:149-176; LinuxHotkeyListener.cpp:445-474; CrashHandler.cpp:76-96; LinuxHotkeyEvdev.cpp:35/57/107-116/193-196; LinuxTextInjector.cpp:160-209; ActiveWindow.cpp:83-91; SingleInstance.cpp:42-77; LinuxPlatform.cpp:156-177; LinuxKeysym.cpp:137-139/165-214; LinuxNotifier.cpp:57; install_ubuntu_deps.sh:32-43; ci.yml:19-23/29-36/56-70/72-76) verified **exact**.

### 1.5 Ready-made assets for P2 (verified, reuse before building)

1. **Model chain is portable**: `src/core/Onboarding.{h,cpp}` (ParseModelsJson, PlanResume incl. checksum-failure detection) + `models.json` (name/url/sha256/size_bytes, pinned) + `src/core/Sha256` — only the downloader is Windows-only (`WindowsDownloader`, WinHTTP). P2-2 needs a Linux downloader + privacy-gate allowlist entry, not a new design.
2. **`HistoryStore`** (Append/Search/Last/Export, retention, atomic compaction) and **`StatsStore`** (per-day counters incl. per-app/per-category maps, atomic save) are complete and tested but currently *dead code* — P2-4 revives StatsStore for `status`/`report` counters; P0-5 wires HistoryStore.
3. **`SettingsMenuModel`** is headless and well-tested (`tests/test_tui_model.cpp`, 8 cases) — P2-9's model-level work extends it; the TUI front-end needs the UP-N13 fixes.
4. **`lwf::linuxplatform`** probe/control surface (`DetectSession`, `ProbeCapabilities`, `DaemonLockFile`, `ReadDaemonPid`, `IsProcessAlive`, `SendReloadToDaemon`) maps almost 1:1 onto `doctor` checks and is the natural substrate for the P2-7 `--trigger` socket (extend the flock'd pidfile handshake rather than inventing daemon discovery).
5. **`ErrorCode`** already covers ~8 of the E-01..E-15 conditions (`ModelMissing`, `InjectFailed`, `ClipboardBusy`, `MicUnavailable`, `ChecksumMismatch`, `InjectBlockedElevated`, ...) — P2-10 extends `UserMessage` into the condition/message/next-step catalog instead of starting a parallel system.
6. **CI `linux-ubuntu-24` job** already runs configure/build/ctest/hygiene/privacy/smoke + a headless daemon smoke + a full-build leg — the harness the spec's acceptance tests need.

---

## 2. Execution structure: lanes

Six lanes after a serial unblock lane. Lane ownership is by *file* to avoid merge conflicts; nothing outside a lane's file set may be touched by that lane.

| Lane | Owns (files) | Items, in order | May run in parallel with |
|---|---|---|---|
| **L0 — Unblock & reconcile** (serial, first) | `ci.yml`, `check_no_network.sh`, `docs/UBUNTU_TEST_MATRIX.md`, CMake target properties, merge from `main` | UP-B1 → P1-14 → UP-B2 → P1-17/UP-N15 → merge `main` into the branch (file-level overlap with main's last 6 commits is empty; still record gate G-W state) | nothing (everything depends on green CI) |
| **LA — Daemon lifecycle & process** | `src/main.cpp`, `src/os/CrashHandler.cpp`, `src/core/IEngineSink.h`, `src/core/DictationEngine.cpp`, `src/os/LinuxProcess.cpp`, `src/os/LinuxNotifier.*`, `src/os/SingleInstance.cpp`, `src/core/Log.cpp`, `src/os/DataDir.cpp` | P0-2 → P0-4 → P0-5 → P0-1(+UP-N5) → P1-12(+UP-N17) → P1-13 → P1-9 → P1-10 → P1-5+P1-8(+UP-N10, shares the reload block; coordinate with LB for `UpdateBindings` call) | LB, LC, LD after L0 |
| **LB — Input (X11/evdev/keysym)** | `src/os/LinuxHotkeyListener.*`, `src/os/LinuxHotkeyEvdev.*`, `src/os/LinuxKeysym.cpp`, `src/core/HotkeyBinding.cpp` (default binding only, D-8) | P0-3 → P0-7(+UP-N3/N4) → P0-6 → P1-1(+UP-N1/N16) → P1-2 → P1-4(+UP-N6) → P1-11 → UP-N2 | LA, LC, LD after L0 |
| **LC — Injection, clipboard, installer** | `src/os/LinuxTextInjector.*`, `src/os/ActiveWindow.cpp`, `scripts/install_ubuntu_deps.sh`, `docs/UBUNTU_DEPS.md` | P1-3 → P1-6 → P1-7(+UP-N9) | LA, LB, LD after L0 |
| **LD — Tests & race detection** | `tests/*`, `CMakeLists.txt` test registration only, new CI job | P1-18: red-test homes for LA/LB/LC items (each lands with its fix), `tests/test_linux_evdev.cpp`, `tests/test_linux_hotkey_x11.cpp` (pure translation seam), `tests/test_singleinstance.cpp`, `tests/test_datadir_permissions.cpp`, TSan CI job (P1-5 acceptance), UP-N7 decision D-9, UP-N8 `add_test(vad-selftest)` | continuous; pairs with LA/LB/LC |
| **LE — Product surface (P2)** | new `src/cli/`, `src/core/StatsStore` revival, `src/ui/tui/*`, CPack/packaging files | Spec Step 6 order: doctor (P2-3) → status/report (P2-4) → setup (P2-1) → model (P2-2) → autostart (P2-5) → trigger/backends (P2-7, portal P2-6 after Q-2) → packaging (P2-8, +UP-N11) → TUI + catalog (P2-9/P2-10, +UP-N12/N13) → docs (UP-N14) | after D-1/D-2/D-4 settled and LA's P0-1/P0-5 landed (honest status + history are prerequisites) |
| **LF — Validation** | `docs/UBUNTU_TEST_MATRIX.md`, `docs/agent-ops/*`, VM/pilot scripts | Harness H-1 (Xvfb+xdotool), T-rows T01–T10 with committed evidence, five-user pilot (spec Appendix B) | continuous from M1 |

**Sequencing rationale:** L0 first because every acceptance gate needs green CI (UP-B1 makes it red today). Within LA, P0-2 lands first because P1-12/P1-13 acceptance tests spawn subprocesses and would be red for the wrong reason while SIGCHLD is `SIG_IGN`. Within LB, P0-3 before P1-1/P1-2 (same file, same event loop). P0-5 before LE's status/report (they read history/counters). Nothing in LA–LD requires any owner decision; LE requires D-1/D-2/D-4 (Section 5).

---

## 3. Task cards

Format per card: verified evidence → fix → red test (exact home at HEAD) → gate. Acceptance criteria remain the spec's (Section 2.1/4); estimates: S < 1 h, M half-day, L day+.

### 3.1 Lane L0

**UP-B1 privacy gate red.** Evidence: Section 1.2. Fix: triage the 7 hits — text stores (`AtomicFile`, `TransformStore`, `StatsStore`, `DictionaryStore`, `ApiKeyStore`) are legitimate writers; extend the gate's write-allowlist with per-file justifications (the gate self-tests this pattern), or route them through an allowlisted writer. Do **not** weaken the network-allowlist. Red test: `check_no_network.sh` self-test already plants offenders — keep it green. Estimate S. *Blocks all CI acceptance.*

**P1-14 CI can pass on failure.** Evidence: `ci.yml:29` build piped to `tee` without `pipefail`; G1 grep passes vacuously when `build.log` is missing; daemon smoke uses `sleep 2`/`sleep 1` (`:62/:66`). Fix: `set -euo pipefail` (or `shell: bash` with pipefail) on piped steps; `test -s build.log` before the G1 grep; poll-with-deadline loops. Red test: deliberately-broken-build PR fails CI (spec AC). Estimate S.

**UP-B2 Windows release pipeline.** Evidence: Section 1.3. Fix: restore `OUTPUT_NAME LocalWisperFlow` + `WIN32_EXECUTABLE TRUE` on `local-wisper-flow` (or adapt `release.yml:104`/`package_windows.ps1:42-44`/`lwf.iss:41` — pick one, record in `docs/QUESTIONS.md`); decide whether to restore a windows-2022 CI leg now or defer with an explicit ledger note. Gate: G-W. Estimate S (properties) / M (CI leg).

**P1-17 + UP-N15 matrix honesty.** Evidence: T04–T08 marked "agent-verified" with zero evidence links; T08 impossible at HEAD (P0-4); T07 asserts hot-apply the code doesn't have. Fix: downgrade all five to "pending" until each links a committed script output under `docs/agent-ops/`; fix T07's expected text after P1-8. Estimate S.

**Reconcile with `main`.** `main` has 6 commits the branch lacks (PR #7–#9, Windows UI fixes); file-level overlap since the merge-base is empty, so a merge should be clean — verify, run the full gate set, record G-W state (no zig, no Windows box: stays "pending" per `AGENTS.md`).

### 3.2 Lane LA — P0 cards

**P0-2 SIGCHLD (audit C1).** Evidence: `main.cpp:753` `signal(SIGCHLD, SIG_IGN)`; `LinuxProcess.cpp:149` `waitpid` → `-1/ECHILD` → `launched=false`, `exit_code=-1` for *every* completing child. Blast radius verified: every toast logs "notify-send failed: waitpid failed" (`LinuxNotifier.cpp:57-63`); the Wayland clipboard path throws `ClipboardBusy` after a successful copy (`LinuxTextInjector.cpp:236-259`) so every Wayland dictation errors and never shows the paste hint. Fix: drop `SIG_IGN`; every child is spawned via `LinuxProcess::Run`, which reaps in all paths. Red test: extend `tests/test_linux_process.cpp` (its `RunSh` helper already runs real subprocesses): install `SIG_IGN`, run `true`, expect exit 0 — fails before, passes after. Estimate S.

**P0-4 crash marker (audit H3).** Evidence: `CrashHandler.cpp:92-93` `sizeof(buffer)` on `char*` (7 chars cumulative); `AppendDigits` (`:76-90`) unbounded; `char path[600]` (`:99`) uninitialized and never NUL-terminated → `open()` reads stack garbage → marker effectively never created; `FindUnseenCrash`'s `crash-<digits>.txt` match unreachable. Linux installs via sigaction (`:143-146`); Windows path is fine. Fix: capacity params for both helpers, NUL-terminate, length check that truncates the timestamp not the directory (spec Step 4.2). Red test: fork-based case in `tests/test_crash.cpp` (handler `_exit()`s, so plain doctest can't host it) or a CI script probe with `LWF_HOME=$(mktemp -d)`. Estimate S code, M with test.

**P0-5 history (audit H4).** Evidence: `RecordHistory` defined at `main.cpp:116` (Windows bridge) and `:805` (`DaemonBridge`) — zero call sites repo-wide; `IEngineSink.h:10-11` declares only `OnStatus`/`OnError`; engine success path `DictationEngine.cpp:444-474` goes `pipeline_.Process` → `InjectText` and **discards the transcript on inject failure** (`:459-466`); `HistoryStore::Append` exists and is unit-tested. Fix per spec Step 4.3, amended: add `virtual void OnDictationResult(const HistoryEntry&)` (default no-op) to `IEngineSink`; call it from the engine *before* injection and again on inject failure; implement in `DaemonBridge` via `history_.Append` (collapse the redundant `history_enabled` double-gate at `main.cpp:806` vs `:969`); populate `duration_ms` from `capture_start_ms_`. Both platforms get the same hook (UP-B note: no live Windows path to preserve — but keep the Windows bridge compiling, gate G-W). Red test: extend `tests/Fakes.h` `RecordingSink` (currently statuses/errors only) + the existing forced-injector-failure case `tests/test_errors.cpp:41-47`: assert a history entry exists. Estimate M.

**P0-1 honest status (L3 + new).** Evidence: `CMakeLists.txt:16` default OFF; light build = `NullAudioCapture` + `UnavailableStt` (`main.cpp:759-764, 881, 886, 906`); notice is log-only (`:904-905`); "ready" toast + log unconditional (`:1017-1019`) even with no hotkey backend; light-build press misleads as "tap ignored: recording too short" (UP-N5); no `status` command exists (spec's AC references one — closest surfaces today are `--smoke` banner and the TUI `i` overlay `TuiApp.cpp:311-325`, which never shows engine availability). Fix: gate `:1017-1019` on engine+hotkey availability; light builds get the E-01 message in toast + log; extend the banner/TUI overlay with capability honesty; packaging default per D-1. Red test: banner/overlay assertions extend `tests/test_tui_model.cpp` or a new `tests/test_banner.cpp`; the daemon-level assertion rides the CI smoke. Estimate S (messages) / M (status surface).

**P1-12 process hardening (after P0-2).** Evidence: argv heap-built in the child post-fork (`LinuxProcess.cpp:120-127`); `WriteAll` (`:59-83`) returns void, swallows partial writes/EAGAIN, and writes to a *blocking* pipe with no deadline (timeout starts after the write, `:144-145`). Fix: build argv before fork (or `posix_spawn`); `WriteAll` returns bytes/error propagated to `RunResult.error`; optional non-blocking write with deadline. Red test: `tests/test_linux_process.cpp` — child exits before consuming stdin → failure detected (the 200 KB happy path already exists at `:66-75`). Estimate M.

**P1-13 notifier worker.** Evidence: `LinuxNotifier.cpp:57` synchronous `notify-send` (5 s timeout) called from the engine thread (`DictationEngine.cpp:66` → `DaemonBridge::OnError` → `main.cpp:800-803`), the inject path (`LinuxTextInjector.cpp:277`), and the main loop (`main.cpp:1048-1054`). Fix: queue + dedicated worker + collapse rule (≤1 start cue / 2 s; same-error collapse / 60 s — spec §3.6). Red test: fake runner that sleeps 2 s; `Notify` returns < 100 ms (extend the `SetRunner` seam pattern from `tests/test_linux_injector.cpp:197-231`). Estimate M.

**P1-9 permissions.** Evidence: zero `umask|chmod|0600|0700` in `src/`; `DataDir.cpp:61` `create_directories` (0755); `HistoryStore.cpp:123`, `Log.cpp:113`, `SettingsStore.cpp:228/236`, `CrashReporter.cpp:39` all 0644; lock at 0666 (`SingleInstance.cpp:63`). Fix: `umask(077)` early in the Linux `main()` + explicit perms on the data dir and the files above. Red test: new `tests/test_datadir_permissions.cpp` (LWF_HOME → temp, `stat()` 0700/0600). Estimate S–M.

**P1-10 single instance.** Evidence: lock falls back to `/tmp` (`SingleInstance.cpp:42-45`), `open` without `O_NOFOLLOW` at 0666 (`:63`), pid written without `ftruncate` (`:73-77`), open-failure and real conflict both exit 0 claiming "already running" (`main.cpp:843-845`). Fix: tri-state result (ok/conflict/error), per-user fallback dir instead of `/tmp`, `O_NOFOLLOW`, `ftruncate`, exit 1 only on open failure. Red test: new `tests/test_singleinstance.cpp`. Estimate S–M.

**P1-5 + P1-8 reload correctness (one card — same block).** Evidence: `main.cpp:1023-1033` mutates `notifier.enabled_`, `injector.inject_delay_ms_`, `spoken.aggressive_`, `snippets.mode_`(move-assign of `std::string` — torn-read potential), `cleanup.enabled_` while the engine thread reads them (`TextPipeline.cpp:79/86/101`, `LinuxTextInjector.cpp:261`); none atomic/mutexed; `SettingsStore` itself is internally locked (the race is in the derived objects). `UpdateBindings` exists on both Linux backends (`LinuxHotkeyListener.cpp:273-284`, `LinuxHotkeyEvdev.cpp:157-161`) but is called only in the `#ifdef _WIN32` block (`main.cpp:560, 584`); schema marks all hotkey keys `hot_apply=true` (`SettingsStore.cpp:21-27`) and the TUI advertises "daemon reloaded" (`SettingsMenuModel.cpp:289`); `EngineSettings` is snapshotted by value with no setter (UP-N10). Fix: route reload through an engine event or make scalars atomic + copy-on-write for snippet entries; call `hotkey->UpdateBindings(LoadBindingsLinux(...))` in the Linux reload path; label restart-only keys (FR-16); add a settings setter or document the restart set. Acceptance: ThreadSanitizer CI job proves the fix (spec Step 5) — job owned by LD. Estimate M–L.

### 3.3 Lane LB — input cards

**P0-3 auto-repeat (audit C2).** Evidence: `LinuxHotkeyListener.cpp:448` type filter → `:464` `is_down` → `:471` `tracker.Feed` with no repeat filtering; no `XkbSetDetectableAutoRepeat` anywhere; with X default repeat, the fake release emits `PttRelease` (`HotkeyTracker.cpp:149-155`) and the paired press fires `Toggle` inside the 400 ms double-tap window (`HotkeyTracker.h:25`) — hold-to-talk ends and hands-free flips on. Evdev path is already immune (`LinuxHotkeyEvdev.cpp:207-209`). Fix: `XkbSetDetectableAutoRepeat(display, True)` + return check after `XOpenDisplay` (`:312`), plus a keycode-keyed ≤50 ms release filter. Red test: harness H-1 (spec Step 3); a tracker-level pattern test (fake release + immediate press ≠ release) extends `tests/test_hotkey.cpp` — note the existing "key repeats are ignored" case (`:145-152`) covers only press-while-held and masks the real bug. Estimate M.

**P0-7 X I/O + threading (audit H6, +UP-N3/N4).** Evidence: no `XSetIOErrorHandler` in `src/`; only brief `XSetErrorHandler` around grabs (`:331/338, 388/394`); two X connections (listener `:312`, injector `LinuxTextInjector.cpp:70-75`) used from two threads with no `XInitThreads`; listener poll ignores `POLLERR/POLLHUP` on the X fd (`:416-420`); `RunDaemon` never checks listener health → X loss = default handler `exit()`, nothing in `lwf.log`. Fix: `XInitThreads` at startup; install `XSetIOErrorHandler` once (Xlib contract: it must not return — longjmp/exit-to-supervisor design, then supervisor reconnects with backoff ≤ 30 s per FR-18); drop dead fds from the listener poll. Red test: harness (kill X connection → log + recovery ≤ 30 s), tracked as a T-row. Estimate L.

**P0-6 evdev spin (audit H8).** Evidence: `LinuxHotkeyEvdev.cpp:193-196` checks only `POLLIN`; no POLLERR/POLLHUP anywhere; no fd close/rescan lifecycle beyond Start/Stop; dead fd = 100% CPU. Fix per spec Step 4.4: on `POLLERR|POLLHUP|POLLNVAL` log, `close`, drop from set; rescan after 1 s when empty; keep the 100 ms timeout. Red test: the fd set must become injectable (extract the poll step or constructor-inject fds) → new `tests/test_linux_evdev.cpp`; CPU sampled < 5% over 2 s after closing the write end of a pipe. Estimate M code, M–L scaffolding.

**P1-1 chords + default binding (audit H1, +UP-N1/N16).** Evidence: only the main key is grabbed (`:159-162`), modifier-only chords grab each modifier under the others' mask (`:163-188`); dispatch converts only the event's key (`:451-473`) and never reads `event.xkey.state`; `HotkeyBinding::IsSatisfied` needs *all* keys down → chords never match; learn mode already synthesizes correctly (`:487-489` + `AddStateModifiers` `:57-71`) — the header (`LinuxHotkeyListener.h:8-12`) even documents the missing fix; default PTT `Ctrl+Win` (`HotkeyBinding.cpp:191`) is dead on X11 for the same reason; the grabbed key is consumed with no replay. Fix: synthesize modifier down/up from `state` deltas in `HandlePendingEvents` using the existing `AddStateModifiers` helper; keep a per-event previous-state mask. Red test: extract the state→`RawKeyEvent` translation into a pure function → new `tests/test_linux_hotkey_x11.cpp`; end-to-end via FR-07 XTest. Also decide D-8 (default binding) — `Ctrl+Win` cannot work until this lands; a single key (e.g. Right Alt per spec §3.3) is the honest default meanwhile. Estimate M.

**P1-2 Escape scope (audit H2).** Evidence: `hotkey_cancel` default `Escape` (`SettingsStore.cpp:24`); `LoadBindings` adds Cancel unconditionally (`HotkeyBinding.cpp:203-208`); `ComputeGrabs` (`:119-190`) has no role filter; installed at startup (`:333-336`), released only at shutdown (`:434-436`); `SetCancelArmed` is tracker-only (`:268-271`) — Escape is swallowed system-wide for the entire daemon uptime. Fix per D-6: atomic armed flag → worker re-grabs excluding the Cancel binding when idle. Red test: grab-set computation as a pure function of (bindings, armed) in `tests/test_linux_hotkey_x11.cpp`; `xev` check per FR-08. Estimate M.

**P1-4 evdev device selection (audit H7, +UP-N6).** Evidence: `kMaxDevices = 8` (`:35`), lexical `std::sort` (`:57` — `event10` < `event2`), open-first-8 with no `EVIOCGBIT(EV_KEY)` probe (`:107-116`); mice/touchpads occupy slots; real keyboards can be excluded. Fix: capability probe, natural device ordering, drop/raise the cap, log excluded devices. Red test: fake device list (extract scan/filter from the anonymous namespace). Estimate S–M.

**P1-11 keysym collisions (audit M9).** Evidence: core speaks Windows VK codes (`LinuxKeysym.h:5-8`); ASCII passthrough `0x20..0x5F` (`LinuxKeysym.cpp:137-139`) includes the VK-colliding codes — `-`≡Insert, `[`≡Win(0x5B), arrows≡`% & ' (` (`:118-125`); inverse table folds identically (`:165-214`); `tests/test_linux_keysym.cpp` asserts the collisions, not distinctness. Fix (conservative): exclude `0x23-0x28, 0x2D, 0x2E, 0x5B-0x5D` from passthrough; (invasive, defer): native keysym representation through `HotkeyBinding`/`HotkeyTracker`. Red test: `KeysymToCoreVk('[') != KeysymToCoreVk(XK_Super_L)` etc. Estimate M.

**UP-N2 learn-mode lockup.** Evidence: `XGrabKeyboard` at `:402-412`; `HandleLearnEvent` (`:481-484`) exits only on a non-modifier KeyPress. Fix: Escape cancels learn + 10 s timeout + visible escape hint. Red test: pure-function test of the learn-exit predicate. Estimate S.

### 3.4 Lane LC — injection/installer cards

**P1-3 focus guard (audit H5).** Evidence: `InjectText` (`:331-352`) → `InjectViaTyping` (`:160-209`) / `PasteViaXTest` (`:284-303`) with zero window inspection; `PosixActiveWindow::Get()` returns `{}` (`ActiveWindow.cpp:83-91`); Windows analog exists (`WindowsTextInjector.cpp:159-192` `ForegroundIsElevated` → refuses with `ErrorCode::InjectBlockedElevated` — the E-08 code exists and is unused on Linux). Fix: Linux resolver (`_NET_ACTIVE_WINDOW`/`XGetInputFocus` → `_NET_WM_PID` → `/proc/<pid>/status` uid check), guard at the top of `InjectText` throwing `InjectBlockedElevated`, injectable probe seam. Red test: fake resolver in `tests/test_linux_injector.cpp` (copy the `SetRunner` seam pattern); manual `sudo`-prompt check per FR-09. Estimate M.

**P1-6 clipboard restore (audit H10).** Evidence: `RestoreClipboardLater` (`:305-329`) sleeps 150 ms then restores *unconditionally* — the comment ("if the clipboard still holds our text") describes a check that was never written; on Wayland the restore fires 150 ms after the "Press Ctrl+V" toast, so the user's paste reads the OLD clipboard (near-deterministic FR-11 violation). Fix: read back (`wl-paste`/`xclip -o`) and compare before restore; defer/skip restore on Wayland with a notification; make the restore thread joinable/deterministic so it is testable. Red test: fake runner returning a different clipboard on readback → user's copy survives. Estimate M.

**P1-7 installer (audit H11, +UP-N9).** Evidence: `/tmp/onnxruntime-linux-x64-1.20.1.tgz` predictable path reused across runs (`install_ubuntu_deps.sh:32, 38-41`), no checksum anywhere; `silero_vad.onnx` from a mutable `master` ref (`:50-55`); repo precedent exists (`fetch_deps.sh:45` mktemp, `verify_model_hashes.sh`, AGENTS "never invent SHA-256"). Fix: `mktemp`/`$XDG_RUNTIME_DIR` download, pinned SHA-256 verified before extraction (pin taken from the official release page, date+URL recorded in `docs/UBUNTU_DEPS.md`), same for the VAD model (ask the owner for the pin — do not guess); no cross-run `/tmp` cache. Red test: self-test pattern from `check_licenses.sh:27-41` — planted wrong-hash file aborts. Estimate S.

### 3.5 Lane LE — P2 cards (readiness-annotated)

Build in the spec's Step 6 order; readiness ratings from verification (Section 1.5):

| Item | Today | Notes beyond the spec |
|---|---|---|
| P2-3 `doctor` | NOTHING | Assemble from existing probes: `DetectSession`, `ProbeCapabilities`, clipboard-tool check (`LinuxTextInjector::ChooseClipboardTool`), model presence+hash (`Onboarding`/`Sha256`), `ReadDaemonPid`/autostart state. Each check a small pure function (spec FR-13). |
| P2-4 `status`/`report` | NOTHING | Revive `StatsStore` (dead but complete, `tests/test_statsstore.cpp` orphaned — D-9); counters local-only; plant-phrase redaction test per FR-14. |
| P2-1 `setup` | NOTHING | Portable `Onboarding` chain + `models.json` sizes; parser must be extended for `display_name/language` fields (currently dropped); each step ends with a `doctor` check. |
| P2-2 `model install` | SKELETON | Linux downloader is new network surface → privacy-gate allowlist entry with justification + `strace` evidence (FR-03); no invented URLs/hashes. |
| P2-5 autostart | NOTHING | systemd user unit; check systemd presence, fallback message; re-login VM test. |
| P2-7 `--trigger` socket | NOTHING | Extend the flock'd pidfile handshake (`LinuxPlatform`) into a `$XDG_RUNTIME_DIR` socket, mode 0600 (FR-05 option 3). |
| P2-6 portal backend | NOTHING | Only after Q-2 (portal availability on 24.04 GNOME) — do not block the toggle fallback on it. |
| P2-8 `.deb` | NOTHING | CPack DEB; **UP-N11 first** (untrack root `config.json`/`transforms_test_tmp.json`, handle exe-dir config seeding); maintainer scripts place files only (FR-01); D-1 decides full-build default. |
| P2-9 TUI fixes | PARTIAL | Model is solid/tested; front-end needs UP-N13 (UTF-8 input, byte-vs-char backspace, quit-confirm, resize/80×24, NO_COLOR) and UP-N12 (`ConfigManager::Save` failure channel) before FR-17 is honest. |
| P2-10 catalog | SKELETON | Extend `ErrorCode::UserMessage` into condition/message/next-step with stable IDs (E-01..E-15); single catalog consumed by notifications, TUI, `doctor`, `report`. |
| P2-11 X recovery | — | Rides on P0-7 (LA). |
| P2-12 (obsolete) | DONE | The stray repo-root patch was already purged (ledger L4). Replaced by UP-N11 hygiene. |

---

## 4. Milestones

| Milestone | Contains | Exit criteria (spec definition-of-done + additions) |
|---|---|---|
| **M0 — Unblock** | Lane L0 complete | CI green on the PR **including the privacy gate** (UP-B1); pipefail + log checks live (P1-14); Windows pipeline decision recorded (UP-B2) with G-W state honest; matrix rows downgraded to pending (P1-17); branch reconciled with `main` |
| **M1 — P0 done** | LA items P0-2/4/5/1, LB items P0-3/7/6, red tests first | All P0 red tests green; T01, T04, T06, T08 verified on a real desktop; light build honest; wayland clipboard no longer errors on every dictation (P0-2 side effect) |
| **M2 — P1 done** | LA/B/C remaining P1 items + UP-N2, LD test debt | All P1 tests green; T02, T03, T05, T07 verified; **TSan job green** (P1-5); D-9 executed (orphan tests wired in or deleted); G-W recorded or explicitly pending |
| **M3 — P2 MVP** | Lane LE in Step-6 order | Clean-VM install-to-first-dictation < 10 min in pilot; T09, T10 verified; `doctor` exits 0 on a configured desktop; release checklist items closed |
| **M4 — Validation & pilot** | Lane F | T01–T10 verified or explicitly pending with owner approval; five-user pilot results in `docs/agent-ops/`; owner sign-off D-1..D-7 |

---

## 5. Decisions and open questions

Spec D-1..D-7 and Q-1..Q-4 stand unchanged (spec Section 5), with needed-by dates:

| ID | Needed before | Default per spec |
|---|---|---|
| D-1 package includes speech engine | P2-8 (and P0-1's packaging clause) | Yes |
| D-2 Wayland hotkey order (portal → toggle, evdev opt-in) | P2-6/P2-7 | Yes |
| D-4 Linux downloader allowed in privacy gate | P2-2 | Yes, with SHA-256 + consent + logged host |
| D-3 GUI for setup | P2-1 (revisit only if pilot fails) | No |
| D-5 `.deb` first | P2-8 | Yes |
| D-6 cancel-key grab only while armed | P1-2 | Yes |
| D-7 support scope | always | Ubuntu 24.04 amd64, X11 + GNOME/Wayland |
| **D-8 (new) default PTT binding** | P1-1 (interim), P2-1 | `Ctrl+Win` is dead on X11 until modifier synthesis lands; recommend Right Alt (single key) as the shipped default, matching spec §3.3 |
| **D-9 (new) orphan tests** | M2 | 32 uncompiled test files (~324 cases): wire the ones whose subjects are compiled (StatsStore, VAD gate, atomic file, apppaths, ...) into `lwf_tests`, delete the ones for code that no longer exists; record the list |

Open questions Q-1..Q-4 (spec Section 5) need evidence, not opinion — schedule the clean-VM checks before P2-6 and P2-8.

---

## 6. Working rules (binding, from `AGENTS.md`)

1. **Ledger:** read `docs/PROGRESS.md` before starting; one row per task with gates run. Windows-only behavior is adapter code with manual checklists — never claim as verified.
2. **Gates:** G1 build `-j4` zero new warnings; G2 ctest green; G3 zig type-check of Windows sources (stays "pending" without zig — record honestly); G4 `check_hygiene.sh`; G5 config_v0 backward-compat; plus `check_no_network.sh`. Full gate set after every item; record before committing.
3. **Tests first** when touching portable logic (doctest, hermetic via `tests/V0ConfigFixture.h`).
4. **Offline vendor recipes** as documented (fetch_deps tarballs, whisper patch, ONNX prebuilt-never-fetched).
5. **Never invent** model URLs, SHA-256 values, vendor prices or API shapes; record contract sources and dates.
6. **Secrets** only via the environment; redacted from every stored log line.
7. **Config schema additive-only**; unknown keys preserved on save.

---

## 7. PR and CI workflow

1. **Branch:** implement on `linux/ubuntu-24.04-prod` branched from `linux/ubuntu-24.04` (spec Step 0). Land per-lane branches into `-prod` (L0 first), keep the ubuntu port PR (`linux/ubuntu-24.04` → `main`) as the integration surface.
2. **Commits:** conventional style (`fix(linux): ...`, `docs(ubuntu): ...`, `ci(linux): ...`); message names the audit/spec ID it closes (e.g. `fix(linux): reap children in LinuxProcess::Run (P0-2, audit C1)`).
3. **Per-commit gates:** the full set in Section 6, run before pushing; PROGRESS row added in the same commit.
4. **New CI jobs** (owned by LD): ThreadSanitizer leg (required for P1-5 merge); `vad-selftest` registration + ONNX in the full leg (P1-15/UP-N8); keep `check_no_network.sh` green after every allowlist change, with the justification comment the gate's pattern expects.
5. **Gate G-W:** the Windows configure/build must be proven after P0-5 (sink interface change) and P1-16/UP-B2; without zig/Windows in CI it stays "pending" in the ledger with an explicit note — never marked passed without evidence.
6. **Evidence:** every "verified" claim links a committed artifact under `docs/agent-ops/<date>-<topic>/` (logs, harness outputs, screenshots without transcript text).

---

## 8. Risks and what would change this plan

Spec Section 8 risks stand. Added by verification:

| Risk | Early signal | Response |
|---|---|---|
| UP-B1 triage turns into a store refactor | Allowlist extension reviewed as "legitimizing a bypass" | Route all stores through one allowlisted atomic-writer; budget shifts S → M, still in L0 |
| P1-5 fix (atomics/COW) destabilizes the pipeline | TSan finds more races than the reload block | Freeze other LA items; the engine-event queue is the fallback design |
| Modifier synthesis (P1-1) regresses single-key behavior | H-1 harness flakes on plain holds | Ship synthesis behind a config flag until 100/100 cycles pass |
| Orphan-test wiring (D-9) floods the build with failures | >20 of 32 files fail to compile against current sources | Wire in only subjects that are compiled today; delete the rest with a recorded list |
| Merge with `main` introduces semantic conflicts despite empty file overlap | Windows CI/UX regressions after reconcile | G-W run + `MANUAL_TEST_WINDOWS.md` checklist before further Linux work |

---

## Appendix: verification method and confidence

Five parallel read-only agents at `cb0389e` (2026-11-29): P0 items, P1 OS-layer, P1 runtime/CI, P2 surface readiness, baseline build + rules digest. All 25 audit-derived claims (7 P0 + 18 P1) were re-derived from source with line anchors and **all held**; two were found to understate the defect (P0-4, P0-5) and five needed corrections (Section 1.4). Confidence is high for static claims; runtime magnitude claims (auto-repeat storm shape, Wayland restore race timing) are code-derived and must be confirmed by harness H-1 and T-rows on a real desktop — that is what the T-matrix honesty rule (P1-17) is for. One verification pass produced a false positive (".github absent") that was corrected by direct `git ls-files` evidence; CI file contents cited in this plan come from the actual files at HEAD. The baseline build ran on Debian trixie with a local sysroot — re-run the `-j4` build, the daemon smoke, and `check_hygiene.sh --self-test` on a real Ubuntu 24.04 box; the privacy-gate failure is source-level and needs no re-run.
