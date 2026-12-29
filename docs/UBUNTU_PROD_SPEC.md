# Local WisperFlow: Ubuntu 24.04 Production and Polish Spec

| Field | Value |
|---|---|
| Repository | github.com/devansh1012007/Local-Wisper-Flow |
| Branch | `linux/ubuntu-24.04` |
| Head audited | `cb0389e` (docs(progress): record artifact-purge history rewrite) |
| Date | 2026-11-29 |
| Inputs | Repository at head, `docs/UBUNTU_*.md`, `AGENTS.md`, the Ubuntu critical audit (PDF), live code re-verification |
| Method | Desk discovery (ux-discover), jobs-to-be-done, requirements, phased remediation |
| Status | Draft for owner review. Personas and job scores are hypotheses until validated (Section 1.2). |

---

## 0. Read this first

1. **The audit is against a commit that is not on this branch.** The audit cites `7906aff`, which does not exist in this clone. The branch head is `cb0389e`. I re-checked the audit's claims against the current code (Appendix A). The two critical defects (C1 SIGCHLD, C2 X11 auto-repeat) and the high-severity crash-marker defect (H3) still reproduce. Work from this spec, not the PDF's commit references.

2. **There is a product-level defect the audit did not name: the default build cannot dictate.** `LWF_BUILD_FULL` defaults to `OFF` (`CMakeLists.txt:16`). A default build contains no Whisper, no audio capture, and no speech engine. The daemon still logs `daemon ready: hold the hotkey and speak` (`src/main.cpp:1019`), and the desktop notification says `ready - press the hotkey and speak` (`src/main.cpp:1017`). A user who follows the README build path gets a process that looks healthy and transcribes nothing. The light-build notice exists only as a log warning (`src/main.cpp:904`). This is the first thing to fix, because it breaks trust before any hotkey bug is reached.

3. **The TUI is the wrong center of gravity for the product.** The thing users rely on is the background daemon: install, first dictation, autostart, and recovery after a failure. The ncurses settings menu is an administration tool. Polishing the TUI will not make the product feel finished. The setup flow, autostart, `doctor`, and honest status messages will.

4. **The Wayland hotkey design requires the user to join the `input` group.** That gives any process of the user read access to every keystroke on the machine (`docs/UBUNTU_DEPS.md`, Session behavior). The design is documented honestly, but it is the largest security and UX cost in the port. The desktop portal (`org.freedesktop.portal.GlobalShortcuts`) and a desktop custom-shortcut fallback avoid it. This is the single highest-leverage design change in the spec. Its availability on Ubuntu 24.04's default desktop must be verified (Section 5, D-2).

5. **Success cannot be measured with telemetry, and it should not be.** The README promises "no telemetry" and "offline by default", and the privacy gate enforces it. Success metrics must be local, user-initiated, and redacted (Section 1.6).

---

## 1. Discovery (ux-discover)

### 1.1 Problem brief

- **Problem:** Ubuntu users who want local, private voice dictation have no working product. The branch has a daemon and a TUI, but the core flow (hold a key, speak, text appears in the focused app) fails on both X11 and Wayland, and the failures are silent.
- **Affected users:** Ubuntu 24.04 desktop users who value privacy or offline use, and who write a lot (developers, writers, researchers, students).
- **Current alternatives:** Typing; cloud dictation services (privacy cost); open-source X11 tools such as nerd-dictation (verify current status before relying on it); Talon (verify platform support). The branch has not been compared against these yet.
- **Why current options fail the target user:** For this product, the alternatives are not the main problem. The branch's own defects make it unusable as a daily tool.
- **Scope:** Improvement of an existing port (not a new product). The Windows app is out of scope.

### 1.2 Evidence base and confidence

No user interviews exist in the repository. The inputs are the code, the docs, and the audit. Every persona, job, and score below is a hypothesis.

| Claim | Basis | Confidence |
|---|---|---|
| Core dictation flow is broken on both display servers | Audit C1 and C2, re-checked in code (Appendix A) | High (code); medium (runtime magnitude, not run on a real desktop) |
| Default build cannot transcribe | `CMakeLists.txt:16`, `src/main.cpp:904` | High |
| Users will drop the app if the first run is opaque | General onboarding evidence; no data for this app | Low (assumption) |
| Daily users value hands-off operation over the TUI | Product logic from the daemon design; not observed | Low (assumption) |
| Wayland users will accept a portal-based shortcut over an input-group setup | Security argument; not tested | Medium (assumption) |

**Validation plan (required before Phase P2 commitments):** five 30-minute sessions with Ubuntu 24.04 users matching P1 and P2 (script in Appendix B). Treat a result as confirmed only if at least three of five users show the same behavior.

### 1.3 Personas (hypotheses)

**P1: Daily dictator (primary).** An Ubuntu developer or writer who dictates dozens of times a day into terminals, editors, chat, and browsers. Cares about reliability and speed, and wants the tool to disappear. Likely on X11 or GNOME on Wayland. Will abandon the tool after the first lost sentence.
- Goals: text lands where the cursor is, within a second or two of releasing the key; never loses a dictation.
- Frustrations: a key that does nothing, text that goes to the wrong window, a daemon that dies overnight without notice.
- Context: short bursts of use, interrupted work, expects muscle memory.

**P2: Privacy-first installer (secondary).** Chose the app because nothing leaves the machine. Reads the privacy story and checks it. Installs once and then uses the tool for sensitive material (client notes, health or legal text).
- Goals: confidence that audio and text stay local; a clear, honest statement of what is stored and where.
- Frustrations: unexplained network activity, an input-group requirement that looks like a keylogger, transcripts readable by other users.
- Context: a single careful setup session, then periodic use.

**P3: Tinkerer and maintainer (tertiary).** Adjusts hotkeys, models, cleanup, and dictionary. Uses the TUI. Also the person who reads logs when something breaks.
- Goals: predictable config, honest reload behavior, usable diagnostics.
- Frustrations: settings that claim to apply and do not; errors without a next step.

### 1.4 Jobs to be done

Format: *When [situation], I want to [motivation], so I can [outcome].* Scores are estimates on a 1-10 scale. Opportunity score uses the skill's formula: Importance + (Importance - Satisfaction). Satisfaction is current, based on the audit.

| ID | Job statement | Importance | Satisfaction | Opportunity |
|---|---|---|---|---|
| J1 (primary) | When I am mid-sentence in any app and want to write without typing, I want to hold one key and speak, so I can get the text into the focused field without breaking my flow. | 10 | 2 | 18 |
| J2 | When I install this for the first time, I want to reach a working dictation without reading a manual, so I can trust it with real work. | 9 | 3 | 15 |
| J3 | When a dictation fails for any reason, I want to know what happened and what to do next, so I can recover without losing my words. | 8 | 2 | 14 |
| J4 | When I am worried about where my data goes, I want evidence that nothing leaves the machine, so I can use it for confidential material. | 9 | 6 | 12 |
| J5 | When I change a setting, I want to know whether it applied now or needs a restart, so I do not have to guess. | 6 | 3 | 9 |

**Functional, emotional, and social jobs for J1:**
- Functional: capture speech while the key is held, transcribe locally, insert text into the focused field, release the focus unchanged.
- Emotional: feel in control; never feel anxious that words are lost or sent to the wrong place.
- Social: be seen as someone whose tools just work. This matters less than the other two for a personal tool, but it is the reason P1 will recommend it to others.

