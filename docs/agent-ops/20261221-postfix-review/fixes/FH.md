# FH fix report — main wiring + CMake cluster (post-fix wave, 2026-12-21)

Agent: FH (post-fix wave). Files touched (all within the assigned ownership,
plus one justified deviation — see "Deviations"): `src/main.cpp`,
`CMakeLists.txt`, `src/audio/{MiniaudioCapture.h,MiniaudioCapture.cpp,
TonePlayer.h,TonePlayer.cpp}` (deviation, required by fix 2 and fully
compile-verified). Nothing committed; tree left dirty for the orchestrator.
No builds or ctest were run (concurrent-edit rule) — verification is the
allowed single-TU syntax checks plus a /tmp-sandbox CMake configure (below).

## Fix 1 — FA's three main.cpp patches (W08-3, W08-4, W08-8/U5)

### W08-3 — `report --out=FILE` silently ignored; stray positionals dropped
Root cause: the dispatcher's argv loop (old src/main.cpp:1340-1352) matched
only the exact token `--out`, so `--out=FILE` and unknown arguments were
silently dropped and the report went to the default path with exit 0.
Fix (applied verbatim from FA.md): `src/main.cpp:1477-1496` — the dispatcher
now builds `argv[2..]` and delegates to `lwf::cli::ParseReportArgs`
(StatusCommand.h:88); a non-empty `.error` prints the helper's usage line and
exits 2; otherwise `ReportMain(parsed.out_path)`. FA's helper already pins
`--out FILE`, `--out=FILE`, last-wins, and rejection of everything else.

