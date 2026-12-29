# Local WisperFlow

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![CI](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/ci.yml/badge.svg)](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/ci.yml)
[![Release](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/release.yml/badge.svg)](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/release.yml)

**Local-first voice dictation for desktop.** Hold a hotkey, speak, and the
transcript lands in the app that already has focus. Whisper speech-to-text,
voice activity detection, and optional local LLM cleanup run on your machine.
Cloud transcription is disabled by default and requires explicit consent
plus a provider API key.

> **Current release status:** Ubuntu 24.04 amd64 is the production release
> target, distributed as a `.deb`; an arm64 (aarch64) `.deb` is built from
> the same recipe (issue #89). The arm64 package is built and
> install-tested in CI on an arm64 runner on every pull request; the
> release workflow's arm64 job (which publishes the `.deb` to a GitHub
> release) has not run yet - its first run is pending the next release
> tag. The Windows portable core is covered by
> CI, but the integrated desktop GUI host and Windows packaging are still
> under development. See [Deployment](DEPLOYMENT.md) for the release status.

The repository keeps its historical name, `Local-Wisper-Flow`; the
user-facing application is branded **Local WisperFlow**.

- **Press-to-talk dictation** with VAD-gated capture, a mini overlay badge and
  a full settings window (Dear ImGui) on Windows; a background daemon with
  ncurses settings TUI and a CLI on Linux (Ubuntu 24.04).
- **Text pipeline**: spoken commands, personal dictionary, snippets, optional
  LLM cleanup, paste-chord handling per app.
- **Streaming mode**: long dictations commit in segments at pauses with a
  rolling context prompt (E1).
- **Resilience and privacy**: model-loss fallbacks, crash reporting, no
  telemetry, offline by default (E2/E3/E4).

## Requirements