**Competing solutions (to verify before relying on them):**

| Solution | Strengths | Weaknesses | Switching cost |
|---|---|---|---|
| Typing | Zero setup, always correct | Slow, interrupts flow | None |
| Cloud dictation services | Accuracy, convenience | Audio leaves the machine (P2 blocker) | Low |
| nerd-dictation (X11) | Simple, scriptable | Toggle-based, X11 only (verify) | Medium |
| Talon | Powerful, hands-free | Steep learning curve, not dictation-first | High |

### 1.5 Journeys: current state versus desired state

| Stage | Current state (evidence) | Desired state |
|---|---|---|
| Install | Build from source. Default build cannot transcribe. ONNX Runtime and VAD are manual or optional (`docs/UBUNTU_DEPS.md`). | One `.deb` (or equivalent) with a clear dependency check. Speech engine included. |
| First run | No guided setup on Linux. The onboarding wizard is Windows-only (`src/ui/MainWindow.cpp:208`, ImGui). The model must be placed by hand. | `local-wisper-flow setup`: checks the session, chooses a hotkey, downloads a verified model with consent, runs a microphone test, offers autostart. Under 10 minutes. |
| Configure hotkey | Chord hotkeys do not fire on X11 (audit H1). Escape is grabbed system-wide (audit H2). Wayland needs `input` group (audit H7). | Hotkey chosen in setup, works in the focused app, Escape untouched when idle, Wayland uses a portal or a shortcut with no input-group requirement. |
| First dictation | Hold key, text may appear, or the transcript may be discarded silently (audit H4). Ready message shows even when nothing can transcribe (L3). | First dictation succeeds, with a visible toast at start and end, and text lands in the focused field. |
| Daily use | Daemon must be started by hand. No autostart. A 7-byte crash-report bug hides failures (audit H3). Hold-to-talk truncated by key auto-repeat on X11 (audit C2). | Daemon starts at login, dictations complete, failures are announced with a next step. |
| Failure | Silent loss of transcripts. Lost X server kills the daemon with no log (audit H6). 100% CPU spin when a keyboard is unplugged (audit H8). | Every dictation ends as text delivered, text saved to history or clipboard, or a stated reason. `doctor` explains the cause. The daemon survives an X restart. |
| Change settings | TUI shows "saved; daemon reloaded" even when the hotkey did not change (audit M1). | Each setting is labeled "applies now" or "restart required", and the status line says which happened. |
| Get help | Read logs under `~/.local/share/LocalWisperFlow/logs`. No `doctor` command. | `local-wisper-flow doctor` reports each dependency and prints the exact fix command. |

### 1.6 Success metrics (local, privacy-respecting)

No telemetry. Metrics come from local counters, a timed pilot, and an explicit, user-initiated report.

| Metric | Definition | Target | How measured |
|---|---|---|---|
| Time to first dictation | Minutes from install to first successful injected transcript, on a clean machine | Under 10 min | Timed in each pilot session |
| Delivery rate | Dictations ending as delivered text, out of dictations with audio of at least 1 s | At least 98% | Local counter shown in `status` and `report` |
| Silent loss count | Dictations that end with no delivery and no visible message | 0 | Log audit in pilot; automated check (Section 6) |
| Hotkey reliability | Hold and release cycles without spurious start, stop, or hands-free toggle | 100 of 100 | Scripted X11 run (Section 6) |
| Daemon stability | Days of dogfood use without an unexpected exit | 14 consecutive days | Crash marker and log review |
| Idle resource use | CPU and memory with no dictation in progress | Under 1% CPU; memory measured, then budgeted | `top`, scripted sampling |
| Latency | Key release to text visible, 5-second utterance, base.en model | p50 under 2 s (hypothesis; measure first) | Timestamps in the log |
| Privacy evidence | Network sockets opened outside explicit model download | 0 | `strace -e network` during a dictation session |

**Report command (FR-14):** `local-wisper-flow report` writes a redacted summary (counters, versions, capability set, last 100 log lines with transcripts removed) to a file the user chooses. Nothing is sent anywhere.

### 1.7 Design principles

1. **Invisible when working, explicit when failing.** Success needs no feedback beyond a single start and end cue. Every failure gets a message with a next step.
2. **No silent loss.** A dictation ends as delivered text, as saved text (history or clipboard), or as a stated reason. Never as nothing.
3. **Least privilege by default.** No root, no `input` group, no keystroke logging. Any broader capability is opt-in and labeled as such in the UI.
4. **Honest state.** The app never says "ready" or "saved" unless that is true. A light build says so.
5. **Set up once, then forget it.** Autostart, verified model, and a working hotkey are established during setup, not maintained by the user.

### 1.8 Assumptions and risks

| ID | Assumption or risk | Impact if wrong | Validation |
|---|---|---|---|
| A1 | Ubuntu 24.04 users are mostly on GNOME (X11 or Wayland) | Wayland work is wasted on a different desktop | Pilot recruitment question; check GNOME share in the first three sessions |
| A2 | Users accept a model download on first run if it is verified and consented | Users must place models by hand, lowering conversion | Pilot observation |
| A3 | The GlobalShortcuts portal exists and works on Ubuntu 24.04's default desktop | Wayland fallback to a toggle shortcut, losing hold-to-talk | Test on a real 24.04 GNOME Wayland session (open question Q-2) |
| A4 | Wayland text injection via clipboard plus "press Ctrl+V" is acceptable | Wayland users reject the product | Pilot; the honest alternative is a privileged injector, which conflicts with least privilege |
| R1 | Key auto-repeat fixes change the hold semantics users expect | Confusion in hold-to-talk behavior | Explicit release-filter tests and pilot |
| R2 | Packaging a speech engine (whisper, ONNX) raises package size and build time | Slow releases; large downloads | Measure during P2 |
| R3 | Maintenance load of a TUI plus a daemon plus packaging exceeds one developer's capacity | Quality drops across the board | Scope limits in Section 5 |

### 1.9 Design direction: scope decision

The repository's decision D1 says "no GUI windows" (`docs/UBUNTU_DECISIONS.md`). This spec keeps that decision for the daily path and reconsiders it only for setup.

| Option | Description | Pros | Cons | Recommendation |
|---|---|---|---|---|
| A | CLI `setup` and `doctor`, plus the existing TUI for settings, plus notifications | No new toolkit; matches D1; fastest to ship | Setup feels like a terminal task | **Recommended for MVP** |
| B | A small GTK setup window (only for setup) | Friendlier first run | New dependency and toolkit; a second UI to maintain | Revisit after validation if A fails in pilot |
| C | Full GUI port of the Windows settings window | Feature parity | Large scope; contradicts plan; not justified by evidence | Reject for now |

---

## 2. Requirements

### 2.1 Functional requirements

Each requirement has acceptance criteria. "Verified" means an automated test or a logged pilot run; "observed" means a human recorded it with date and environment.

