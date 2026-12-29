#pragma once

// `local-wisper-flow doctor` (P2-3, FR-13). Every check is a small pure
// function of gathered inputs (DoctorInputs) so the whole diagnosis is
// unit-testable headless; DoctorMain() only collects real inputs (config,
// session, file system) and prints. Exit 0 iff every REQUIRED check passes -
// advisory rows (toasts, clipboard tool, evdev) can be red without failing
// doctor, because dictation still works without them.

#include "cli/DaemonStatus.h"
#include "cli/E2eDictation.h"
#include "os/LinuxPlatform.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lwf::cli {

// Issue #88 (part 2b): `doctor --e2e`. Opt-in because it records audio: the
// daemon runs one guided dictation as a dry run and doctor reads back a
// word count (cli/E2eDictation.h). The parse is pure - pinned by tests -
// and the glue (main) only prints the usage line it fills.
struct DoctorArgs {
    bool e2e = false;
    std::string error;  // usage line when an argument was not understood
};
DoctorArgs ParseDoctorArgs(const std::vector<std::string>& args);

// Issue #88 (part 2a): one model load check - what happened when this
// binary tried to LOAD a model file through the daemon's own factory, as
// opposed to the file being present. Deliberately carries no message
// string: the factories throw path-bearing exception text, and a verdict
// that cannot hold that text cannot render it either. The row's wording
// comes from a fixed vocabulary (Diagnose), never from a loader.
struct LoadProbe {
    enum class State {
        NotRun,  // this surface did not load (the report must stay fast)
        Loaded,
        MissingFile,
        UnreadableFile,
        Rejected,     // the factory threw after being handed a readable file
        OutOfMemory,  // the factory threw std::bad_alloc
    };
    State state = State::NotRun;
    std::uint64_t ms = 0;  // wall time of the load (Loaded only)
};

// The file triage the gatherer reads from the file system before any
// factory runs, so the row can name "missing" and "unreadable" without
// guessing from a loader's exception.
enum class ModelFileState { Present, Missing, Unreadable };

struct CheckResult {
    std::string name;        // "speech model"
    bool ok = false;
    bool required = false;   // gates the exit code
    // U6 (2026-12-21 review): a row that reports a STATE, not a check
    // (session, systemd manager, daemon). Informational rows render as
    // " [info]" and never count as red - a dead daemon printed green
    // "[ok]" before, exactly the wrong signal.
    bool informational = false;
    // #88 (review round 2): "(optional)" names a feature dictation works
    // without (toasts, clipboard tool, evdev, TERM). The daemon (live) row
    // for a daemon that is UP but cannot report is advisory-red too, yet
    // there the suffix reads as "verifying the live daemon is optional" -
    // the opposite of the warning. False suppresses the suffix; the default
    // keeps every other advisory row byte-identical.
    bool optional_suffix = true;
    std::string detail;      // "present, sha256 verified (148 MB)"
    std::string fix;         // one exact fix command, empty when ok
    std::string catalog_id;  // "E-02" when a catalog row backs this state
};

