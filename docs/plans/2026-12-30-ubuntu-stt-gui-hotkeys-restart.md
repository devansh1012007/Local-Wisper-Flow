# Plan: Ubuntu Cloud STT Parity, Linux TUI Hotkey Switcher & Daemon Restart

- **Date:** 2026-12-30
- **Tier:** L (multi-module Linux CLI, daemon lifecycle, TUI, and tray; `src/core` untouched)
- **Base Commit:** `b9b022d` (`origin/main`)
- **Status:** Draft — awaiting explicit `APPROVED`

---

## 1. Motivation & Locked Scope Decisions

Locked via Phase 2 planning discussion:
1. **Cloud STT Providers (Ubuntu/CLI Parity):** Full Ubuntu/CLI parity for the existing 3 Windows cloud providers (`gnani`, `elevenlabs`, `muse`). No new providers (Groq/OpenAI/Deepgram) in this pass.
2. **API Key Storage:** Environment variables only (`GNANI_API_KEY`, `ELEVENLABS_API_KEY`, `META_MODEL_API_KEY`), matching Windows and `AGENTS.md`. `src/core/ApiKeyStore` stays unwired.
3. **UI Surfaces:** Linux TUI (`SettingsMenuModel` + `TuiApp`) and `LinuxTray` only. Windows Dear ImGui / `WindowsTray` and unhosted `gui/` draft are out of scope.
4. **Core Stability:** Zero changes to `src/core/*`. All three providers, their schema keys (`stt_provider`, `stt_consent_accepted`, `stt_language`, `stt_timeout_ms`, `stt_max_clips`, `stt_cloud_dictionary_off`), and all five hotkey keys (`hotkey_ptt`, `hotkey_handsfree`, `hotkey_cancel`, `hotkey_command`, `hotkey_paste_last`) already exist in `src/core/SettingsStore.cpp` and `src/core/ConsentGate.cpp`.

---

## 2. Architecture & Design (with Rejected Alternatives)

### Workstream A — Ubuntu/CLI Multi-Provider Cloud STT Parity
**Current gaps on `main`:**
- `src/cli/Mains.cpp:638-649` (`SttTestMain`): stubs `SttTestGate::CloudConfigured` with `"the cloud STT stack is not available in this build (Linux routes local only...)"` even when `LWF_HAVE_CURL` is enabled.
- `src/main.cpp:1599-1644`: Linux daemon constructs `GnaniProvider`, `ElevenLabsProvider`, and `MuseProvider` directly over raw `CurlHttpClient` without `RetryingTransport` (Windows wraps `WindowsHttpClient` in `RetryingTransport` with `stt_timeout_ms * (stt_max_clips + 1)` total deadline and `250 ms` backoff at `src/main.cpp:428-431`).
- `src/main.cpp:2531-2542`: `local-wisper-flow stt` only accepts `test`; no `stt list`, `stt set`, or `stt status` subcommands.
- `src/cli/SetupFlow.{h,cpp}`: zero cloud STT provider/consent/env-var onboarding step.

**Design:**
1. **Shared Linux Cloud Provider Factory (`src/stt/cloud/LinuxCloudFactory.{h,cpp}`):**
   - Pure helper behind `#ifdef LWF_HAVE_CURL` that wraps `CurlHttpClient` in `RetryingTransport` (matching Windows parameters: deadline `stt_timeout_ms * (stt_max_clips + 1)`, initial backoff `250 ms`) and constructs `GnaniProvider`, `ElevenLabsProvider`, or `MuseProvider` from `ConfigManager` + env var + dictionary keyterms.
   - Reused by both `src/main.cpp` (Linux daemon) and `SttTestMain()` (`src/cli/Mains.cpp`), eliminating drift.
   - When `LWF_HAVE_CURL` is absent (light build), `SttTestMain()` degrades honestly with the real libcurl rebuild message (`libcurl4-openssl-dev`), never the stale "Linux routes local only" string.