**FR-01 Installable package.** A `.deb` for Ubuntu 24.04 (amd64) installs the binary, the libraries it needs, a desktop entry, and a user systemd unit. It does not run any command as root after install beyond placing files, with one exception added by issue #78 (2026-12-28): when a previously configured version is configured again (an upgrade or a reinstall), the postinst runs `systemctl` as root towards the user managers that are already running and asks each of them to try-restart the unit for every user whose runtime dir (`/run/user/<uid>`) holds the daemon lock and the sockets of a live session. The request is best-effort - it never fails the install - and a fresh install runs nothing.
- AC: `sudo apt install ./local-wisper-flow_<ver>_amd64.deb` succeeds on a clean 24.04 VM; `local-wisper-flow --version` prints the version; `apt remove` leaves user data in place and removes system files.

**FR-02 Guided first-run setup.** `local-wisper-flow setup` walks the user through: session detection, hotkey selection, speech model choice and download, microphone test, and autostart. Every step is skippable and resumable.
- AC: On a clean profile, setup finishes in under 10 minutes on a broadband connection (measured in pilot); re-running setup is idempotent; each skipped step leaves a visible "not configured" status.

**FR-03 Model download with consent and verification.** Models are fetched only during setup or an explicit `local-wisper-flow model install`. Each download is checked against a SHA-256 value from `models.json`. Entries without a verified hash are shown with a warning and are not installed by default.
- AC: A download with a wrong hash is rejected and the file is deleted; no network traffic occurs outside the explicit command (verified by `strace`); the privacy gate (`scripts/check_no_network.sh`) allowlists the Linux downloader with a reviewed justification.

**FR-04 Autostart.** `local-wisper-flow autostart enable|disable|status` manages a systemd user unit. Enabling does not require root.
- AC: After enable and a re-login, the daemon runs (verified on a 24.04 VM); `disable` stops and removes the unit; `status` reports the real state.

**FR-05 Hotkey backends with honest fallback.** Order of preference:
1. X11: `XGrabKey` (unprivileged), chords and single keys, hold-to-talk.
2. Wayland with GlobalShortcuts portal (if available): hold-to-talk if the portal provides press and release, otherwise toggle.
3. Wayland fallback: a desktop custom shortcut that runs `local-wisper-flow --trigger` over a Unix socket in `$XDG_RUNTIME_DIR`. Toggle semantics only, documented as such.
4. evdev: advanced, opt-in, requires `input` group, shown with a warning in setup and `doctor`.
- AC: `doctor` names which backend is active and why; a hotkey that cannot be grabbed produces a notification with the cause.

**FR-06 Dictation semantics.** Hold-to-talk starts capture on press and ends on release. Key auto-repeat never ends a hold or starts a hands-free toggle. Cancel works while a dictation is active.
- AC: Automated X11 test holds a key for 3 s and records exactly one start and one stop event (verified with the harness in Section 6). Hands-free toggles only on a deliberate double-tap.

**FR-07 Chord hotkeys work on X11.** Chords such as Ctrl+D fire when the modifier and key are pressed.
- AC: Automated XTest test fires `Ctrl+D` binding; a bare `D` does not.

**FR-08 Escape is not stolen when idle.** The cancel key is grabbed only while a dictation is active, or never if the user chooses a different cancel key.
- AC: With the daemon idle, `Escape` reaches the focused application (verified with `xev` in an X11 session, recorded in the test matrix).

**FR-09 Focus safety.** Before injecting text, the daemon checks the focused window. It refuses to inject and notifies the user when the focused window belongs to a process running as root, or when the window is a terminal running a privileged command (best effort, documented as best effort).
- AC: Unit test with a fake focused-window resolver; manual check that a `sudo` prompt blocks injection with a visible message.

**FR-10 No silent loss.** Every completed dictation ends in exactly one of: text delivered, text saved to history (when history is enabled) or clipboard, or a notification with the reason. The transcript is kept in history on injection failure when history is enabled.
- AC: Automated test forces an injector failure and asserts the transcript appears in the history file and a notification is raised.

**FR-11 Clipboard safety.** When the daemon restores a previous clipboard, it does so only if the clipboard still holds the injected text. On Wayland, restore is deferred until after the paste window, or it is skipped and the notification says so.
- AC: Unit test with a fake clipboard that changes between inject and restore; the user's new copy survives.

**FR-12 Honest status.** The daemon reports readiness only when the hotkey backend, microphone, and speech engine are all available. Otherwise it reports the first missing piece.
- AC: On a light build, the notification says "No speech engine in this build" and `status` shows the same. The log line `daemon ready` is removed for this case.

**FR-13 Diagnostics.** `local-wisper-flow doctor` checks: session type, X11 and Wayland availability, `input` group membership (for evdev only), microphone, speech model presence and hash, ONNX and VAD presence, clipboard tools, notification daemon, autostart state, and data-directory permissions. Each failed check prints one exact fix command.
- AC: On a minimal VM, `doctor` exits non-zero and every failure has a fix line; on a configured desktop, `doctor` exits 0.

**FR-14 Local report.** `local-wisper-flow report [--out FILE]` writes a redacted summary: version, capability set, counters (dictations, delivered, failed, by reason), and recent log lines with transcript text removed.
- AC: The output contains no transcript text (asserted by a test that plants a known phrase and searches the output); the file is written with mode 0600.

**FR-15 Crash visibility.** Crashes write a marker with a complete report, and the next start shows a single notice with the path.
- AC: `kill -SEGV` on a running daemon produces `crash-<ts>.txt` with a non-empty report (audit H3 fix); the next start shows the notice once.

**FR-16 Config reload truthfulness.** Each setting declares whether it applies on reload or needs a restart. The TUI shows the label next to the value. A reload applies every "applies now" setting, including the hotkey binding.
- AC: Changing `hotkey_ptt` in the TUI and saving re-grabs the new key without a restart; changing a restart-only key shows "restart required" and does not claim it applied.

**FR-17 Settings editor correctness.** Text input accepts UTF-8. Backspace removes one character, not one byte. Quitting with unsaved changes asks for confirmation. A failed save keeps the unsaved flag and says so.
- AC: Unit tests for the model's edit and save behavior (existing `SettingsMenuModel` tests extended).

**FR-18 Clean shutdown and restart.** The daemon survives an X server restart by logging the loss, re-establishing the connection with backoff, and rebuilding its grabs. It never exits silently.
- AC: Restarting the X server (or killing the X connection in a test harness) produces a log line and a recovered hotkey within 30 s.

**FR-19 Uninstall and upgrade.** Upgrades keep config, history, and models. Uninstall removes the system files and the autostart unit, and leaves user data unless the user passes `--purge`.
- AC: Scripted check on a VM: install version N, configure, upgrade to N+1, verify config and history are intact; remove and verify data remains.

### 2.2 Non-functional requirements

| Area | Requirement | Verification |
|---|---|---|
| Reliability | Zero silent loss (FR-10). No unexpected exit in 14-day dogfood. Hotkey reliability 100 of 100 cycles. | Automated tests; pilot log review |
| Privacy | No network use except explicit model install. Audio never written to disk. Transcripts readable only by the owner. | `check_no_network.sh` (updated); `strace`; permission audit |
| Security | No root at runtime. No `input` group by default. Dependencies checked by SHA-256 before use. Installer never uses a predictable `/tmp` path. | Audit H11 fix test; code review; `doctor` |
| Performance | Idle CPU under 1%. No busy loops on device unplug. Latency p50 measured and recorded. Memory budget set after first measurement. | Scripted sampling in pilot |
| Accessibility | TUI usable at 80x24. Status conveyed by text, not color alone. Keyboard-only operation. | Manual check at 80x24 and with color disabled (`NO_COLOR`) |
| Compatibility | Ubuntu 24.04 LTS amd64. X11 and GNOME on Wayland are supported. Other desktops best effort, labeled as such. | Test matrix (Section 6) |
| Localization | English only for MVP. Strings in one catalog so translation is possible later. | Code review |
| Supportability | Every error message has an ID, a cause, and a fix. `doctor` and `report` cover the common cases. | Message catalog review (Section 3.4) |