// Everything a check may need; tests construct this directly.
struct DoctorInputs {
    lwf::linuxplatform::Session session = lwf::linuxplatform::Session::Headless;
    lwf::linuxplatform::Capabilities caps;
    bool evdev_enabled = false;       // user explicitly opted into the evdev backend
    bool build_has_engine = false;      // LWF_BUILD_FULL in this binary
    bool build_has_capture = false;    // full build has real audio capture
    std::string model_path;            // resolved whisper model path
    bool model_exists = false;
    std::string model_expected_sha;    // pin from models.json ("" = unpinned)
    std::string model_actual_sha;      // computed hash ("" = not computed)
    std::uint64_t model_size_bytes = 0;
    bool build_has_vad = false;          // compiled with ONNX Runtime + Silero provider (LWF_HAVE_VAD)
    bool vad_model_present = false;      // data-dir copy or packaged model beside executable
    // Issue #88 (part 2a): the load verdicts behind the "model" and "vad"
    // rows. Filled only by a FULL build's doctor (DoctorMain); the report
    // leaves them NotRun and the rows say so. `build_has_vad` is
    // LWF_HAVE_VAD in this binary (a light build never has it).
    LoadProbe model_load;
    LoadProbe vad_load;
    std::string data_dir;
    std::string config_path;
    bool config_ok = false;            // parsed without corruption
    bool config_exists = false;
    // U3 (2026-12-21 review): a .bad from an EARLIER run's quarantine (the
    // corrupt config.json renamed aside). With no config.json beside it the
    // load silently falls back to defaults - the row must still tell the
    // user their settings sit in the .bad file instead of reading as a
    // fresh install.
    bool config_bad_exists = false;
    std::string clipboard_tool;        // "xclip" / "wl-paste" / ""
    bool toasts_available = false;
    bool systemd_user = false;         // user manager reachable
    bool autostart_unit_exists = false;
    int daemon_pid = 0;                // 0 = not running
    // Real filesystem state the permission check needs (kept as strings so
    // the pure layer stays testable): "0700"-style octal of dir + config.
    std::string data_dir_mode;        // "" when the dir does not exist
    std::string config_mode;           // "" when the file does not exist
    bool sound_cards_present = false; // /proc/asound/cards lists hardware
    // #30 (mic device selection): the configured mic_device ("" = the session
    // default, always OK) and the enumerated capture device names. The pure
    // layer only compares strings - the CLI mains read mic_device from the
    // config in every build, but only the enumeration is FULL-gated (it
    // goes through miniaudio): a light build still fills mic_device and
    // leaves capture_devices empty, and Diagnose skips these rows on the
    // capture flag - the E-01 microphone row already reports the missing
    // capture support.
    std::string mic_device;
    std::vector<std::string> capture_devices;
    // Issue #55: the honest cloud STT verdict, gathered from the config +
    // environment ("" stt_provider = not gathered, i.e. no cloud row at
    // all - the default local daemon is offline by design and has nothing
    // to check). The daemon only routes cloud when the build carries the
    // libcurl transport (LWF_HAVE_CURL), consent is recorded and the
    // provider's key is in the environment; anything else routes local.
    std::string stt_provider;
    bool stt_consent = false;
    bool stt_api_key_present = false;
    bool build_has_curl = false;
    // U10 (2026-12-21 review, cheap rows): $TERM ("" when unset) for the
    // settings-TUI cold-open row.
    std::string term;
    // U10 (2026-12-21 review): the autostart enabled-state from
    // `systemctl --user is-enabled` ("enabled" / "disabled"), "" when not
    // gathered (the report deliberately skips the probe to stay fast) or
    // not determinable. Lets the doctor rows report drift: a unit that is
    // present but disabled, or enabled while the daemon is dead.
    std::string autostart_state;
    // Issue #88 (part 1): the live daemon probe over the trigger socket.
    // `status` is set only when the running daemon answered with a line
    // ParseDaemonStatus accepts (outcome Answered). Otherwise `outcome`
    // says what the probe found, so the "daemon (live)" row can tell "no
    // daemon" (Unreachable - nothing accepted the connection) from "a daemon
    // that cannot report" (NoStatus - too old, stalled, or an unreadable
    // line; `error` carries the reply verbatim). NotRun: this surface did
    // not probe (the report), which must never read as "not running".
    enum class DaemonProbe { NotRun, Unreachable, NoStatus, Answered };
    struct DaemonProbeResult {
        DaemonProbe outcome = DaemonProbe::NotRun;
        std::string error;  // NoStatus: the daemon's reply or the client's reason
        std::optional<lwf::cli::trigger::DaemonStatus> status;
    };
    DaemonProbeResult daemon_probe;
    // Issue #88 (part 2b): the verdict of `doctor --e2e`'s one guided
    // dictation through the live daemon. NotRun on every surface that did
    // not ask for it (plain doctor, the report); then the row is
    // informational and never gates. Any other outcome makes the row
    // required. The probe holds an outcome, two counts and - for the one
    // reply doctor cannot classify - the daemon's raw reply: a transcript
    // has nowhere to live in it.
    e2e::Probe e2e;
};

// Issue #88 (part 2a): the no-double-load rule. Which models the RUNNING
// daemon already holds, read from its status line alone: engine=ready means
// its speech model is loaded, vad=active means its VAD is. DoctorMain asks
// this before loading anything, so a daemon that is already dictating never
// forces a second (multi-second, memory-doubling) load of the same model;
// Diagnose asks the same function, so the row and the skipped load can
// never disagree. Any probe that did not answer loads nothing to delegate.
struct DaemonLoadedModels {
    bool speech_model = false;
    bool vad = false;
};
DaemonLoadedModels WhatTheDaemonLoaded(const DoctorInputs::DaemonProbeResult& probe);

// The diagnosis (pure). Order is the printed order.
std::vector<CheckResult> Diagnose(const DoctorInputs& in);

// True iff every required check passed - the exit code contract (FR-13).
bool AllRequiredPass(const std::vector<CheckResult>& results);

// One line per check: " [ok]/[FAIL]/[warn]/[info] name: detail". A failing
// required row is [FAIL] and gates the exit code; a failing advisory row is
// [warn] and marked "(optional)" unless the row opts out (optional_suffix);
// a state row (session, systemd manager, daemon) is [info]. When a failing
// row has a fix it gets a "fix:" line, suffixed with the decoded catalog
// message when the row carries an E-code (U6/U7, 2026-12-21 review). Pure -
// pinned by tests.
std::vector<std::string> FormatChecks(const std::vector<CheckResult>& results);

// Collects the real inputs (config, session, models.json pin, hashes) and
// prints the diagnosis; returns the process exit code. `model_sha` is
// computed here (streamed SHA-256 over the model file) only when a pin
// exists - the pure layer never hashes. With `e2e` (issue #88, part 2b) it
// first prints what the test will do, then asks the running daemon for one
// dry-run dictation over the trigger socket and waits for its verdict; the
// daemon's own engine does the work - doctor never loads an engine for it,
// never receives the transcript, and plain doctor never records audio.
int DoctorMain(bool e2e = false);

}  // namespace lwf::cli