2. **CLI Subcommands (`src/cli/SttCommand.{h,cpp}` + `src/cli/Mains.cpp` + `src/main.cpp`):**
   - Pure, headless-testable command layer in `src/cli/SttCommand.{h,cpp}` (matching `LibraryCommand` pattern):
     - `local-wisper-flow stt list` — lists `local` plus `KnownCloudProviders()` (`gnani`, `elevenlabs`, `muse`), showing active marker, required env var name, whether the env var is currently set (never printing key values), and consent status.
     - `local-wisper-flow stt set <provider> [--accept-consent]` — validates provider against `local` / `KnownCloudProviders()`, persists `stt_provider` (and `stt_consent_accepted=true` if `--accept-consent` is passed, or prompts interactively when on a TTY and switching to a cloud provider without consent; refuses non-interactively without `--accept-consent` with a clear exit-1 message), and reminds the user that provider changes take effect after restarting the daemon (or `local-wisper-flow restart`).
     - `local-wisper-flow stt test` — runs `RunProviderConnectivityTest()` through `LinuxCloudFactory` (0.1 s silence clip, real HTTP check) when `LWF_HAVE_CURL` is set.
3. **Guided `setup` Cloud STT Step (`src/cli/SetupFlow.{h,cpp}`):**
   - Add an optional skippable step in `SetupFlow` to choose speech engine (`local`, `gnani`, `elevenlabs`, `muse`, or keep current), explicitly request cloud audio-upload consent (naming the exact host from provider contracts), and check whether the corresponding env var is set (showing the exact `export ELEVENLABS_API_KEY=...` hint if unset). Pure menu/parsing helpers unit-tested in `tests/test_setup_flow.cpp`.
4. **TUI Provider Picker (`SettingsMenuModel`):**
   - Upgrade `stt_provider` row in `SettingsMenuModel` from a raw free-text string editor to a `Picker` (reusing the existing `Page::Picker` infrastructure used by `mic_device`) listing `local`, `gnani`, `elevenlabs`, `muse` with env-var readiness hints.

*Rejected alternative:* Adding a custom generic HTTP provider or wiring `ApiKeyStore` — explicitly out of scope per user decision; keeps `scripts/check_no_network.sh` and `scripts/check_hygiene.sh` allowlists intact without widening secret-handling attack surface.

---

### Workstream B — Easy Linux TUI Hotkey & Other Key Switching
**Current gaps on `main`:**
- `SettingsMenuModel` exposes all 5 hotkey keys (`hotkey_ptt`, `hotkey_handsfree`, `hotkey_cancel`, `hotkey_command`, `hotkey_paste_last`) with press-to-capture (`Page::HotkeyCapture`), but:
  1. It still carries the redundant Issue #81 `"Capture Hotkey"` action row that only targets `hotkey_ptt` via daemon X11 learn mode, creating two competing capture workflows.
  2. There is no quick **Preset Picker** (e.g. `Right Alt`, `Caps Lock`, `Ctrl+Space`, `Ctrl+Shift+Space`, `Super+Space`, `Escape`, `F9`) for users who don't want to type chords or are on Wayland/headless terminals where raw capture isn't available.
  3. There is no one-key **Clear / Unbind** (`c` / `Delete`) or **Reset to Default** (`x` / `Backspace` in capture/picker) for any of the 5 hotkey rows.
  4. Conflict detection exists only during capture, not proactively displayed on the `Items` list when two roles share a binding.

**Design (`src/ui/tui/SettingsMenuModel.{h,cpp}` + `src/ui/tui/TuiApp.{h,cpp}`):**
1. **Unified Key-Switching UX for All 5 Hotkey Roles:**
   - Every one of the 5 hotkey rows (`hotkey_ptt`, `hotkey_handsfree`, `hotkey_cancel`, `hotkey_command`, `hotkey_paste_last`) opens an enhanced, consistent workflow:
     - Press `Enter` on any hotkey row → opens `Page::HotkeyCapture` (when capture is available) OR `Page::Picker` (curated role-appropriate presets + "Type custom chord..." + "Clear binding" + "Reset to default").
     - Inside `Page::HotkeyCapture`: add key bindings to switch to **Presets (`p`)**, **Type manually (`t`)**, **Clear binding (`c`)**, or **Reset to default (`d`)**, in addition to press-to-capture and `Esc` to cancel.
   - Keep Issue #81's daemon X11 learn-mode row intact *only* as a clearly labeled fallback (`"Capture PTT via Daemon (X11)"`) so existing `--trigger learn-hotkey` and Issue #81 tests remain 100% green without breaking contracts.
2. **Inline Conflict Indicator:**
   - In `SettingsMenuModel::CurrentItems()`, annotate any hotkey row whose non-empty binding collides with another hotkey role so conflicts are immediately visible before saving.
3. **Key-Bar Discoverability (`TuiApp.cpp`):**
   - Update the bottom key bar and help overlay to show the hotkey actions (`Enter:Change  p:Presets  c:Clear  d:Default  F2:Save  F5:Restart`).

