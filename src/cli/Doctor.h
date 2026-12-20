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
    std::string detail;      // "present, sha256 verified (148 MB)"
    std::string fix;         // one exact fix command, empty when ok
    std::string catalog_id;  // "E-02" when a catalog row backs this state
};

// Everything a check may need; tests construct this directly.
struct DoctorInputs {
    lwf::linuxplatform::Session session = lwf::linuxplatform::Session::Headless;
    lwf::linuxplatform::Capabilities caps;
    bool build_has_engine = false;      // LWF_BUILD_FULL in this binary
    bool build_has_capture = false;    // full build has real audio capture
    std::string model_path;            // resolved whisper model path
    bool model_exists = false;
    std::string model_expected_sha;    // pin from models.json ("" = unpinned)
    std::string model_actual_sha;      // computed hash ("" = not computed)
    std::uint64_t model_size_bytes = 0;
    bool vad_model_present = false;    // data dir models/silero_vad.onnx
    std::string data_dir;
    std::string config_path;
    bool config_ok = false;            // parsed without corruption
    bool config_exists = false;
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
};

// The diagnosis (pure). Order is the printed order.
std::vector<CheckResult> Diagnose(const DoctorInputs& in);

// True iff every required check passed - the exit code contract (FR-13).
bool AllRequiredPass(const std::vector<CheckResult>& results);

// One line per check: " [ok]/[FAIL] name: detail" plus, when failing, the
// fix line ("   fix: ...") and the catalog id. Advisory rows are marked
// "(optional)". Pure - pinned by tests.
std::vector<std::string> FormatChecks(const std::vector<CheckResult>& results);

// Collects the real inputs (config, session, models.json pin, hashes) and
// prints the diagnosis; returns the process exit code. `model_sha` is
// computed here (streamed SHA-256 over the model file) only when a pin
// exists - the pure layer never hashes.
int DoctorMain();

}  // namespace lwf::cli