### 2.3 Out of scope (MVP)

- Windows changes (the Windows build must not regress; see Section 6, gate G-W).
- Cloud speech-to-text on Linux (the router degrades to local with a logged reason, as documented).
- System tray or StatusNotifierItem.
- Flatpak and AppImage (later, after `.deb` is stable).
- Wayland text injection through privileged paths (uinput, ydotool). Excluded because it conflicts with least privilege. Revisit only with explicit owner approval.

---

## 3. UX specification

### 3.1 Surfaces

The app has no windows on Linux (D1). Users interact through five surfaces:

| Surface | Purpose | Frequency |
|---|---|---|
| Hotkey | Dictate | Many times per day |
| Desktop notifications | Start and end cues, failures | Per dictation or failure |
| CLI subcommands | Setup, doctor, autostart, model, report | Once, then occasionally |
| TUI (`local-wisper-flow` with no flags) | Edit settings | Rarely |
| Logs | Diagnosis | Only when something is wrong |

### 3.2 Command surface

| Command | Behavior |
|---|---|
| `local-wisper-flow setup` | Guided first run (FR-02). |
| `local-wisper-flow doctor` | Check and fix hints (FR-13). Exit 0 when all required checks pass. |
| `local-wisper-flow status` | One-screen summary: daemon state, backend, engine, counters for today. |
| `local-wisper-flow autostart enable\|disable\|status` | systemd user unit (FR-04). |
| `local-wisper-flow model install\|list\|remove` | Speech model management (FR-03). |
| `local-wisper-flow report [--out FILE]` | Redacted local report (FR-14). |
| `local-wisper-flow --daemon` | Run in the foreground (used by systemd). |
| `local-wisper-flow --trigger toggle\|cancel\|paste-last` | Send a command to the running daemon over its socket (FR-05, fallback 3). |
| `local-wisper-flow` (no flags) | Settings TUI. |
| `local-wisper-flow --version`, `--help`, `--smoke` | Keep `--smoke` banner contract (D7). |

### 3.3 First-run setup: screen by screen

Example transcript (copy to be finalized in review):

```
Local WisperFlow setup (1 of 5)
Checking your desktop session...
  Session: X11 (GNOME)                       OK
  Hotkey backend: X11 key grab               OK

Choose a dictation key. Hold it to speak, release to type.
  1) Right Alt (recommended on most keyboards)
  2) Caps Lock
  3) Enter a different key
Choice [1]:

Speech model (2 of 5)
  1) base.en   English, fast, good accuracy      (size shown from models.json)
  2) small.en  English, slower, better accuracy   (size shown from models.json)
  3) Skip for now (dictation will be unavailable until you add a model)
Choice [1]:
Downloading base.en ... done. SHA-256 verified.

Microphone test (3 of 5)
  Say something for 3 seconds... heard you (level OK)

Autostart (4 of 5)
  Start Local WisperFlow when you log in? [Y/n]:

Done (5 of 5). Try it: hold Right Alt, say "hello", release.
Run `local-wisper-flow doctor` any time to check the setup.
```

Rules for the setup flow:
- A step that is skipped is recorded as "not configured" and shown in `status`.
- Re-running setup shows current values as defaults.
- Every network action names the URL host before it starts, and asks first.
- The model sizes are taken from `models.json`, never typed into code (`AGENTS.md`).

### 3.4 Status and error message catalog

Each message follows the pattern: condition, message, next step. IDs are stable and used by `doctor` and `report`.

| ID | Condition | Message | Next step |
|---|---|---|---|
| E-01 | Light build, no speech engine | No speech engine in this build. Install the full package or rebuild with LWF_BUILD_FULL=ON. | `doctor` shows the build flag |
| E-02 | No speech model configured | No speech model yet. Dictation is unavailable. | `local-wisper-flow setup` or `model install` |
| E-03 | Model hash mismatch | The model file does not match its checksum and was removed. | `model install` again; report if it repeats |
| E-04 | Hotkey grab fails (BadAccess) | Another application owns this key. | Choose a different key in setup |
| E-05 | Wayland, no portal and no shortcut set | Global shortcuts need a desktop shortcut on this session. | Setup offers the GNOME shortcut command |
| E-06 | evdev chosen, no `input` group | evdev needs the input group. This gives keyboard read access system-wide. | Confirm, or pick another backend |
| E-07 | Injection failed, text saved | Could not type into the focused app. Your text is in history (or on the clipboard). | Paste manually, or `--trigger paste-last` |
| E-08 | Focused window is privileged | Dictation was not typed because a privileged window has focus. | Click into a normal app and dictate again |
| E-09 | No clipboard tool | Install wl-clipboard (Wayland) or xclip (X11). | Command shown |
| E-10 | Microphone unavailable | No microphone found. | Check input device in system settings; `doctor` lists devices |
| E-11 | Recording too short | Recording was under 1 second and was ignored. | Hold the key longer |
| E-12 | Previous crash | Local WisperFlow stopped unexpectedly last time. The report is at PATH. | `report` to share with a maintainer |
| E-13 | X server lost | Lost the connection to the display. Reconnecting. | Automatic; if it fails 5 times, `doctor` |
| E-14 | Config invalid on reload | config.json is invalid. Using the last working settings. | Fix file or open TUI |
| E-15 | Restart-only setting changed | Saved. This change applies after a restart. | `autostart` restart or `--daemon` restart |

### 3.5 TUI specification

Scope: fix existing defects and make the screen honest. No new screens in MVP except a help screen and a confirm dialog.

- Each setting shows its apply mode: `[applies now]` or `[restart]`.
- Status line after save says exactly what happened: "saved; reloaded hotkey" or "saved; restart required for engine timing".
- Backspace and text input handle UTF-8 (audit L1).
- Quit with unsaved changes asks for confirmation.
- A failed save keeps the unsaved flag.
- Terminal state is restored on any exit path, including exceptions (audit L2).
- Resize is handled without corrupting the layout; the minimum size is 80x24 with a clear message below it.
- `?` opens a help screen with every key listed.
- Color is never the only signal (`NO_COLOR` respected).

### 3.6 Notification rules

- Start cue: "Listening" (one per dictation, no more than one per 2 s).
- End cue: "Typed N words" on success, or the E-series message on failure.
- Notifications are sent from a worker thread and never block the engine (audit M8 fix).
- Notifications that repeat the same error within 60 s are collapsed into a count.
- Notifications are optional. With `daemon_toasts=0`, the same messages go to the log and to `status`.

---

## 4. Technical remediation plan

Phases are ordered by user impact. A phase is complete only when its acceptance tests pass and its pilot check is recorded in `docs/PROGRESS.md` (AGENTS.md rule). Audit identifiers are kept so the PDF and this spec can be cross-referenced.