*Rejected alternative:* Removing Issue #81's `"Capture Hotkey"` daemon learn row outright — would break existing unit tests and X11-only remote-terminal workflows where the TUI terminal cannot read X11 grabs directly. Keeping it clearly labeled preserves backward compatibility.

---

### Workstream C — Clean Application / Daemon Restart (LinuxTray, TUI & CLI)
**Current gaps on `main`:**
- `packaging/localwisperflow.service:34` has `Restart=on-failure`, so exiting cleanly with `0` leaves a systemd-managed daemon stopped.
- No `LinuxTrayAction::Restart`, no `TriggerSocket` `restart` command, no CLI `local-wisper-flow restart` subcommand, and no TUI **Restart Daemon** button/action.
- `RunDaemon()` holds `SingleInstance` (`flock` on `$XDG_RUNTIME_DIR/localwisperflow-daemon.lock`) until function exit; re-execing before releasing the lock and stopping `engine` / `audio` / `hotkey` / `tray` / `trigger_server` would race or deadlock.

**Design:**
1. **Pure Restart Strategy Helper (`src/os/LinuxRestart.{h,cpp}`):**
   - Pure, headless-testable helper:
     - `ResolveRestartExecutable(readlink_target)`: strips trailing `" (deleted)"` suffix (reusing `HasDeletedSuffix` contract) so an upgraded binary restarts into the new on-disk binary.
     - `IsSystemdManaged(invocation_id_env)`: returns `true` when `INVOCATION_ID` is non-empty (standard systemd unit environment contract).
     - `BuildDaemonRestartArgv(exe_path, original_argv)`: builds safe `execv` argv preserving `--daemon` (never passing interactive flags).
     - `RequestDaemonRestart(send_trigger_fn, systemctl_active_fn, systemctl_restart_fn)`: unified client-side restart routine used by both `TuiApp` and CLI `local-wisper-flow restart`:
       1. If systemd user service `localwisperflow.service` is active → run `systemctl --user restart localwisperflow.service`.
       2. Otherwise → send additive `TriggerSocket` `Command::Restart` (`"restart\n"`) to the running standalone daemon.
       3. If neither is running → report honestly that no running daemon was found (and suggest `local-wisper-flow --daemon` or `autostart enable`).
2. **Additive TriggerSocket Command (`src/cli/TriggerSocket.{h,cpp}`):**
   - Append `Command::Restart` (`"restart"`) to `lwf::cli::trigger::Command` (purely additive text wire protocol; older daemons reply `"err: unknown command"` safely).
   - Expose in `--trigger restart` and top-level CLI `local-wisper-flow restart`.
3. **LinuxTray Menu Item (`src/os/LinuxTray.{h,cpp}`):**
   - Add `kMenuIdRestart` and `LinuxTrayAction::Restart` (`"Restart Daemon"`) positioned directly above `"Quit"` in the StatusNotifierItem menu model.
4. **Daemon Teardown & Relaunch (`src/main.cpp`):**
   - Add `bool restart_requested = false;` in `RunDaemon()`.
   - Both `Command::Restart` and `LinuxTrayAction::Restart` log the request, set `restart_requested = true; g_quit_requested = 1;`.
   - Scope `SingleInstance` as `std::unique_ptr<SingleInstance>` so after full ordered teardown (`engine.Stop()`, `tone_player->Shutdown()`, `audio_ref.Stop()`, `hotkey->Stop()`, `tray.Stop()`, `trigger_server.Stop()`):
     - If `restart_requested`:
       - If `IsSystemdManaged(std::getenv("INVOCATION_ID"))`: release `single_instance`, log `"restarting via systemd (exit 75)"`, and return non-zero exit code `75` (`EX_TEMPFAIL`) so `Restart=on-failure` cleanly restarts the unit without spawning a detached child inside the cgroup!
       - Else (standalone daemon): release `single_instance`, resolve executable via `ResolveRestartExecutable`, and call `::execv(exe.c_str(), argv.data())` (logging an error and returning `1` if `execv` fails).
5. **TUI Restart Button/Action (`SettingsMenuModel` + `TuiApp`):**
   - Add an explicit `"Restart Daemon"` action in `TuiApp` (hotkey `F5` / `R` on main screen, plus a top-level action row / banner hint when restart-only settings like `stt_provider` were saved).
   - **Unsaved-changes guard:** If `model_.dirty()` is true when Restart is pressed, prompt the user to **Save & Restart (`s`)**, **Discard & Restart (`d`)**, or **Cancel (`Esc`)** so unsaved edits are never silently lost or left unapplied.