- Ubuntu 24.04 on amd64 (x86_64) for the supported production package, and
  on arm64 (aarch64) for the arm64 package (issue #89).
- Linux x86_64 and aarch64 for the core build and tests; other architectures and distributions are not official release targets.
- Windows 10/11 for portable-core development and GUI integration work; the complete desktop app and installer are not currently published.
- CMake >= 3.16, a C++17 toolchain (MSVC 2022 on Windows), network access on
  the first configure for FetchContent deps (nlohmann/json, doctest, and -
  with `LWF_BUILD_FULL=ON` - llama.cpp, whisper.cpp, miniaudio, gRPC, GLFW,
  Dear ImGui).
- Full build extras: whisper `ggml` model and optional Qwen GGUF for cleanup.
  The production Linux .deb includes the pinned ONNX Runtime library and
  Silero VAD v6.3 model; developer full builds may omit VAD unless requested.

## Build

Linux core (engine, pipeline, tests, bench - no GUI):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build
```

## Linux (Ubuntu 24.04): daemon, TUI and CLI

On Ubuntu 24.04 the product is a background daemon (hotkey -> capture ->
local whisper -> inject into the focused app) plus a settings TUI and a CLI.
Install the platform dependencies (see docs/UBUNTU_DEPS.md for the full
recipe):

```sh
sudo apt install libx11-dev libxtst-dev libxi-dev libncurses-dev \
                 libnotify-bin libcurl4-openssl-dev
```

Build the full engine (the deb ships this - a light build is honest about
it and refuses to transcribe, E-01):

```sh
cmake -S . -B build-full -DCMAKE_BUILD_TYPE=Release -DLWF_BUILD_FULL=ON
cmake --build build-full -j4   # phase 1 ends with the expected llama closure
                               # link failure - re-configure and build again
cmake -S . -B build-full -DCMAKE_BUILD_TYPE=Release -DLWF_BUILD_FULL=ON
cmake --build build-full -j4
```

First run: `local-wisper-flow setup` walks through the session check, the
dictation key (`RightAlt` recommended — config values use the hotkey
grammar under "Hotkeys"), the speech model (pinned URL, sha256-verified), a
microphone test and autostart. The command surface:

| Command | What it does |
|---|---|
| `local-wisper-flow setup` | guided first run (FR-02) |
| `local-wisper-flow calibrate` | one-click VAD + noise-floor calibration (records 3 s silence + 4 s speech on the configured mic, writes `vad_threshold`, SIGHUPs the daemon so it applies live) |
| `local-wisper-flow doctor` | checks the setup, prints exact fix commands |
| `local-wisper-flow status` | one-screen summary + today's counters |
| `local-wisper-flow report [--out FILE]` | redacted local report for a maintainer |
| `local-wisper-flow model install\|list\|remove` | model management (consent + hash check) |
| `local-wisper-flow autostart enable\|disable\|status` | systemd --user unit |
| `local-wisper-flow --daemon` | run the daemon in the foreground |
| `local-wisper-flow --trigger toggle\|cancel\|paste-last\|retry\|learn-hotkey` | drive the running daemon (Wayland fallback; `retry` recovers the last failed dictation from memory - no re-speaking, no disk; `learn-hotkey` captures a new press-to-talk chord, see below) |
| `local-wisper-flow` | the settings TUI (F2 saves + SIGHUPs the daemon) |

Every setting shows `[applies now]` (live on daemon reload) or `[restart]`.

**Capturing a hotkey (X11).** The TUI cannot watch the keyboard itself - only
the daemon owns the X11 grab - so the *Hotkeys > Capture Hotkey* row asks the
daemon to learn the chord: press Enter on it, then press the new chord within
10 s (a modifier held alone for 0.6 s binds that modifier by itself, e.g.
`Ctrl`; `Esc` cancels; nothing pressed cancels after 10 s). The daemon saves
the chord as `hotkey_ptt`, applies it live, logs `hotkey learned: <chord>` and
writes the outcome of the capture to `<data dir>/learn.status`, which the TUI
polls while the capture waits. The status line then shows
`Hotkey set to <chord>` - also when you pressed the current chord again, which
leaves `hotkey_ptt` unchanged - or `Hotkey capture failed: <reason>`. The row
needs a clean settings state - save or reload unsaved edits first. The same
capture is available from a terminal with
`local-wisper-flow --trigger learn-hotkey` (the outcome is in the daemon log).

It needs the X11 hotkey backend on both sides, and each missing piece has its
own outcome:

- On a Wayland-native or headless session the TUI's own session has no X11
  hotkey backend, so it refuses at once:
  `Hotkey capture failed: hotkey capture needs the X11 hotkey backend (none in
  this session)`.
- When the TUI has a display but the daemon runs the evdev backend, or its X11
  worker has lost the X connection, the daemon starts no learn session and
  the TUI reports the daemon's reason within a poll:
  `Hotkey capture failed: the X11 hotkey backend is not active (evdev session
  or Wayland)` or `Hotkey capture failed: the X11 hotkey worker is not running`
  (restart the daemon).
- When a learn session did start but ended without a chord - `Esc`, nothing
  pressed within 10 s, or the keyboard grab failed - the TUI shows
  `Hotkey capture failed: capture ended without a chord` (the daemon cannot
  tell those three apart; the daemon log says which).
- When the chord was captured but `config.json` could not be written (a
  read-only data directory, a full disk), the TUI shows
  `Hotkey capture failed: the chord was captured but could not be saved to
  config.json` and keeps the row as it is; the chord still works until the
  daemon reloads (its log says `config.json could not be saved`).
- `Esc` that reaches the TUI itself (outside the grab) ends the wait with
  `Hotkey capture failed: cancelled`.
- A daemon older than this command answers `err: unknown command`; the TUI
  reports `Hotkey capture failed: the running daemon is too old for hotkey
  capture (learn-hotkey) - restart it after upgrading`. Such a daemon also
  writes no status file; a capture that watches only `hotkey_ptt` ends with
  `Hotkey capture failed: no chord captured (pressing the current hotkey
  again changes nothing)`.
**Press-to-capture for every chord, test it, and the conflict warning (issue
#85).** The *Capture Hotkey* row exists under every chord setting the *Hotkeys*
group exposes - `hotkey_ptt`, `hotkey_handsfree`, `hotkey_cancel`,
`hotkey_command`, `hotkey_paste_last` - with the same Idle / Waiting /
Learned / Failed states and the same Esc-cancels rule as above; the status
line counts the daemon's learn budget down ("Press the new hotkey (7 s left);
Esc cancels; a modifier held 600 ms binds"). The command the TUI sends names
the chord key (`learn-hotkey hotkey_cancel`), and the daemon saves a captured
chord under exactly that key (so a captured cancel chord replaces `Escape`).
Two limits follow from learn mode itself: Escape always cancels a capture, so
the cancel chord cannot be captured as Escape (type it instead), and a chord
whose key name the binding parser does not accept cannot be captured either -
the parser takes named keys, F1-F24 and `0x..` codes. A captured letter is
therefore STORED as its code (`"hotkey_ptt": "Ctrl+0x4b"` for Ctrl+K), which
is also what the settings editor starts from and what must be typed by hand;
everything you read - the chord's row, the capture row, the status line, the
conflict warning and the setup output - shows it by its key names (`Ctrl+K`).

*Shadowing warning.* Before the daemon saves a captured chord it checks it
against every other binding with one rule: the same main key(s) and a subset
or superset of the modifiers (Ctrl+F13 shadows Ctrl+Shift+F13, and
Ctrl+Shift+F13 shadows Ctrl+F13; `Ctrl` shadows `Ctrl+Shift`), against the
chords the daemon is really bound to (an empty `hotkey_ptt` still counts
through the legacy Right Alt key). The two Alt keys are one family next to a
main key (`Alt+K` and `LeftAlt+K` are the same chord) but different keys for a
modifier-only chord: Left Alt never shadows Right Alt. A shadowing chord is
NOT saved; the status line reads `<chord> shadows <other binding>
(<its chord>) - Enter keeps it, Esc cancels`. Enter writes the chord into the
settings like a typed edit (F2 then saves it and SIGHUPs the daemon, which
applies hot keys live); Esc keeps the previous chord.

*Test chord.* The *Test Chord* row under each chord asks the daemon
(`test-hotkey <key>`, answered synchronously over the trigger socket with a
fixed vocabulary) whether every planned X11 grab of the chord is installed,
then watches for the chord to fire on the daemon's own event path for 5 s:
- `grabbed and ready` - every grab variant is installed;
- `conflicts with another app on <key>` - another client owns a grab of
  `<key>` (the same fact the daemon log reports as "skipped conflicting grab
  variants"), so the chord fires only partially or not at all;
- `not grabbed (another app may own it, or the layout lacks the key)`.
Press the chord while the status line shows the countdown: the chord's action
does not run during a test (the daemon consumes the event), and the result is
`The chord fired` or `The chord was not seen - press it within seconds of
Enter, or try again`. Esc ends the TUI's wait; the daemon keeps the test for
the rest of its 5 s window on its own clock (after the window nothing is
consumed and nothing stays grabbed, whether or not a client is polling), and
starting a test of another chord ends it at once. The cancel chord is grabbed
only while dictating (the engine arms it), so its grab state while idle reads
`grabbed only while dictating - press it anyway` - the daemon arms its grab for
the test's window, so pressing it fires.

*Setup.* `local-wisper-flow setup` offers the same capture as option 3 (or 4
when a key is already set) of step 2: "Press a key combination to capture
it". It asks the running daemon, shows the captured chord, prints the same
shadowing warning (keep or cancel), saves a kept chord through the normal
config path and reloads the daemon, then runs the chord test and prints
`the chord fired` or `the chord was not seen`. The menu's `current:` line names
the chord push-to-talk is bound to right now and is offered again after a
capture. A daemon that predates this
command answers `err: unknown command`, reported as "daemon too old for chord
capture / testing - restart it after upgrading".

Known limits: Ubuntu 24.04 on amd64 and arm64 only; on Wayland the default
path is the `--trigger` toggle (bind a desktop shortcut to it) - hold-to-talk
needs the opt-in evdev backend (input group); single-language dictation
English-first (see docs/UBUNTU_PROD_SPEC.md section 9).

**Install and upgrade.** `sudo apt install ./local-wisper-flow_<version>_amd64.deb`
installs the daemon, the CLI/TUI and a per-user systemd unit (enable it with
`local-wisper-flow autostart enable`). Upgrading the package restarts a daemon
that is running under that unit automatically whenever the user's systemd
manager is reachable from the package's postinst; otherwise the daemon keeps
the previous build until you run `systemctl --user restart
localwisperflow.service` (the daemon also logs that hint in `lwf.log` on its
next reload).

## Windows build notes (integrated desktop release is not yet available)

The Windows GUI host and installer are currently parked while GUI integration
is completed. The commands below are retained as maintainer build notes; they
are not a verified end-user installation path. See [Deployment](DEPLOYMENT.md)
and the Windows manual test checklist.

```sh
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

## Models

| Model | Used for | Where configured |
|---|---|---|
| Whisper `ggml` (e.g. ggml-base.en.bin) | speech-to-text | `whisper_model_path` |
| Qwen2.5 1.5B Instruct GGUF | cleanup LLM | `llm_model_path` |
| silero_vad.onnx | silence gating | data dir `models/` (overrides the packaged fallback) |

The Linux production `.deb` includes the pinned Silero VAD v6.3 model and
ONNX Runtime shared library. A user-managed `models/silero_vad.onnx` takes
precedence; otherwise the daemon loads the packaged model beside its
executable. Whisper and Qwen model weights are not bundled: the onboarding
wizard downloads them on first run with SHA-256 verification when the
catalog entry carries a known hash (unverified entries warn in the UI).

## First run

The wizard walks through the hotkey, the whisper model and the cleanup LLM.
The redesigned web GUI exposes the main settings areas (Home, Speech,
Cloud, Cleanup, History, Dictionary, Snippets, Profiles, Insights, Privacy,
About — Playground stays hash-only). The GUI is browser-tested; its native
Windows WebView2 host is not yet part of a published desktop release.
On Ubuntu, use the Linux TUI for daemon-owned settings. Exceptions:
the Linux-daemon keys (`hotkey_keysym`, `hotkey_evdev_enabled`,
`daemon_toasts`, `double_tap_handsfree`) stay in the TUI, `hotkey_code` (the
legacy Windows vkey fallback) is engine/TUI-owned — the web GUI captures
hotkey strings, and the remote-engine keys are reserved (see the settings
reference below). Dictation starts immediately with local Whisper; cloud STT
stays off until you opt in.

## Hotkeys (config keys)

| Key | Default | Purpose |
|---|---|---|
| `hotkey_ptt` | (wizard-set) | press-to-talk |
| `hotkey_handsfree` | (empty) | toggle hands-free mode |
| `hotkey_cancel` | `Escape` | cancel the running dictation |
| `hotkey_command` | (empty) | command mode on selected text |
| `hotkey_paste_last` | (empty) | paste the last transcript |

Values follow the engine's hotkey grammar (`HotkeyBinding::Parse`): chord
tokens joined with `+`, no spaces inside a token, case-insensitive —
`RightAlt`, `Ctrl+Win`, `F5`, or a `0xNN` virtual-key code. Single letters
are not tokens; an unparseable value is dropped at startup (log warning)
and the legacy `hotkey_code` binding stays live.

## Settings reference

The full schema with defaults lives in `SettingsStore::BuildSchema()`
(src/core/SettingsStore.cpp); keys are additive-only across releases and
unknown keys are preserved on save. The important rows:

| Key | Default | Meaning |
|---|---|---|
| `hotkey_code` | 165 | legacy vkey fallback when a hotkey string is unset (165 = Right Alt; TUI "Advanced" only — the web GUI captures hotkey strings) |
| `dictation_enabled` | true | master dictation toggle — off stops all triggering (web GUI: Home) |
| `double_tap_window_ms` | 400 | double-tap detection window |
| `min_hold_ms` | 250 | shortest hold treated as dictation |
| `max_recording_ms` | 30000 | hard recording cap |
| `hands_free_silence_ms` | 1500 | silence that ends a hands-free utterance |
| `release_hangover_ms` | 200 | mic tail kept after key release so the utterance's last syllable is not clipped (0 = stop immediately) |
| `preroll_enabled` | false | opt-in pre-roll buffer — the mic stays open between dictations and the last `preroll_ms` of pre-press audio is prepended to the next session, so speech that starts as the key goes down survives (in-memory only, never written to disk) |
| `preroll_ms` | 350 | pre-roll window in ms (0–1000; 0 disables the ring and keeps the mic closed between sessions) |
| `silence_trim_enabled` | false | trim leading/trailing silence from the audio handed to STT, sliced at the recorded VAD speech boundaries (opt-in; the too-short gates and quiet-speech ratio still run on the raw recording) |
| `silence_trim_pad_ms` | 150 | head/tail padding kept around the VAD speech span when `silence_trim_enabled` is on (0-500) |
| `avoid_altgr_conflict` | true | keep shortcuts off AltGr chords |
| `whisper_model_path` | `ggml-base.en.bin` | local STT model |
| `whisper_language` | `auto` | local whisper language |
| `vad_threshold` | 0.6 | Silero VAD speech threshold |
| `noise_suppression_enabled` | false | opt-in local noise suppression on the capture stream, before VAD and STT: overlap-add spectral subtraction with a running noise-floor estimate (in-repo DSP, no vendored model — see `Noise suppression and AGC (opt-in)` below); off by default, benchmarked in `lwf-dsp-bench` before it is ever enabled by default |
| `noise_suppression_strength` | 60 | suppression strength 0-100 (overestimation factor and spectral gain floor derive from it) |
| `agc_enabled` | false | opt-in automatic gain control on the capture stream: slow bounded amplification of quiet speech (gain in [1, 8], never attenuates, silence-safe, clip-clamped); distinct from `quiet_speech_boost`, which normalizes the finished STT buffer post-hoc |
| `mic_device` | (empty) | capture device name — empty = system default (web GUI: Speech; the Linux settings TUI has a device picker — a change applies at the next dictation; the Windows app reads it once at startup) |
| `quiet_speech_boost` | false | extra gain for quiet speech (web GUI: Speech) |
| `llm_model_path` | (empty) | cleanup LLM model; empty disables cleanup |
| `cleanup_enabled` | true | LLM cleanup of dictated text |
| `cleanup_min_words` | 4 | skip cleanup below this word count |
| `cleanup_timeout_ms` | 2000 | give up on cleanup after this long |
| `spoken_commands_aggressive` | false | rewrite commands inside sentences |
| `dictionary_fuzzy` | true | fuzzy matching for personal-dictionary triggers (web GUI: Dictionary) |
| `snippet_mode` | `whole` | snippet expansion: `whole` replaces the full spoken phrase; `contains` expands triggers inline after whole words |
| `command_timeout_ms` | 8000 | budget for command-mode LLM edits |
| `use_remote` | false | reserved — the gRPC client was removed (issue #42); a future remote engine would reintroduce it under TLS with proper limits; hidden in both GUIs |
| `remote_endpoint` | `localhost:50051` | reserved — gRPC target for a future remote engine (the gRPC client was removed, issue #42) |
| `stt_provider` | `local` | `local` keeps Whisper on-device; `gnani`, `elevenlabs`, or `muse` route through cloud STT |
| `stt_consent_accepted` | false | consent gate for cloud STT; cloud stays off until accepted (Settings > Cloud) |
| `stt_cloud_dictionary_off` | false | opt-out (issue #40): stop attaching personal-dictionary terms to cloud STT requests — audio still goes; applies after restart (web GUI: Cloud) |
| `stt_language` | `indic-auto` | provider-neutral language hint: ISO code or comma list; per-provider mapping in docs/STT_CLOUD.md |
| `stt_timeout_ms` | 15000 | per-request cloud timeout (failures fall back to local) |
| `stt_max_clips` | 40 | cloud request budget per dictation (30 s clips, Gnani/ElevenLabs; Muse uses one request up to 10 min); audio past the budget fails over to local instead of returning truncated text |
| `inject_delay_ms` | 0 | extra delay before paste for slow apps |
| `clipboard_restore_delay_ms` | 1500 | on X11 an upper bound: the previous text clipboard goes back as soon as the pasting app has requested the dictation and gone quiet (never earlier than 300 ms after the paste), at the latest after this delay; the timed restore remains only for the xclip fallback (no display, X error, text above the in-process cap); 250-10000 ms |
| `streaming_stt` | true | commit long dictations in segments at pauses |
| `streaming_min_segment_ms` | 3000 | minimum audio before a segment may commit |
| `streaming_pause_ms` | 700 | pause length that commits a segment |
| `sound_enabled` | true | tone feedback |
| `sound_volume` | 0.3 | tone volume |
| `history_enabled` | true | keep a local history of transcripts |
| `keep_raw_in_history` | false | also store the raw (pre-cleanup) transcript (web GUI: History) |
| `history_max_entries` | 1000 | history entry cap (web GUI: History) |
| `history_max_age_days` | 90 | prune history entries older than this (web GUI: History) |
| `debug_log_transcripts` | false | WARNING: write dictated text to the local log |

App-specific behavior (paste chord, tone profile) lives in `app_profiles.json` in
the data dir; dictionary and snippets in `dictionary.json` / `snippets.json`; history in
`history.jsonl`.

## Per-application profiles on Linux

Issue #87: on X11 the daemon reads the focused window's `WM_CLASS` (its instance
and class names) and resolves it against `app_profiles.json` in the data dir. A
matching profile changes three things for that dictation:

| Profile field | Effect on Linux |
|---|---|
| `paste_chord` | The chord the injector presses instead of its default (Ctrl+Shift+V for terminal window classes, Ctrl+V elsewhere), e.g. `ctrl+shift+v` or `ctrl+v` - the Windows vocabulary (`ctrl`, `shift`, `alt`, `insert`, `v`) minus `insert`: the dictation is placed in the clipboard only, and Shift+Insert pastes the primary selection in xterm-like terminals, so `shift+insert` is refused with a warning rather than pasting your last mouse selection. Any other unknown chord falls back to the default with a warning, logged once per profile. The warning needs a selected profile with a written chord; on Wayland, where the window class is never read, that takes a `process` regex that matches the empty string (see below). **Omit `paste_chord` to keep the terminal-aware default**: a profile that does not name a chord has no preference, so a terminal still gets Ctrl+Shift+V; only a chord you write (`ctrl+v` included) overrides it. |
| `newline_policy` | `keep` (default) delivers line breaks as text; `join` replaces them with spaces so the dictation is one line - for terminals that would run each pasted line, or apps that treat a pasted line break as Enter. |
| `prompt_addendum`, `casual`, `trailing_period`, `use_llm` | The LLM cleanup prompt for that app (its instructions are appended to the base prompt); `use_llm: false` skips the model for that app. |

To name an app, run `xprop WM_CLASS` and click its window:
`WM_CLASS(STRING) = "gnome-terminal-server", "Gnome-terminal"` - the instance
first, the class second. A rule's `process` regex matches either field
(unanchored, case-insensitive), so `"process": "gnome-terminal"` matches both.
The window title is not read on Linux; `title_contains` and `title_regex` rules
never match there.

```json
{
  "rules": [
    {"match": {"process": "kitty|gnome-terminal|alacritty"}, "profile": "terminal"},
    {"match": {"process": "slack|discord"}, "profile": "chat"}
  ],
  "profiles": {
    "terminal": {"paste_chord": "ctrl+shift+v", "newline_policy": "join", "use_llm": false},
    "chat": {"prompt_addendum": "This is a casual chat message. Keep it short.",
             "casual": true, "trailing_period": false}
  }
}
```

Without `app_profiles.json` the built-in profiles apply their cleanup
instructions only (their paste chords are Windows defaults), so out of the box
terminals still get Ctrl+Shift+V and everything else Ctrl+V. The `default`
profile never changes the paste chord, even when a rule selects it - point the
rule at another profile instead. Its other fields (`newline_policy`, `use_llm`,
`prompt_addendum`) do apply to every window, so they are a global switch.
`app_profiles.json` is read at daemon start; restart the daemon after editing
it. On Wayland (and on a headless session) the window class is read as empty,
so per-app profiles are not applied: no rule matches unless its `process`
regex matches the empty string (`.*`, `^$`) - such a rule then selects its
profile for every dictation, which makes it a global profile (the daemon logs
at startup that per-app profiles are not applied on this session).

## Noise suppression and AGC (opt-in)

Issue #50: fans, keyboards and distant mics hurt accuracy, so there is an optional local
DSP stage (`src/audio/Dsp.h`, wired into `DictationEngine::OnAudioChunk`) that runs on the
capture stream **before VAD scoring and STT-bound accumulation**. It is entirely
in-repo signal math - a 512-sample-frame (32 ms) FFT spectral-subtraction suppressor
with a running noise-floor estimate plus a slow bounded AGC - no vendored model, no
network, no file writes, no locks in the per-callback path. Three settings rows control
it (`noise_suppression_enabled`, `noise_suppression_strength`, `agc_enabled`), all off
by default; the Linux settings TUI lists them under Speech & STT.

What it is honest about:

- **WER is not measured here.** The issue's "done when" (measured word error rate
  improves on noisy samples) needs a labeled speech corpus and a live STT run, which
  this repo does not vendor; no WER number is claimed anywhere. `lwf-dsp-bench`
  (bench/lwf_dsp_bench.cpp, numbers in docs/BENCHMARKS.md) measures what can be
  measured offline and deterministically: SNR improvement on synthetic noisy
  speech-like signals, AGC level-riding, and per-callback latency. Verifying WER on
  real noisy speech is the documented follow-up gate for ever enabling either flag by
  default.
- **Stationary noise is the target.** Spectral subtraction suppresses what sits at a
  stable floor (fans, hum, distant room tone); sharp transient noise (keyboard clacks)
  is only partially reduced - an RNNoise-class model is the follow-up for that, and it
  was deliberately not vendored here (the repo's dependency rules forbid inventing
  vendor model data mid-feature).
- **The stage keeps the sample count one-to-one** (a bounded 16 ms emission lag, and
  the classic session-end flush drains it), so the tone-window trim and every other
  raw-sample-space bookkeeping invariant keeps holding on the processed stream; the
  engine pads the rolling-capture tone masks by one frame for the same reason.

## Cloud speech-to-text (opt-in)

Dictation stays on-device by default. Three opt-in cloud providers are available behind
Settings > Cloud, each gated by an explicit consent flag plus an API key that only ever
comes from the environment - never from config.json, and never written to logs:

| Provider | `stt_provider` | Key environment variable | Contract |
|---|---|---|---|
| Gnani Prisma | `gnani` | `GNANI_API_KEY` | `api.vachana.ai` STT v3 |
| ElevenLabs Scribe | `elevenlabs` | `ELEVENLABS_API_KEY` | `api.elevenlabs.io/v1/speech-to-text` |
| Meta Muse Voice | `muse` | `META_MODEL_API_KEY` | `api.meta.ai/v1/asr/transcribe` |

When a cloud request fails - auth, rate limit, timeout, network, malformed response, clip
budget exceeded - that utterance falls back to local Whisper; local is never upgraded to
cloud mid-utterance.
Audio is encoded in memory and never touches disk; logs carry provider, request id,
status, error category, byte counts and latency only. Before trusting a cloud path, run
the first live dictation on a machine with a real key and check it against the
contract (docs/STT_CLOUD.md) - the request shapes
are vendor-verified from documentation but not yet exercised against the live endpoints.

What leaves the machine is audio **plus, by default, the words in your personal
dictionary** (up to 200 terms, provider-filtered) sent as recognition hints -
Gnani and ElevenLabs attach them as `keyterms` fields, Muse as a `keywords` array -
so names and internal terms reach the provider together with the recording. Set
`stt_cloud_dictionary_off` (Settings > Cloud in the web GUI; the TUI lists it under
Speech & STT) to send audio only; the default `false` keeps the pre-existing request
shape for existing installs, and the consent notices above now name the dictionary
instead of claiming recordings-only. Excluding the terms does not change local
dictionary behavior - recognition of those terms may be less accurate in the cloud
transcript. Dictionary contents are never written to logs.

## Troubleshooting

- **Microphone blocked**: if the level meter stays empty, the app may lack mic
  permission, or the device is exclusive-mode capture. Pick another input in
  the Linux settings TUI's device picker (it carries a live level meter) or
  set `mic_device` — empty = system default — in Settings > Speech: the Linux
  daemon applies the change at the next dictation; the Windows app reads the
  capture device once at startup, so it needs a restart.
- **Admin (elevated) apps ignore injection on Windows**: UIPI blocks synthetic
  input into higher-integrity windows. Run the app elevated to dictate there.
- **Linux focus protection is UID-based**: it blocks injection into windows
  owned by another user, but cannot identify a `sudo` password prompt inside
  a terminal owned by your current user. Cancel/leave the password prompt
  before dictating; do not rely on the focus guard to protect that case.
- **Slow STT**: pick a smaller whisper model; keep `cleanup` off on weak
  machines; check `debug_log_transcripts` stays off.
- **AltGr characters**: enable `avoid_altgr_conflict` so the dictation hotkey
  never swallows AltGr chords.
- **Paste chords**: some apps need a custom paste chord - set it per app in
  `app_profiles.json` (on Linux see [Per-application profiles](#per-application-profiles-on-linux);
  terminals get Ctrl+Shift+V by default).

## Privacy

No telemetry. No network calls except explicit model downloads and, if and
only if you enable a cloud provider, that provider's transcription requests -
audio plus your personal-dictionary terms unless `stt_cloud_dictionary_off` is set
(consent + API key required). Transcripts stay on disk only if history is
enabled; `debug_log_transcripts` writes text to the log and the UI warns when
it is on. On Linux, `strace` evidence shows zero network syscalls for every
command except `model install`/`setup`, which contact exactly the pinned
model host (huggingface.co) - see docs/agent-ops/ (FR-03); `report` redacts
transcript text from the log tail before writing anything (FR-14).

## Model license notes

whisper.cpp models are distributed under their own licenses (check the model
page before bundling); Qwen2.5 GGUF follows the Qwen license. The Linux
production `.deb` bundles the Silero VAD v6.3 model under its upstream MIT
license and the ONNX Runtime shared library (see `NOTICE.md`). Whisper and
Qwen model weights remain downloaded separately.

## Documentation

The `docs/` directory contains architecture notes, speech-provider details,
build notes, and operational guidance. See [`NOTICE.md`](NOTICE.md) for
third-party component and model notices.

## Project governance

- [Project charter: WisperFlow Launchpad](docs/PROJECT_CHARTER.md)
- [Contributing guidelines](CONTRIBUTING.md)
- [Support guide](SUPPORT.md)
- [Security policy and private vulnerability reporting](SECURITY.md)

## License

This project is licensed under the **MIT License**. You may use, modify,
distribute, and sublicense the project in accordance with the terms in
[`LICENSE`](LICENSE). Third-party dependencies, model weights, datasets, and
other bundled assets may be governed by separate licenses; see their
respective notices and terms.

## Repository metadata, releases, and deployment

- [GitHub About description and topic tags](.github/REPOSITORY_METADATA.md)
- [Release process](RELEASE.md) · [Changelog](CHANGELOG.md)
- [Deployment guide](DEPLOYMENT.md)
- [CI workflow](.github/workflows/) · [Release workflow](.github/workflows/release.yml)
- [Dependency update automation](.github/dependabot.yml)