### P0: blockers (first user contact cannot succeed without these)

| ID | Problem | Fix | Files | Acceptance test |
|---|---|---|---|---|
| P0-1 | Default build cannot transcribe; ready message lies (new, plus L3) | Packages ship the full build. Dev default may stay OFF, but the ready state and E-01 notification must be honest (FR-12). | `CMakeLists.txt:16`, `src/main.cpp:904, 1017-1019` | Light build run: notification and `status` say no engine; no "ready" text |
| P0-2 | SIGCHLD `SIG_IGN` makes every subprocess report failure (audit C1) | Replace `SIG_IGN` with a reaper handler, or reap only inside `LinuxProcess::Run`. | `src/main.cpp:753`, `src/os/LinuxProcess.cpp:149-176` | Add test: install `SIG_IGN`, assert `Run` still returns the exit code. Fails before fix, passes after. |
| P0-3 | X11 auto-repeat ends holds and toggles hands-free (audit C2) | `XkbSetDetectableAutoRepeat(display, True)` after `XOpenDisplay`; ignore a release within 50 ms of its press for the same key. | `src/os/LinuxHotkeyListener.cpp:445-474` | Scripted X11 run (Section 6, H-1) |
| P0-4 | Crash report truncated to 7 bytes; crash marker dead (audit H3) | Pass buffer capacity to `AppendText` and `AppendDigits`; `sizeof(buffer)` on a `char*` is the pointer size. | `src/os/CrashHandler.cpp:76-96` | SIGSEGV probe produces a non-empty `crash-*.txt` (CI script) |
| P0-5 | History never written; transcripts lost on injection failure (audit H4) | Add a history hook to the engine success path before injection, and record the text on any failure. | `src/core/IEngineSink.h`, `src/main.cpp:116, 805` | Forced-injector-failure test: history line exists |
| P0-6 | 100% CPU spin after keyboard unplug (audit H8) | Handle `POLLERR`/`POLLHUP`: close and drop the fd; rescan `/dev/input` when the set is empty. | `src/os/LinuxHotkeyEvdev.cpp:193-196` | Pipe-based test: closing the write end does not spin; sampled CPU stays under 5% |
| P0-7 | No X I/O error handler: X restart kills daemon silently (audit H6) | `XSetIOErrorHandler` that logs and triggers reconnect with backoff. | `src/os/LinuxHotkeyListener.cpp`, `src/os/LinuxTextInjector.cpp` | Harness kills X connection: daemon logs, reconnects, hotkey works within 30 s (FR-18) |

### P1: trust (the product does what it says and nothing is lost or leaked)

| ID | Problem | Fix | Files | Acceptance test |
|---|---|---|---|---|
| P1-1 | Chords never match on X11 (audit H1) | Synthesize modifier down and up events from `xkey.state` deltas, as learn mode already does. | `src/os/LinuxHotkeyListener.cpp:451-473` | FR-07 test |
| P1-2 | Escape grabbed system-wide while idle (audit H2) | Grab the cancel key only while armed; ungrab when idle. | `src/os/LinuxHotkeyListener.cpp:155-166, 334-336` | FR-08 `xev` check |
| P1-3 | No focused-window guard before injection (audit H5) | Resolve the focused window's PID (`_NET_ACTIVE_WINDOW` or `XGetInputFocus`), check privilege, refuse with E-08. | `src/os/LinuxTextInjector.cpp:160-209`, `src/os/ActiveWindow.cpp:83-90` | FR-09 tests with fake resolver |
| P1-4 | evdev opens wrong devices (audit H7) | Filter by `EVIOCGBIT(EV_KEY)` capability; remove the cap of 8 or raise it; log excluded keyboards. | `src/os/LinuxHotkeyEvdev.cpp:35, 57, 107-116` | Unit test with fake device list |
| P1-5 | Reload races engine threads (audit H9) | Route reload mutations through an engine event, or make scalars atomic and the mode string mutex-protected. | `src/main.cpp:1023-1033`, `src/core/SnippetStore.cpp`, `src/core/SpokenCommandProcessor.cpp` | Test: reload during a transcription (ThreadSanitizer build, CI job) |
| P1-6 | Clipboard restore clobbers fresh copies and races paste (audit H10) | Read back before restore; skip if changed. On Wayland, defer restore past the paste window. | `src/os/LinuxTextInjector.cpp:275-328` | FR-11 test |
| P1-7 | Installer caches a tarball in `/tmp` and trusts it (audit H11) | Download to `mktemp` (or `$XDG_RUNTIME_DIR`), verify a pinned SHA-256 before extraction, no cross-run cache in `/tmp`. | `scripts/install_ubuntu_deps.sh:32-43` | Test: planted file in `/tmp` is ignored; wrong hash aborts |
| P1-8 | Hot-apply overpromises (audit M1) | Wire `UpdateBindings` into the Linux reload path, and label restart-only keys (FR-16). | `src/main.cpp:1023-1033`, `src/core/SettingsStore.cpp:21-30`, `src/ui/tui/TuiApp.cpp:338` | FR-16 test |
| P1-9 | Transcripts and logs world-readable (audit M5) | Data dir `0700`, new files `0600`, `umask 077` at startup. | `src/core/HistoryStore.cpp`, `src/os/DataDir.cpp`, `src/main.cpp` | Permission test; `stat` on a fresh profile |
| P1-10 | Single-instance lock weaknesses (audit M6) | Require `XDG_RUNTIME_DIR` (fall back to a per-user directory, not `/tmp`); `O_NOFOLLOW`, `ftruncate` before writing the pid; exit 1 for open failure and 0 only for a real conflict. | `src/os/SingleInstance.cpp:42-77`, `src/os/LinuxPlatform.cpp:156-177` | Tests for each case |
| P1-11 | Keysym collisions bind wrong keys (audit M9) | Exclude VK-colliding ASCII from passthrough, or represent Linux keysyms directly. | `src/os/LinuxKeysym.cpp:137-139, 165-214` | Table test: `[`, `-`, arrows map to intended keys |
| P1-12 | Post-fork allocation and silent stdin truncation (audit M7) | Build argv before fork (or use `posix_spawn`); fail loudly on partial stdin write. | `src/os/LinuxProcess.cpp:70-81, 120-127` | Large-payload test (>64 KB) delivers all bytes |
| P1-13 | Blocking notify-send on engine and main threads (audit M8) | Dedicated notifier worker with a queue and the collapse rule (Section 3.6). | `src/os/LinuxNotifier.cpp:57`, `src/main.cpp:1048-1054` | Test: a slow notify-send does not delay the engine |
| P1-14 | CI gates can pass on failure (audit M2, M10) | `set -o pipefail`; verify log exists; polling with timeout in the smoke test instead of fixed sleeps. | `.github/workflows/ci.yml:29-36, 56-70` | Deliberately broken build fails CI (test PR) |
| P1-15 | CI full leg never installs ONNX or VAD (audit M3) | Add ONNX and VAD to the full leg with a cache, so the VAD path compiles in CI. | `.github/workflows/ci.yml:19-23, 72-76` | CI full leg passes with VAD compiled |
| P1-16 | Windows path not provably untouched (audit M4) | Guard the ONNX block against WIN32, or add the copy step for the Windows app target. | `CMakeLists.txt:452-474` | Windows configure run recorded (gate G-W) |
| P1-17 | Test matrix claims outrun evidence (audit L6) | Mark T04, T05, T07, T08 with evidence links, or downgrade them to pending until evidence is committed. | `docs/UBUNTU_TEST_MATRIX.md` | Each "agent-verified" row links to a committed script output |
| P1-18 | Riskiest paths have no automated tests (audit L7) | Add tests for X11 grab loop logic (unit), evdev decode, clipboard restore, and SIGCHLD interplay. | `tests/` | Coverage list in Section 6 |