### W08-4 — `model install --yes` undocumented and position-fragile
Root cause: the dispatcher took NAME positionally at argv[3] and scanned only
argv[4..] for `--yes`, so `model install --yes NAME` parsed name="--yes" and
died as "unknown model: --yes"; `--yes` was in no usage/help line.
Fix (applied verbatim from FA.md, plus the two follow-ups FA listed):
`src/main.cpp:1502-1518` — `model install` now requires only `argc >= 3`,
builds `argv[3..]` and delegates to `lwf::cli::model::ParseInstallArgs`
(ModelCommand.h:62); bare `model install` also reaches the helper and prints
its usage, exit 2. Usage line updated at `src/main.cpp:1538-1539`
(`model install [--yes] NAME | model list | model remove NAME`) and the
`--help` model line at `src/main.cpp:1585`
(`model install [--yes] NAME | list | remove NAME`). No test or script pins
the old strings (grep-verified; FA's tests pin the helper, not the dispatcher).

### W08-8/U5 — `autostart enable|disable/status` exited 0 on NotSupported
Root cause: the dispatcher mapped only `Kind::Error` to exit 1
(old src/main.cpp:1386/1391/1396), so partial enablement (unit written,
systemctl missing) exited 0 like success.
Fix (FA's exact one-line mapping, all three actions): `src/main.cpp:1533-1556`
— `return r.kind == lwf::cli::autostart::Kind::Ok ? 0 : 1;` x3, with a
comment naming the W08-8 rationale. Verified against Autostart.cpp:384-447:
`Status()` returns `Kind::Ok` for every determinable state ("disabled (no
unit file)", enabled, present-but-not-enabled) and `NotSupported` only for
unqueryable ones — so `status` keeps exit 0 for determinable states exactly
as W08-8's suggested fix requires, and FA's pinned
`test_cli_autostart.cpp:214-226` (Kind::NotSupported return) is unaffected.

## Fix 2 — W01-4/W08-1 tone feedback + mic_device unwired on Linux (P2)

Root cause: `engine.SetToneFeedback` was called only in the dead `#ifdef
_WIN32` half (old src/main.cpp:500); the Linux daemon constructed its engine
with no tone sink, so `sound_enabled`/`sound_volume` round-tripped and
persisted while producing no sound ever. `mic_device` had zero consumers —
`MiniaudioCapture` never set `config.capture.pDeviceID` — and the only
`IToneFeedback` implementation (`src/audio/TonePlayer.cpp`) was compiled by
no CMake target at all (dead source).

Fix (mirrors the Windows wiring, full build only):
- **Tone player wiring** — `src/main.cpp:1143-1161`: under `#ifdef
  LWF_BUILD_FULL`, when `settings.sound_enabled` the daemon constructs
  `std::unique_ptr<ToneGenerator::TonePlayer>` (declared BEFORE the engine so
  `~DictationEngine`, which holds the raw `tones_` pointer, runs first);
  `src/main.cpp:1184-1188`: `engine.SetToneFeedback(tone_player.get())`
  after the engine exists; `src/main.cpp:1385-1392`: explicit
  `tone_player->Shutdown()` right after `engine.Stop()` (worker joined, no
  Play can race — mirrors the Windows loop; `~TonePlayer` remains the
  fallback).
- **Volume** is NOT passed at construction: `DictationEngine::PlayTone`
  passes the live settings snapshot's `sound_volume` to every `Play`
  (DictationEngine.cpp:275-281), same as Windows.
- **CMake** — `CMakeLists.txt:601-618`: `src/audio/TonePlayer.cpp` added to
  the LWF_BUILD_FULL `target_sources(local-wisper-flow ...)` block next to
  `MiniaudioCapture.cpp`/`miniaudio_impl.cpp` (the only target that compiles
  MiniaudioCapture today, on both Windows and Linux — TonePlayer was in NO
  target). It needs no new glue: miniaudio_impl.cpp already provides the
  single `MINIAUDIO_IMPLEMENTATION` TU for the binary and the target already
  links `miniaudio` (CMakeLists.txt:617).
- **Gating decision** — the light build keeps compiling WITHOUT tone support:
  the `#include "audio/TonePlayer.h"` (src/main.cpp:712-715) and all wiring
  are inside `#ifdef LWF_BUILD_FULL`, the exact pattern used for the
  whisper/llama providers (`LocalWhisperProvider` et al.). TonePlayer.cpp is
  inside the same LWF_BUILD_FULL target_sources block, so the light build
  never compiles it (no miniaudio dependency). Verified: full-path and
  light-path single-TU syntax checks both clean.
- **mic_device** — the capture stack had no device-selection seam at all
  (grep-confirmed: `pDeviceID` never set anywhere), so plumbing it required
  extending the capture class, which is what fix 2(b) asked for. See
  "Deviations" for the two `src/audio` files and why they are unavoidable;
  the seam itself:
  - `src/audio/MiniaudioCapture.h:17-25` — new defaulted 3rd ctor parameter
    `const std::string& device_name = ""` (every existing call site —
    Windows main.cpp:318, setup's mic test Mains.cpp:713 — compiles
    unchanged; empty = session default = previous behavior).
  - `src/audio/MiniaudioCapture.cpp:33-79` — when a name is given, a
    temporary `ma_context` enumerates capture devices
    (`ma_context_get_devices`), the exact-name match's id is copied by value
    into the new `selected_device_` member (ids are owned by the context, so
    the copy must outlive `ma_device_init`) and set via
    `config.capture.pDeviceID`. Every miss path (no match / enumeration
    failed / context init failed) falls back to the default device WITH a
    logged warning naming the requested device, the count and the available
    names — an explicit setting is never a silent no-op. A match logs
    `capture device: <name>`.
  - `src/main.cpp:999-1002` — the daemon constructs the capture with
    `config.Store().GetString("mic_device")`; `src/main.cpp:318` does the
    same on the Windows side for parity.
- **Structural feasibility** — the Linux full-build daemon CAN host playback
  (miniaudio is already linked for capture; TonePlayer only needs the same
  header + implementation TU), so no setting is hidden and nothing needs to
  be routed through the TUI. `TonePlayer`'s no-device path is the documented
  degrade (a failed init drops that tone and retries on the next Play).

TonePlayer.h/.cpp carried two latent defects that surfaced the moment the
wiring compiled (dead source at HEAD = nothing had ever compiled it):
1. `TonePlayer() = default;` in the header made ANY constructing TU fail
   with "invalid application of 'sizeof' to incomplete type
   ToneGenerator::DeviceState" (the defaulted ctor needs to destroy the
   pimpl member on the exception path). Fixed by out-of-lining the ctor
   (`TonePlayer.h:18-24`, `TonePlayer.cpp:43`) — `~TonePlayer()` was already
   correctly out-of-line. This was caught by the single-TU check; without it
   the full build breaks.
2. `WorkerLoop` read `volume_` without the `mutex_` that `Play` writes it
   under (the review's "benign-on-x86-64 data race ... latent if revived"
   note). Fixed by snapshotting `volume` under the lock when popping the
   tone (`TonePlayer.cpp:114,126-129,140-141`) — the TU is being revived by
   this change, so the flagged race is fixed rather than carried.

## Fix 3 — W08-2 fatal daemon on capture-init failure (P2)

Root cause: old `src/main.cpp:951` constructed `MiniaudioCapture` outside any
try/catch; the ctor throws when `ma_device_init` fails (no mic, audio server
down at login), which propagated to main's "Fatal:" handler, exit 1 — while
every sibling provider (whisper, LLM, VAD) and the light build's
NullAudioCapture degrade. With autostart enabled, the unit's
Restart=on-failure + RestartSec=2 (packaging/localwisperflow.service:34-35)
turned that into a 2-second restart loop at every login.

Fix (`src/main.cpp:981-1018`): the construction is wrapped in try/catch inside
the `#ifdef LWF_BUILD_FULL` branch; on failure the daemon
- logs `audio capture init failed (E-10): <reason> - dictation offline until
  a microphone appears (local-wisper-flow doctor lists devices)`,
- notifies `ErrorCode::MicUnavailable` ("no microphone - dictation offline
  (E-10)"),
- falls back to the light build's `NullAudioCapture` (`audio_ref` rebinds to
  `null_audio`, which lives for the whole function), keeping the trigger
  socket / hotkey / status loops alive — same degradation shape as the
  whisper-missing path. `std::bad_alloc` rethrows (OOM stays fatal).
- Readiness honesty (`src/main.cpp:1222-1234`): a new branch in the
  P0-1 honest-readiness chain — engine available + hotkey present but
  capture dead → "daemon degraded: audio capture unavailable (E-10)" toast +
  log instead of the false "ready - press the hotkey and speak".

**Service file: NO change (deliberate).** With the code fix the capture-init
failure no longer exits, so the restart loop is gone at the source;
`Restart=on-failure` still does its one documented job ("a crashed daemon
comes back within the session") for genuine crashes, and a code-only fix
avoids unit-file churn in installed systems (the .deb ships this file).
`packaging/localwisperflow.service` untouched.

## Fix 4 — W08-5 TUI gate TERM (P3)

Root cause: `RunInteractive` opened the TUI on `isatty(stdin)` only; TERM was
never inspected, so TERM=dumb started a degenerate ncurses UI and an
unset/unknown TERM died inside ncurses' own error path with no app guidance.

Fix (`src/main.cpp:1420-1443`): after the isatty gate and BEFORE constructing
`TuiApp`, `TERM` is read with `std::getenv`; unset, `dumb`, or a value
starting with `unknown` prints an actionable error to stderr — names TERM
(and its value), suggests running from a real terminal or
`TERM=xterm-256color local-wisper-flow`, mentions
`local-wisper-flow status` as the no-TUI alternative and names the config
path for direct edits — and exits 2. The isatty gate and both fallback
branches (no-tty, built-without-ncurses) are unchanged. `#include <cstdlib>`
added to the Linux include block (`src/main.cpp:769`).

## Fix 5 — W07-1 LocalProviderStack missing RequestCancel (P2)

Root cause: both `LocalProviderStack` copies (src/main.cpp:151-166 Windows,
807-822 Linux) overrode only `Transcribe`/`ProcessText`; `RequestCancel`
inherited the no-op default (IInferenceProvider.h:19), so
`SttRouter::RequestCancel` (SttRouter.cpp:61-63) never reached
`LocalWhisperProvider::RequestCancel` (the R17-2 abort machinery) in either
production wiring — a cancel ran whisper_full to completion and
StreamingDictation's dtor join could block for the whole in-flight call.

Fix: `src/main.cpp:163-169` (Windows copy) and `src/main.cpp:843-849` (Linux
daemon copy) — added
`void RequestCancel() override { stt_.RequestCancel(); }`
with a comment naming the finding. The chain is now
engine/Escape or `--trigger cancel` → StreamingDictator::Cancel →
SttRouter::RequestCancel → LocalProviderStack → LocalWhisperProvider
(cancel_generation_ bump). Together with FB's engine-side checkpoint
(PostEvent Cancel → RequestCancel, W01-1) cancel is live end-to-end.
(The optional engine-side `PostEvent`→`RequestCancel` forward is FB's file
and was briefed to FB; nothing was done on my side beyond the stack.)

## Fix 6 — the four FB-contract keys: config → EngineSettings

Wiring added to the daemon's startup builder, `src/main.cpp:1131-1140`:

| Key | Schema row | EngineSettings wiring (daemon) | Windows parity |
|---|---|---|---|
| `quiet_speech_boost` | restored by FB (SettingsStore.cpp:100, Bool, default false, hot_apply=true) | `settings.quiet_speech_boost = config.Store().GetBool("quiet_speech_boost")` (src/main.cpp:1137; the field existed but no daemon path read it) | already wired (src/main.cpp:483, 596-597) |
| `command_timeout_ms` | pre-existing row (default 8000, 500..60000) | `settings.command_timeout_ms = config.Store().GetInt("command_timeout_ms")` (src/main.cpp:1138; engine clamps via ClampCommandTimeoutMs) | added to both builders (src/main.cpp:487, 598-602) |
| `dictionary_fuzzy` | pre-existing row (Bool, default true) | `settings.dictionary_fuzzy = config.Store().GetBool("dictionary_fuzzy")` (src/main.cpp:1139) | added to both builders (src/main.cpp:488, 600) |
| `debug_log_transcripts` | pre-existing row (Bool, default false) | `settings.debug_log_transcripts = config.Store().GetBool("debug_log_transcripts")` (src/main.cpp:1140) | added to both builders (src/main.cpp:489, 601-602) |

**Integration note for the orchestrator (drift, intentionally not "fixed"
here):** FB restored `quiet_speech_boost` with `hot_apply=true` ("the engine
reads it per decision from its live settings snapshot"), but the Linux
daemon builds EngineSettings only at startup — a SIGHUP reload does NOT call
`engine.SetSettings`, so the key does not actually hot-apply on the daemon
(TUI would say [applies now]). I deliberately did not add SetSettings-on-
reload: it is outside my briefed wiring, and it cannot be runtime-verified
under the no-build rule. Options, pick one: (a) rebuild EngineSettings +
`engine.SetSettings` in the daemon reload block (Windows ApplySettings
precedent, CR-005 — but note sound_enabled false→true would then ride along
while the tone player's existence is startup-fixed); (b) flip the schema row
to hot_apply=false (FB's file). The drift is also documented in a comment at
`src/main.cpp:1299-1311` and the reload log line now lists the four keys
among the NOT-applied set (`src/main.cpp:1312-1322`).

## Fix 7 — W10-3 unpinned mutable fetches on the default Linux full-build path

Root cause: R26-1/D-7 hardened only the `scripts/fetch_deps.sh` tarball
recipe; the CMake default path still resolved mutable refs — llama via
`ExternalProject_Add(URL <tag tarball>)` with no URL_HASH (old
CMakeLists.txt:436-446) and grpc via `FetchContent_Declare(GIT_TAG v1.71.0)`
(old CMakeLists.txt:542-548). A moved tag would silently change the engine
compiled into the .deb.

Fix (values taken verbatim from the fetch_deps.sh manifest — its
pinned sha256s are real downloads, never estimated):
- **llama** — `CMakeLists.txt:413-430,454-457`: when `LLAMA_URL` equals the
  default GitHub tag URL, `URL_HASH
  SHA256=7a319224f291d4c533e634aa861ed9407f5287d06424212830ff7444db5a578b`
  (the manifest's `llama-b10603.tar.gz` pin for the exact same URL) is
  appended to the ExternalProject args. A local `file://` LLAMA_URL override
  (the offline Windows/offline recipe) is EXEMPT: that recipe verifies its
  own cache tarball's hash, and a rebuilt bundle is not byte-identical to
  the GitHub archive — pinning there would break the documented offline
  path. Built as a list (`LLAMA_EP_URL_ARGS`) so the hash is dropped instead
  of passed empty (ExternalProject rejects an empty URL_HASH value).
- **grpc** — `CMakeLists.txt:559-573`: the default clone path's GIT_TAG is
  now the commit `4e9357bca1408596663a218c0c608a4c0560a867` — the same
  R26-1 commit the manifest pins (v1.71.0 is a lightweight tag, so the tag
  ref IS this commit), keeping `GIT_SHALLOW TRUE` (the object fetched is
  identical; GitHub serves depth-1 SHA fetches). The GRPC_URL doc string
  (`CMakeLists.txt:537-538`) was updated to say "the pinned v1.71.0 commit".
- Both sites carry comments naming `scripts/fetch_deps.sh` as the source of
  truth (bump = recompute there AND here).
- Scope: json/doctest/whisper/miniaudio/glfw/imgui tags are the same class
  but have NO manifest pins to copy — out of scope per fix 8's
  no-scope-creep rule (W10-3's "minimum" fix is llama + grpc).

## Fix 8 (tests) — register FB/FC regression tests

`CMakeLists.txt:372-377`: `tests/test_fix_fb.cpp` and `tests/test_fix_fc.cpp`
registered unconditionally in the Linux `target_sources(lwf_tests ...)`
block, immediately after FA's `tests/test_report_redaction.cpp` (same block
pattern). At report time `tests/test_fix_fc.cpp` already exists (FC);
`tests/test_fix_fb.cpp` is still being created by FB — CMake will fail
generation until it lands, which is the accepted pinned-names contract
(register unconditionally; they WILL exist).

## Verification (within the no-build rule)

- **Single-TU syntax checks of src/main.cpp** (`-std=c++17 -fsyntax-only
  -Wall -Wextra`, include flags replicated from the warm build's
  flags.make):
  - Before FB landed: light path showed exactly the three expected
    FB-contract drift errors (command_timeout_ms / dictionary_fuzzy /
    debug_log_transcripts not members of EngineSettings) and nothing else.
  - After FB's EngineTypes.h landed (present in the tree at the end):
    light path AND full path (with `-DLWF_BUILD_FULL=1` and the pinned
    miniaudio 0.11.25 header fetched to /tmp) both compile with ZERO
    diagnostics — this also compile-verified the tone wiring, the
    mic_device call and the 3-arg MiniaudioCapture ctor.
  - `src/audio/MiniaudioCapture.cpp`, `src/audio/TonePlayer.cpp`,
    `src/audio/miniaudio_impl.cpp` also pass the same check against real
    miniaudio 0.11.25 (this is what caught the TonePlayer pimpl ctor
    defect).
- **CMake validation**: a /tmp-sandbox copy of the repo (placeholders for
  the two FB/FC test files there only — never in the repo) configures clean
  with the edited CMakeLists.txt (`Configuring done` / `Generating done`,
  exit 0); the generated build files compile both new test sources into
  lwf_tests and TonePlayer.cpp is (correctly) absent from the light build.
- **Not done** (out of allowed scope): full build, ctest, runtime probing
  of the daemon/TUI. Live behaviors for the orchestrator to verify at the
  integration build: report `--out=FILE` exit 2 paths, `model install --yes
  NAME` in both positions, `autostart enable` exit codes with systemctl
  absent, TERM=dumb/unknown TUI refusals, E-10 degraded daemon (no mic),
  and a tone actually playing in the full build.

## Deviations from the brief (and why)

1. **`src/audio/MiniaudioCapture.h/.cpp` touched** (not in my exclusive
   file list, but not in any other cluster's list either — FB=src/core
   engine files, FC=src/core stores, FD=src/os, FE=src/ui/tui). Fix 2(b)
   says "plumb mic_device into the capture stack's device selection", and
   the capture stack had NO selection seam (pDeviceID never set anywhere,
   grep-verified) — the plumbing cannot be done from src/main.cpp alone.
   The change is a defaulted 3rd ctor parameter + the resolution block; all
   pre-existing call sites compile unchanged (default ""), "" behaves
   exactly as before, and a miss falls back with a logged warning.
2. **`src/audio/TonePlayer.h/.cpp` touched** (same ownership situation).
   Fix 2(a) wires the player and the CMake side compiles it; the header's
   defaulted ctor made every consumer TU fail to compile (incomplete-pimpl
   destruction) — dead source at HEAD, first caught by my syntax check —
   and the revived TU would have carried the review-flagged volume_ data
   race. Both are fixed minimally (out-of-line ctor; volume snapshot under
   the lock).
3. **Reload-block comment + log line extended** (src/main.cpp:1299-1322)
   beyond the letter of the fixes: the four wired keys are now listed among
   the daemon's NOT-applied-on-reload set and the quiet_speech_boost
   hot_apply drift is named in place, pointing at this report. The reload
   code itself is unchanged.
4. **Usage/help line wording** for `model` ("install [--yes] NAME | list |
   remove NAME" instead of FA's minimal "[--yes] insertion"): FA's note
   said "consider adding [--yes]" — no test or script pins either string
   (grep-verified), and the explicit form removes the ambiguous `[NAME]`.

## Files changed (summary)

| File | Delta | What |
|---|---|---|
| src/main.cpp | +211/-20 | FA patches 1-3; W07-1 both stacks; W08-2 degrade + readiness branch; W08-1 tone/mic wiring + mic_device; W08-5 TERM gate; four FB-contract keys; reload comment/log drift note |
| CMakeLists.txt | +46 | W10-3 llama URL_HASH + grpc commit pin; TonePlayer.cpp into the full-build target; test_fix_fb/test_fix_fc registration |
| src/audio/MiniaudioCapture.h/.cpp | +67 | optional device-name ctor param (mic_device seam), exact-match resolution + logged fallbacks |
| src/audio/TonePlayer.h/.cpp | +12/-3 | out-of-line pimpl ctor (compile-blocking defect), volume_ data-race fix |

`packaging/*`: read, NOT modified (reasoning under Fix 3).