*Rejected alternative:* Calling `systemctl --user restart` from inside the daemon process itself — systemd sends `SIGTERM` to the daemon's own cgroup while the child `systemctl` waits, risking partial teardown or self-cancellation. Exiting with `75` under `Restart=on-failure` lets systemd manage the restart cleanly after complete teardown, while client-side callers (TUI / CLI) invoke `systemctl --user restart` directly when the unit is active.

---

## 3. Execution Waves & Disjoint Write-Sets (for `wave-orchestrator`)

| Wave | Stream | Owns (Disjoint Write-Set) | Tests Added / Updated |
| :--- | :--- | :--- | :--- |
| **Wave 1** | **W1-A: Cloud STT Factory & CLI** | `src/stt/cloud/LinuxCloudFactory.{h,cpp}`, `src/cli/SttCommand.{h,cpp}`, `src/cli/SetupFlow.{h,cpp}`, `src/cli/Mains.cpp`, `CMakeLists.txt` (new `.cpp` entries only via W1-A or integrated cleanly) | `tests/test_stt_command.cpp`, `tests/test_setup_flow.cpp`, `tests/test_stt_test.cpp` |
| **Wave 1** | **W1-B: Restart Primitives & Tray** | `src/os/LinuxRestart.{h,cpp}`, `src/cli/TriggerSocket.{h,cpp}`, `src/os/LinuxTray.{h,cpp}` | `tests/test_linux_restart.cpp`, `tests/test_trigger_socket.cpp`, `tests/test_linux_tray.cpp` |
| **Wave 1** | **W1-C: TUI Hotkeys, Provider Picker & Restart Model** | `src/ui/tui/SettingsMenuModel.{h,cpp}`, `src/ui/tui/TuiApp.{h,cpp}` | `tests/test_tui_model.cpp` |
| **Wave 2** | **W2-Integration: Daemon Wiring, CLI Dispatch & CMake** | `src/main.cpp`, `CMakeLists.txt` (wiring W1-A/W1-B/W1-C into `local-wisper-flow` and `lwf_tests`) | Full `ctest` suite + static gates |
| **Wave 3** | **W3-Review & Improvement Pass** | Independent read-only `opencode-code-review` + test review → targeted fixes → full verification | Re-run full suite + hygiene/network/license scripts |

*(Note: Keeping `CMakeLists.txt` and `src/main.cpp` in Wave 2 guarantees 100% disjoint file ownership across all 3 parallel Wave 1 worktrees, or each Wave 1 branch can include only its own new files and integrate cleanly in Wave 2.)*

---

## 4. Invariants, Risks & Verification Matrix

- **Invariants:**
  - `src/core/*` remains unmodified.
  - Zero API keys logged, printed, or written to `config.json` (env-var-only contract; `scripts/check_hygiene.sh` and `tests/secrets_redaction_test.cpp` pass).
  - `scripts/check_no_network.sh` passes (no new network calls outside `CurlHttpClient` / `src/stt/cloud/`).
  - Light builds (`-DLWF_BUILD_FULL=OFF`, without `libcurl` or `libdbus-1`) and full/curl builds both compile cleanly with zero warnings.
  - Existing `TriggerSocket` wire protocol remains strictly additive; existing Issue #81 `learn-hotkey` and Issue #85 `HotkeyCapture` tests remain green.
- **Verification Matrix:**
  1. `cmake -S . -B build-test -G Ninja -DLWF_BUILD_TESTS=ON` (with `LWF_HAVE_CURL` enabled) + `cmake --build build-test -j2` + `ctest --test-dir build-test --output-on-failure`.
  2. Light/no-curl build check (`-DLWF_USE_CURL=OFF` or equivalent configure check if exposed, plus verifying `#ifndef LWF_HAVE_CURL` branches).
  3. Static gates: `bash scripts/check_hygiene.sh`, `bash scripts/check_no_network.sh`, `bash scripts/check_licenses.sh`.
  4. Behavioral CLI smoke tests: `local-wisper-flow --help`, `local-wisper-flow stt list`, `local-wisper-flow stt set elevenlabs` (refusal without consent vs `--accept-consent`), `local-wisper-flow stt test` (gate checks), `local-wisper-flow --trigger restart` (honest response when no daemon is running), `local-wisper-flow restart`.