### P2: polish and product surface (what makes it feel finished)

| ID | Work item | Notes | Acceptance |
|---|---|---|---|
| P2-1 | `setup` command (FR-02) | Reuse `src/core/Onboarding.h` and `models.json` parsing, which are portable | Clean-profile run under 10 min (pilot) |
| P2-2 | Model install and list (FR-03) | Needs the privacy gate update: add the Linux downloader to the allowlist with a comment justifying it | `strace` shows network only during install; hash checks pass |
| P2-3 | `doctor` (FR-13) | Each check is a small pure function, testable headless | Exit codes and fix lines verified in VM |
| P2-4 | `status` and `report` (FR-14) | Counters persisted in a local file, not sent anywhere | Plant-phrase test |
| P2-5 | Autostart unit (FR-04) | `systemd --user`; check for systemd presence and fall back with a message | Re-login test on VM |
| P2-6 | Portal hotkey backend (FR-05 option 2) | Verify portal availability on 24.04 first (Q-2) | Test on a real 24.04 GNOME Wayland session |
| P2-7 | Wayland toggle fallback (FR-05 option 3) | `--trigger` over a Unix socket in `$XDG_RUNTIME_DIR`, permissions `0600` | Shortcut triggers a toggle; socket rejects other users |
| P2-8 | `.deb` package (FR-01) | CPack DEB generator; no root actions in maintainer scripts beyond files, except the issue #78 best-effort user-daemon restart on upgrade | Install, upgrade, remove test (FR-19) |
| P2-9 | TUI fixes (FR-17, Section 3.5) | Includes audit L1 and L2 | Model unit tests; manual 80x24 check |
| P2-10 | Honest status and message catalog (FR-12, Section 3.4) | Single catalog file, IDs used in `doctor` and `report` | Catalog review; each ID has a test or a manual check |
| P2-11 | X server recovery (FR-18) | Built on P0-7 | Harness test |
| P2-12 | Repository hygiene (audit L5) | The stray 120 KB Windows GUI patch at repo root: propose removal to the owner; do not delete without approval | Owner decision recorded |

### P3: later (only after P0 to P2 are stable and pilot results support them)

- AppImage or Flatpak builds.
- System tray through StatusNotifierItem.
- Cloud speech-to-text transport on Linux (currently degrades to local, as documented).
- Wayland paste injection beyond clipboard plus "press Ctrl+V". Any path that needs uinput or ydotool conflicts with least privilege and needs explicit owner approval.
- Additional languages.

---

## 5. Decisions required from the owner

Each decision lists the recommendation, the tradeoff, and what changes if the owner chooses otherwise. Do not start P2 until D-1, D-2, and D-4 are settled.

| ID | Decision | Recommendation | Tradeoff | If the answer is different |
|---|---|---|---|---|
| D-1 | Does the package include the speech engine (full build)? | Yes. A package without a speech engine is not a product. | Larger package; longer CI | A "core" package needs a separate install step for the engine, which adds friction for P1 |
| D-2 | Wayland hotkey default: portal, then toggle shortcut, with evdev opt-in only? | Yes, in that order. Removes the input-group requirement from the default path. | Toggle fallback loses hold-to-talk on some Wayland setups | Keeping evdev default means every Wayland user joins `input` and accepts keystroke read access |
| D-3 | GUI for setup? | No for MVP. Revisit (option B) only if pilot users fail setup. | Setup stays in the terminal, which excludes some users | GTK setup window adds a toolkit and a second UI to maintain |
| D-4 | Allow a Linux model downloader in the privacy gate? | Yes, with SHA-256 verification, explicit user action, and a logged host name | One more network path to audit | Users place models by hand; setup becomes a documentation task and P1 conversion drops |
| D-5 | Package format first? | `.deb` for Ubuntu 24.04 | Ubuntu-only at first | AppImage reaches more distros but is harder to keep current |
| D-6 | Default cancel key behavior | Grab only while armed (FR-08) | Cancel may miss the first key press in rare races | Keeping a permanent grab blocks Escape system-wide, which is not acceptable for a daily tool |
| D-7 | Support scope | Ubuntu 24.04 LTS amd64, X11 and GNOME on Wayland. Others best effort. | Smaller test matrix; other users see "best effort" | Supporting more distros multiplies test cost beyond current capacity (R3) |

**Open questions (need evidence, not opinion):**

- Q-1: Does the Ubuntu 24.04 default GNOME session run X11 or Wayland by default? Verify on a clean VM and record. The answer changes P2 order.
- Q-2: Is `org.freedesktop.portal.GlobalShortcuts` available on Ubuntu 24.04's default GNOME (version 46 base)? Verify on a real session. If unavailable, D-2 falls back to the toggle shortcut.
- Q-3: Does Xvfb produce real auto-repeat for a held key through XTest? If not, P0-3 must be verified on a real X session. Record which.
- Q-4: Is the speech-engine build size acceptable for a `.deb` (measure after D-1)?

---

## 6. Execution runbook

This section is written so an engineer or coding agent can follow it without guessing. Follow the order. Do not skip the red tests.

### Step 0: Workspace and rules

1. Clone and check out the branch:
   ```sh
   git clone https://github.com/devansh1012007/Local-Wisper-Flow
   cd Local-Wisper-Flow
   git checkout linux/ubuntu-24.04
   git checkout -b linux/ubuntu-24.04-prod
   ```
2. Read `AGENTS.md` in full. Its rules apply: gate ledger, offline vendor recipes, no invented model URLs or SHA-256 values, and secrets only from the environment.
3. Read `docs/PROGRESS.md`. Add one row per task you complete, with the gates you ran. This is a hard requirement in `AGENTS.md`.
4. Record the environment for every run: Ubuntu version, session type (X11 or Wayland), desktop, CMake version, and commit hash.

