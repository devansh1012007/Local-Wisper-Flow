#pragma once

// `local-wisper-flow doctor` (P2-3, FR-13). Every check is a small pure
// function of gathered inputs (DoctorInputs) so the whole diagnosis is
// unit-testable headless; DoctorMain() only collects real inputs (config,
// session, file system) and prints. Exit 0 iff every REQUIRED check passes -
// advisory rows (toasts, clipboard tool, evdev) can be red without failing
// doctor, because dictation still works without them.

#include "os/LinuxPlatform.h"

#include <string>
#include <vector>

namespace lwf::cli {

struct CheckResult {
    std::string name;        // "speech model"
    bool ok = false;
    bool required = false;   // gates the exit code
    // U6 (2026-12-21 review): a row that reports a STATE, not a check
    // (session, systemd manager, daemon). Informational rows render as
    // " [info]" and never count as red - a dead daemon printed green
    // "[ok]" before, exactly the wrong signal.
    bool informational = false;
    std::string detail;      // "present, sha256 verified (148 MB)"
    std::string fix;         // one exact fix command, empty when ok
    std::string catalog_id;  // "E-02" when a catalog row backs this state
};

enum class ProbeStatus { NotProbed, Ok, Failed, Skipped };

struct DoctorArgs {
    bool e2e = false;    // --e2e: run guided end-to-end dictation check
    std::string error;   // non-empty on unknown/invalid flags
};

// Parses `doctor` CLI arguments (`--e2e`). Pure - pinned by tests.
DoctorArgs ParseDoctorArgs(const std::vector<std::string>& args);

// Lightweight binary sanity checks usable in every build (core or full)
// before attempting expensive runtime loads. Zero network, read-only.
bool ValidateGgmlHeader(const std::string& path, std::string& detail);
bool ValidateOnnxSanity(const std::string& path, std::string& detail);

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
    // Issue #88: behavioral probe outcomes (default NotProbed preserves
    // fast report generation and existing callers).
    ProbeStatus model_load_probe = ProbeStatus::NotProbed;
    std::string model_load_detail;
    bool build_has_vad = false;          // compiled with ONNX Runtime + Silero provider
    bool vad_model_present = false;      // data-dir copy or packaged model beside executable
    ProbeStatus vad_load_probe = ProbeStatus::NotProbed;
    std::string vad_load_detail;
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
    // Issue #88: live trigger-socket readiness probe result when daemon_pid > 0.
    ProbeStatus daemon_probe = ProbeStatus::NotProbed;
    std::string daemon_probe_detail;
    // Issue #88: guided end-to-end dictation check (emitted only when probed).
    ProbeStatus e2e_probe = ProbeStatus::NotProbed;
    std::string e2e_probe_detail;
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
};

// The diagnosis (pure). Order is the printed order.
std::vector<CheckResult> Diagnose(const DoctorInputs& in);

// True iff every required check passed - the exit code contract (FR-13).
bool AllRequiredPass(const std::vector<CheckResult>& results);

// One line per check: " [ok]/[FAIL]/[warn]/[info] name: detail". A failing
// required row is [FAIL] and gates the exit code; a failing advisory row is
// [warn] and marked "(optional)"; a state row (session, systemd manager,
// daemon) is [info]. When a failing row has a fix it gets a "fix:" line,
// suffixed with the decoded catalog message when the row carries an E-code
// (U6/U7, 2026-12-21 review). Pure - pinned by tests.
std::vector<std::string> FormatChecks(const std::vector<CheckResult>& results);

// Collects the real inputs (config, session, models.json pin, hashes,
// behavioral probes) and prints the diagnosis; returns the process exit code.
// `model_sha` is computed here (streamed SHA-256 over the model file) only
// when a pin exists - the pure layer never hashes.
int DoctorMain(const DoctorArgs& args = {});

}  // namespace lwf::cli