### Step 1: Baseline

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4 2>&1 | tee build.log
ctest --test-dir build --output-on-failure
scripts/check_hygiene.sh
scripts/check_no_network.sh
./build/local-wisper-flow --smoke
```

Save the output to `docs/agent-ops/<date>-ubuntu-prod/baseline.txt`. The repository already uses `docs/agent-ops/` for this kind of evidence (see existing directories).

### Step 2: Red tests first for P0

Write these tests before changing code. Each must fail on the current head. If one passes, the audit claim is wrong for this head, and you must record that rather than fixing a phantom bug.

1. **P0-2 SIGCHLD:** test installs `SIG_IGN` for SIGCHLD, runs `LinuxProcess::Run` on `true`, and expects exit code 0.
2. **P0-4 crash marker:** test or script sends `SIGSEGV` to a daemon started with `LWF_HOME` pointing at a temp directory, then expects `crash-*.txt` with a non-empty body.
3. **P0-5 history:** test injects a fake injector that fails, and expects a history line.
4. **P0-6 unplug spin:** test closes the write end of a pipe in the evdev poll set, and expects the loop to drop the fd without busy-looping (sample CPU for 2 seconds; fail above 5%).
5. **P0-3 auto-repeat:** headless harness (below). Fails before the fix.

### Step 3: Harness for X11 hotkeys (H-1)

The harness drives the real daemon under Xvfb:

```sh
sudo apt install xvfb xdotool x11-utils
Xvfb :99 -screen 0 1280x1024x24 &
export DISPLAY=:99
LWF_HOME=$(mktemp -d) ./build/local-wisper-flow --daemon &
xdotool keydown Alt_R sleep 3 keyup Alt_R
```

Count `[mic]` and `Listening` log lines. Expected: exactly one start and one stop for the 3-second hold. Note Q-3: if Xvfb does not generate auto-repeat for the held key, this harness proves the release filter logic only; the real X session check is recorded as a separate manual row (T01 in `docs/UBUNTU_TEST_MATRIX.md`).

### Step 4: Implement P0 in this order

Order matters. Each item below depends on nothing above it, but the order minimizes risk.

1. **P0-2 SIGCHLD.** Smallest change. Remove `SIG_IGN` at `src/main.cpp:753`, reap children in `LinuxProcess::Run` only. Run the red test. Expect green.
2. **P0-4 crash marker.** Change `AppendText` and `AppendDigits` to take `std::size_t capacity`. Replace `sizeof(buffer)` uses with the parameter. Confirm the path buffer length (600) covers the logs directory path; add a length check that truncates the timestamp rather than the directory.
3. **P0-5 history.** Add `virtual void OnDictationResult(const HistoryEntry&)` to `IEngineSink` with a default no-op, so existing sinks compile. Call it from the engine before injection. Implement it in `DaemonBridge` by calling `history_.Append`. Preserve the existing `RecordHistory` on Windows; check the Windows build still compiles (gate G-W).
4. **P0-6 evdev spin.** Extend the poll loop: on `POLLERR|POLLHUP`, log, `close`, remove from the set. If the set empties, rescan after 1 s. Keep the 100 ms timeout.
5. **P0-7 X I/O handler.** Install `XSetIOErrorHandler` once at startup. The handler must not call non-async-safe functions if it is run from a signal context; set a flag and let the supervisor loop reconnect.
6. **P0-3 auto-repeat.** Call `XkbSetDetectableAutoRepeat(display, True, nullptr)` after `XOpenDisplay` in the listener, check the return value, and log it. Add a release filter keyed by keycode: a release within 50 ms of the same key's press is discarded. Run harness H-1.
7. **P0-1 honest status.** In light builds, replace the `daemon ready` notification and log line with the E-01 message. Add the same check to `status`.

After each item: run `ctest`, record the result, and commit with a message that names the audit ID.

### Step 5: P1 trust work

Work in the order of the table in Section 4. For each item:
1. Write the acceptance test first.
2. Make the change.
3. Run the full gate set (Step 1).
4. Record the row in `docs/PROGRESS.md`.

Two items need extra care:
- **P1-5 reload race.** Build with ThreadSanitizer in a separate CI job and make it a required check before merging. The race must be shown fixed by the tool, not only by reading.
- **P1-7 installer.** Pin the ONNX Runtime SHA-256 from the official release page at the time of pinning, and record the date and URL in `docs/UBUNTU_DEPS.md`. Do not compute or guess the value (AGENTS.md rule).

### Step 6: P2 product surface

Build in this order, because each step is a prerequisite for the next:
1. `doctor` (P2-3). Everything else reuses its checks.
2. `status` and `report` (P2-4).
3. `setup` (P2-1), using `doctor` for verification at the end of each step.
4. `model install` (P2-2). Update `scripts/check_no_network.sh`: add the Linux downloader source file to the allowlist with a comment stating why. Include a test that the allowlist is the only place network APIs appear.
5. Autostart (P2-5).
6. Hotkey backends (P2-6, P2-7). Start with the toggle fallback, because it works on every Wayland setup. Add the portal only after Q-2 is answered.
7. Packaging (P2-8). Build with CPack. The maintainer scripts must not run as root beyond placing files.
8. TUI and message catalog (P2-9, P2-10).

### Step 7: Real-desktop validation

The sandbox cannot prove desktop behavior. Run these on real hardware or a VM with a desktop session, and record each result with date, environment, and evidence (log excerpt or screenshot, without transcript text):

| Row | Environment | Procedure | Pass criterion |
|---|---|---|---|
| T01 | Ubuntu 24.04, GNOME X11 | Install `.deb`, run setup, dictate in gedit, 20 times | 20 of 20 delivered; 0 silent losses |
| T02 | Same | Change hotkey in TUI and save | Hotkey changes without restart; restart-only key shows label |
| T03 | Ubuntu 24.04, GNOME Wayland | Setup with toggle shortcut, dictate in a text editor | Text delivered through clipboard and paste prompt; no input-group request |
| T04 | Same | Hold a key for 10 s | One start, one stop |
| T05 | X11 | Unplug a USB keyboard that is not the hotkey device | No CPU spin; daemon keeps running |
| T06 | X11 | Restart the display manager | Daemon logs the loss and recovers the hotkey (FR-18) |
| T07 | Any | Run `sudo` password prompt in a terminal and dictate | Injection refused with E-08 |
| T08 | Any | `kill -SEGV` the daemon | Crash file written; notice on next start |
| T09 | Any | Upgrade from the previous package | Config, history, and models intact (FR-19) |
| T10 | Any | Clean VM: install, setup, uninstall | Each step as specified; data retained after uninstall |

Mark a row "verified" only when the evidence is committed. Otherwise it stays "pending". This follows the rule the current matrix already states.

### Step 8: Release checklist

- [ ] All P0 and P1 items closed, with audit IDs cross-referenced in commit messages.
- [ ] `ctest` green on the CI full leg, including VAD.
- [ ] ThreadSanitizer job green.
- [ ] Windows configure and gate G-W recorded.
- [ ] Privacy gate green with the updated allowlist, and `strace` evidence recorded for one dictation session.
- [ ] T01 to T10 recorded as verified or explicitly pending with owner approval.
- [ ] Five-user pilot completed (Appendix B); results in `docs/agent-ops/`.
- [ ] Changelog and `docs/UBUNTU_DEPS.md` updated to match the shipped behavior.
- [ ] Known-limits section in the README lists: Wayland paste behavior, toggle-only fallback if portal unavailable, single-language, Ubuntu 24.04 only.
- [ ] Owner sign-off on D-1 to D-7.

### Definition of done per phase

| Phase | Done when |
|---|---|
| P0 | All P0 red tests green; T01, T04, T06, T08 verified on a real desktop; the default light build is honest |
| P1 | All P1 tests green; T02, T03, T05, T07 verified; no finding in Appendix A is still open unless recorded as accepted |
| P2 | Clean-VM install-to-first-dictation under 10 minutes in pilot; T09, T10 verified; `doctor` passes on a configured desktop |
| Release | Release checklist complete |

---

## 7. Test strategy

| Layer | What it covers | Tooling | Runs in |
|---|---|---|---|
| Unit | Keysym tables, subprocess runner, config round-trips, message catalog, `doctor` checks (pure functions), TUI model, permission logic | doctest (`tests/`) | Every CI run |
| Integration (headless) | Daemon start, SIGHUP reload, SIGTERM, crash marker, history write, notifier worker | Shell scripts with temp `LWF_HOME` | CI |
| Simulated desktop | X11 grab, chords, Escape scope, auto-repeat filter, X I/O recovery | Xvfb plus xdotool | CI (where Xvfb works) and dev machines |
| Race detection | Reload versus engine threads | ThreadSanitizer build | Separate CI job |
| Privacy | Network calls, file permissions, transcript absence from reports | `strace`, `check_no_network.sh`, planted-phrase test | CI and release |
| Real desktop | Sections 6 Step 7 rows T01 to T10 | Human on real hardware or VM | Before each release |
| Pilot | Time to first dictation, delivery rate, comprehension of messages | Five users (Appendix B) | Before P2 is closed |

**Gate G-W (Windows must not regress):** the Windows configure and build must still succeed, and the Windows source type-check (`zig c++ -fsyntax-only`, where zig exists) must pass. `AGENTS.md` records that this environment has no zig and no Windows, so the gate stays "pending" in the ledger until someone runs it. Do not mark it passed without evidence.

---

## 8. Risks and what would change this plan

| Risk | Early signal | Response |
|---|---|---|
| Portal does not exist on 24.04 GNOME | Q-2 answered "no" | D-2 falls back to toggle shortcut; document hold-to-talk as Wayland-unavailable |
| Users reject clipboard-plus-paste on Wayland | Pilot: two or more users report it as the main friction | Re-open injection options with owner; any privileged path needs explicit approval |
| Speech engine package is too large | Q-4 measurement | Split engine into an optional download (requires D-4 network path, same verification rules) |
| Maintenance capacity | Phase P1 takes more than two times its estimate | Cut P2-6 (portal) and ship the toggle fallback only; reduce supported desktops |
| Pilot shows setup is fine and TUI is unused | Users never open TUI in pilot | Move TUI to P3; spend the effort on `status` and notifications |
| Audit findings do not reproduce on a real desktop | T01 to T06 pass with the current head | Close the finding with evidence; keep the code-level fix only if it is needed for correctness |

**What would make me change the recommendations:** a pilot where users say they never want to see a terminal at all (reopen D-3), or Q-2 confirming the portal works on 24.04 (move P2-6 up, which makes D-2 stronger).

---

## 9. Out of scope

- Windows feature work.
- Cloud speech-to-text on Linux.
- Telemetry of any kind.
- Root-level or uinput-based text injection.
- Non-English dictation.
- Distribution beyond Ubuntu 24.04 LTS amd64 for MVP.

---

## Appendix A: Audit re-verification at head `cb0389e`

The audit reviewed commit `7906aff`, which is not in this clone. I re-checked each claim against the current code. Status: **Holds** means the code path is still present; **Holds (partial)** means the mechanism is present but I did not re-trace the full path; **Not re-checked** means the claim was not reviewed in this pass.

| Audit ID | Status at `cb0389e` | Evidence |
|---|---|---|
| C1 SIGCHLD | Holds | `src/main.cpp:753` `signal(SIGCHLD, SIG_IGN)`; `waitpid` loop at `src/os/LinuxProcess.cpp:149` |
| C2 X11 auto-repeat | Holds | No `XkbSetDetectableAutoRepeat` anywhere in `src/`; key events fed directly at `src/os/LinuxHotkeyListener.cpp:448` |
| H1 Chords on X11 | Holds (partial) | Listener grabs main key; modifier synthesis not present (not fully re-traced) |
| H2 Escape grabbed | Holds (partial) | `hotkey_cancel` default `Escape` at `src/core/SettingsStore.cpp:24`; grab path not fully re-traced |
| H3 Crash truncation | Holds | `sizeof(buffer)` on `char*` in `AppendText` at `src/os/CrashHandler.cpp:93` |
| H4 History never written | Holds | `RecordHistory` defined at `src/main.cpp:116, 805` with no call sites found |
| H5 Focus guard | Not re-checked | Linux active-window resolver not re-read |
| H6 X I/O handler | Holds | No `XSetIOErrorHandler` in `src/` |
| H7 evdev device choice | Holds | `std::sort` at `src/os/LinuxHotkeyEvdev.cpp:57`; `kMaxDevices = 8` at line 35 |
| H8 evdev unplug spin | Holds | No `POLLERR` or `POLLHUP` handling in `src/os/` |
| H9 Reload race | Not re-checked | Reload block not re-read |
| H10 Clipboard restore | Not re-checked | |
| H11 Installer cache | Not re-checked | |
| M1 Hot-apply | Not re-checked | |
| M2, M3, M4 CI and Windows | Not re-checked | |
| M5 World-readable data | Holds | No `chmod`, `umask`, `0600` or `0700` anywhere in `src/` |
| M6 to M10 | Not re-checked | |
| L3 Misleading ready state | Holds | `src/main.cpp:1019` "daemon ready: hold the hotkey and speak" |
| **New: default build** | **Found in this pass** | `CMakeLists.txt:16` default `OFF`; `src/main.cpp:904` log-only notice; see P0-1 |

A finding marked "Not re-checked" stays open until someone verifies it. Do not treat the audit's severity for those items as confirmed at this head.

---

## Appendix B: Five-user pilot script

Run one session per user, 30 minutes, one question at a time. Record observations, not opinions. Do not explain the product before the task.

1. **Context (3 min):** "Tell me about the last time you wrote a long message or document by hand. What were you doing?" (Listen for frequency and where the text went.)
2. **Install task (10 min):** Give the user a clean VM or laptop with the package and the instruction: "Get this working so you can dictate into a text editor." Do not help unless the user is stuck for more than 2 minutes. Record: time to working dictation, every message the user reads aloud, and every point of hesitation.
3. **Daily task (5 min):** "Dictate three short sentences into an email draft." Record: whether text lands correctly, any silent loss, and whether the user knows what state the app is in.
4. **Failure task (5 min):** Trigger a planned failure (for example, stop the clipboard tool or unplug the microphone). Ask: "What do you think just happened? What would you do next?" Record the answer.
5. **Privacy question (3 min):** "Does this app send anything over the internet? How would you check?" Record the method the user chooses.
6. **Close (4 min):** "What would make you stop using this?" Record the answer verbatim.

**Analysis:** count the users who (a) reach working dictation in under 10 minutes, (b) understand the failure message without help, and (c) know how to verify the privacy claim. Confirm a finding only when at least three of five users show the same behavior.

---

## Appendix C: Glossary

- **Hold-to-talk:** capture runs while a key is held; releasing it transcribes.
- **Hands-free:** capture continues until a second deliberate action.
- **XGrabKey:** X11 request that routes a key combination to one client.
- **XTest:** X11 extension used to send synthetic key events.
- **Portal:** `xdg-desktop-portal` D-Bus interface that gives sandbox-safe access to desktop features.
- **evdev:** Linux kernel input interface. Reading it exposes all keys system-wide.
- **Delivered:** the text reached the focused application, or was saved to history or the clipboard with a visible message.