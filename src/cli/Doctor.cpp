#include "cli/Doctor.h"

#include "core/ConsentGate.h"
#include "core/MessageCatalog.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace lwf::cli {
namespace {

// Size rendering shared by the doctor rows (pure layer; the mains reuse it
// via the header-free detail strings they build themselves).
std::string HumanSize(std::uint64_t bytes) {
    char buffer[32];
    if (bytes >= 1024ull * 1024 * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%.1f GiB",
                      static_cast<double>(bytes) / (1024.0 * 1024 * 1024));
    } else if (bytes >= 1024ull * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%.1f MiB",
                      static_cast<double>(bytes) / (1024.0 * 1024));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu KiB",
                      static_cast<unsigned long long>(bytes / 1024));
    }
    return buffer;
}

}  // namespace

DoctorArgs ParseDoctorArgs(const std::vector<std::string>& args) {
    DoctorArgs parsed;
    const std::string usage = "usage: local-wisper-flow doctor [--e2e]";
    for (const std::string& arg : args) {
        if (arg == "--e2e") {
            parsed.e2e = true;
        } else {
            parsed.error = "unknown argument: " + arg + "\n" + usage;
            return parsed;
        }
    }
    return parsed;
}

bool ValidateGgmlHeader(const std::string& path, std::string& detail) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        detail = "unreadable file";
        return false;
    }
    unsigned char header[4] = {};
    file.read(reinterpret_cast<char*>(header), sizeof(header));
    if (file.gcount() < 4) {
        detail = "truncated model file (< 4 bytes)";
        return false;
    }
    const std::uint32_t magic =
        static_cast<std::uint32_t>(header[0]) |
        (static_cast<std::uint32_t>(header[1]) << 8) |
        (static_cast<std::uint32_t>(header[2]) << 16) |
        (static_cast<std::uint32_t>(header[3]) << 24);
    // Whisper.cpp accepts little-endian GGML/GGUF magic constants
    // (ggml, ggmf, ggjt, ggla, GGUF).
    if (magic == 0x67676d6cu || magic == 0x67676d66u ||
        magic == 0x67676a74u || magic == 0x67676c61u ||
        magic == 0x46554747u) {
        detail = "ggml header valid";
        return true;
    }
    if (header[0] == '<' || header[0] == '{') {
        detail = "invalid model file (text/HTML instead of ggml binary)";
        return false;
    }
    detail = "invalid ggml magic header";
    return false;
}

bool ValidateOnnxSanity(const std::string& path, std::string& detail) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        detail = "unreadable file";
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 16) {
        detail = "truncated ONNX file (< 16 bytes)";
        return false;
    }
    file.seekg(0, std::ios::beg);
    unsigned char prefix[64] = {};
    file.read(reinterpret_cast<char*>(prefix), sizeof(prefix));
    const std::streamsize count = file.gcount();
    if (count < 16) {
        detail = "failed reading ONNX header";
        return false;
    }
    // Skip leading ASCII whitespace to catch indented HTML/JSON/text error pages.
    std::streamsize first_non_ws = 0;
    while (first_non_ws < count &&
           (prefix[first_non_ws] == ' ' || prefix[first_non_ws] == '\t' ||
            prefix[first_non_ws] == '\r' || prefix[first_non_ws] == '\n')) {
        ++first_non_ws;
    }
    if (first_non_ws >= count || prefix[first_non_ws] == '<' ||
        prefix[first_non_ws] == '{') {
        detail = "invalid ONNX file (text/HTML instead of protobuf binary)";
        return false;
    }
    // Verify the first byte is a plausible protobuf ModelProto field tag:
    // field number in [1, 14] and wire type 0 (varint) or 2 (length-delimited).
    const unsigned char first = prefix[0];
    const unsigned int wire_type = first & 0x07u;
    const unsigned int field_number = first >> 3;
    if (field_number < 1 || field_number > 14 || (wire_type != 0 && wire_type != 2)) {
        detail = "invalid ONNX file (unexpected protobuf header)";
        return false;
    }
    detail = "ONNX file sanity OK";
    return true;
}

std::vector<CheckResult> Diagnose(const DoctorInputs& in) {
    std::vector<CheckResult> results;
    const auto add = [&results](CheckResult row) {
        results.push_back(std::move(row));
    };

    // Session (informational: the hotkey row owns the pass/fail policy).
    {
        CheckResult row;
        row.name = "session";
        row.informational = true;
        row.ok = true;
        row.detail = lwf::linuxplatform::ToString(in.session);
        add(row);
    }

    // Speech engine build (E-01) - required: without it dictation is a lie.
    {
        CheckResult row;
        row.name = "speech engine (build)";
        row.required = true;
        row.ok = in.build_has_engine;
        row.catalog_id = "E-01";
        if (in.build_has_engine) {
            row.detail = "full build (LWF_BUILD_FULL=ON)";
        } else {
            row.detail = "core build - no transcription in this binary";
            row.fix = "install the full package, or rebuild with -DLWF_BUILD_FULL=ON "
                      "(see docs/UBUNTU_DEPS.md)";
        }
        add(row);
    }

    // Speech model (E-02/E-03) - required when the build can transcribe.
    {
        CheckResult row;
        row.name = "speech model";
        row.required = in.build_has_engine;
        row.ok = false;
        if (!in.model_exists) {
            row.detail = "not found (" + in.model_path + ")";
            row.fix = "local-wisper-flow model install";
            row.catalog_id = "E-02";
        } else if (!in.model_expected_sha.empty() && in.model_expected_sha != in.model_actual_sha) {
            row.detail = "sha256 mismatch (expected " + in.model_expected_sha.substr(0, 12) +
                         ".., got " +
                         (in.model_actual_sha.empty() ? std::string("<unreadable>")
                                                       : in.model_actual_sha.substr(0, 12) + "..") +
                         ")";
            row.fix = "local-wisper-flow model install  # re-download and verify";
            row.catalog_id = "E-03";
        } else if (in.model_load_probe == ProbeStatus::Failed) {
            row.ok = false;
            row.detail = "load probe failed (" +
                         (in.model_load_detail.empty() ? std::string("unloadable or corrupt")
                                                       : in.model_load_detail) +
                         "): " + in.model_path;
            row.fix = "local-wisper-flow model install  # re-download and verify";
            row.catalog_id = "E-03";
        } else if (!in.model_expected_sha.empty()) {
            row.ok = true;
            row.detail = "present, sha256 verified (" +
                         HumanSize(in.model_size_bytes) + ")";
            if (in.model_load_probe == ProbeStatus::Ok) {
                row.detail += ", " + (in.model_load_detail.empty()
                                          ? std::string("load verified")
                                          : in.model_load_detail);
            } else if (in.model_load_probe == ProbeStatus::Skipped &&
                       !in.model_load_detail.empty()) {
                row.detail += ", " + in.model_load_detail;
            }
            row.detail += ": " + in.model_path;
        } else {
            row.ok = true;
            row.detail = "present (no catalog pin - unverified)";
            if (in.model_load_probe == ProbeStatus::Ok) {
                row.detail += ", " + (in.model_load_detail.empty()
                                          ? std::string("load verified")
                                          : in.model_load_detail);
            } else if (in.model_load_probe == ProbeStatus::Skipped &&
                       !in.model_load_detail.empty()) {
                row.detail += ", " + in.model_load_detail;
            }
            row.detail += ": " + in.model_path;
        }
        add(row);
    }

    // Cloud STT (issue #55) - advisory: only for a cloud provider selection
    // (a local daemon is offline by design and gets no cloud row at all).
    // Dictation keeps working locally whatever the verdict, so a red row
    // never gates the exit code; it reports WHY cloud routing degrades.
    if (IsKnownCloudProvider(in.stt_provider)) {
        CheckResult row;
        row.name = "cloud STT (" + in.stt_provider + ")";
        row.required = false;
        if (!in.build_has_curl) {
            row.ok = false;
            row.detail = "no libcurl transport in this build - routing local";
            row.fix = "install libcurl4-openssl-dev and rebuild "
                      "(see docs/UBUNTU_DEPS.md)";
        } else if (!in.stt_consent) {
            row.ok = false;
            row.detail = "consent not accepted - routing local";
            row.fix = "record cloud consent (stt_consent_accepted=true in "
                      "config.json or the settings TUI)";
        } else if (!in.stt_api_key_present) {
            row.ok = false;
            row.detail =
                std::string(ApiKeyEnvFor(in.stt_provider)) + " not set - routing local";
            row.fix = "export " + std::string(ApiKeyEnvFor(in.stt_provider)) +
                      " for the daemon session (env-only, never stored)";
        } else {
            row.ok = true;
            row.detail = "libcurl transport, consent accepted, key present";
        }
        add(row);
    }

    // Hotkey backend (E-04/E-05/E-06) - required on X11 sessions; on Wayland
    // the --trigger toggle fallback (P2-7) keeps dictation reachable, so the
    // row is advisory there with the honest next step.
    {
        CheckResult row;
        row.name = "hotkey backend";
        switch (in.session) {
            case lwf::linuxplatform::Session::X11:
                row.required = true;
                row.ok = in.caps.x11_hotkey;
                if (in.caps.x11_hotkey) {
                    row.detail = "X11 key grab";
                } else {
                    row.detail = "X11 session but no X11 grab available";
                    row.fix = "check DISPLAY / rebuild with X11 headers "
                              "(libx11-dev, see docs/UBUNTU_DEPS.md)";
                    row.catalog_id = "E-04";
                }
                break;
            case lwf::linuxplatform::Session::Wayland:
                row.required = false;
                row.ok = in.evdev_enabled && in.caps.evdev_hotkey;
                if (row.ok) {
                    row.detail = "evdev enabled and /dev/input is readable";
                } else if (!in.evdev_enabled && in.caps.evdev_hotkey) {
                    row.detail = "evdev is available but disabled (opt-in is off)";
                    row.fix = "enable hotkey_evdev_enabled in the Hotkeys settings";
                    row.catalog_id = "E-05";
                } else if (in.evdev_enabled) {
                    row.detail = "evdev is enabled but /dev/input is not readable";
                    row.fix = "join the input group: sudo usermod -aG input $USER, then sign in again";
                    row.catalog_id = "E-06";
                } else {
                    row.detail = "Wayland without an active hotkey backend: use the --trigger "
                                 "toggle fallback or a desktop shortcut";
                    row.fix = "enable hotkey_evdev_enabled (needs the input group: "
                              "sudo usermod -aG input $USER)";
                    row.catalog_id = "E-05";
                }
                break;
            case lwf::linuxplatform::Session::Headless:
                row.required = false;
                row.ok = false;
                row.detail = "no desktop session (headless)";
                row.fix = "run doctor on a desktop session (X11 or Wayland)";
                break;
        }
        add(row);
    }

    // evdev input group (E-06) - advisory; only relevant when evdev is the
    // chosen backend (Wayland default path).
    {
        CheckResult row;
        row.name = "evdev input group";
        row.required = false;
        row.ok = in.caps.evdev_hotkey;
        if (in.caps.evdev_hotkey) {
            row.detail = "/dev/input readable";
        } else {
            row.detail = "/dev/input not readable (evdev backend unavailable)";
            row.fix = "sudo usermod -aG input $USER  # only if you want evdev";
            row.catalog_id = "E-06";
        }
        add(row);
    }

    // Microphone (E-10) - advisory probe; the honest capture test is setup
    // step 4 (a real 3-second recording) and the daemon's own device-lost
    // handling. A light build has no capture at all.
    {
        CheckResult row;
        row.name = "microphone";
        row.required = false;
        if (!in.build_has_capture) {
            row.ok = false;
            row.detail = "no capture support in this build";
            row.fix = "install the full package for microphone capture";
            row.catalog_id = "E-01";
        } else if (in.sound_cards_present) {
            row.ok = true;
            row.detail = "sound hardware present (see setup step 4 for a live test)";
        } else {
            row.ok = false;
            row.detail = "no sound cards detected";
            row.fix = "check the input device in system settings; "
                      "local-wisper-flow setup runs a live test";
            row.catalog_id = "E-10";
        }
        add(row);
    }

    // Microphone selection (#30) - advisory: a configured mic_device that
    // matches no enumerated capture device means dictation silently runs on
    // the session default (MiniaudioCapture's fallback path with a logged
    // warning) while the user asked for a specific device. Dictation still
    // works on that fallback, so the severity matches the microphone row
    // above - advisory, not required: doctor must not exit red for a system
    // that still dictates. Emitted only in a capture-capable build: a light
    // build cannot enumerate, and its microphone row already reports the
    // missing capture support (E-01).
    if (in.build_has_capture) {
        const bool configured = !in.mic_device.empty();
        const bool found =
            configured && std::find(in.capture_devices.begin(), in.capture_devices.end(),
                                    in.mic_device) != in.capture_devices.end();
        {
            CheckResult row;
            row.name = "microphone selection";
            row.required = false;
            row.ok = !configured || found;
            if (!configured) {
                row.detail = "session default (mic_device unset)";
            } else if (found) {
                row.detail = "mic_device '" + in.mic_device + "' matches a capture device";
            } else {
                row.detail = "mic_device '" + in.mic_device +
                             "' matches no capture device - dictation falls back "
                             "to the session default";
                row.fix = "clear mic_device for the session default, or set it to "
                          "an enumerated capture device (local-wisper-flow setup "
                          "step 4 lists them)";
                row.catalog_id = "E-10";
            }
            add(row);
        }
        {
            // #30: informational - names the device the setup mic test
            // (step 4) exercises, so a green setup run names what was
            // verified. Not a check; the selection row above owns the
            // pass/fail policy.
            CheckResult row;
            row.name = "microphone test device";
            row.informational = true;
            row.ok = true;
            if (!configured) {
                row.detail = "the session default device (mic_device unset)";
            } else if (found) {
                row.detail = "mic_device '" + in.mic_device +
                             "' - the setup mic test exercises it";
            } else {
                row.detail = "mic_device '" + in.mic_device +
                             "' - the setup mic test fails on it";
            }
            add(row);
        }
    }

    // VAD is available only when BOTH the binary contains the provider and
    // a model file can be found. Checking the file alone falsely reported
    // healthy VAD on builds that skipped ONNX Runtime at configure time.
    {
        CheckResult row;
        row.name = "silence gating (VAD)";
        row.required = false;
        if (!in.build_has_vad) {
            row.ok = false;
            row.detail = "this binary was built without ONNX VAD support";
            row.fix = "install ONNX Runtime, then rebuild with LWF_REQUIRE_VAD=ON";
        } else if (!in.vad_model_present) {
            row.ok = false;
            row.detail = "Silero VAD provider built, but silero_vad.onnx is missing";
            row.fix = "scripts/install_ubuntu_deps.sh  # fetches the pinned model";
        } else if (in.vad_load_probe == ProbeStatus::Failed) {
            row.ok = false;
            row.detail = "silero_vad.onnx load probe failed (" +
                         (in.vad_load_detail.empty() ? std::string("unloadable or corrupt")
                                                     : in.vad_load_detail) +
                         ") - silence gating degraded";
            row.fix = "scripts/install_ubuntu_deps.sh  # re-fetch silero_vad.onnx";
        } else if (in.vad_load_probe == ProbeStatus::Ok) {
            row.ok = true;
            row.detail = "silero_vad.onnx " +
                         (in.vad_load_detail.empty() ? std::string("load verified")
                                                     : in.vad_load_detail);
        } else if (in.vad_load_probe == ProbeStatus::Skipped) {
            row.ok = true;
            row.detail = "silero_vad.onnx present (" +
                         (in.vad_load_detail.empty() ? std::string("load probe skipped")
                                                     : in.vad_load_detail) +
                         ")";
        } else {
            row.ok = true;
            row.detail = "Silero VAD provider and model available";
        }
        add(row);
    }

    // Clipboard tool (E-09) - advisory: X11 direct typing works without it.
    {
        CheckResult row;
        row.name = "clipboard tool";
        row.required = false;
        row.ok = !in.clipboard_tool.empty();
        if (!in.clipboard_tool.empty()) {
            row.detail = in.clipboard_tool + " (paste path)";
        } else if (in.session == lwf::linuxplatform::Session::Wayland) {
            row.detail = "none found (Wayland paste needs wl-clipboard)";
            row.fix = "sudo apt install wl-clipboard";
            row.catalog_id = "E-09";
        } else {
            row.detail = "none found (X11 can still type directly via XTest)";
            row.fix = "sudo apt install xclip";
            row.catalog_id = "E-09";
        }
        add(row);
    }

    // Notification daemon (advisory; daemon_toasts=0 is a supported config).
    {
        CheckResult row;
        row.name = "notifications";
        row.required = false;
        row.ok = in.toasts_available;
        if (in.toasts_available) {
            row.detail = "notify-send available";
        } else {
            row.detail = "notify-send missing - cues go to the log only";
            row.fix = "sudo apt install libnotify-bin";
        }
        add(row);
    }

    // Data dir permissions - required (P1-9 contract: private by default).
    {
        CheckResult row;
        row.name = "data dir permissions";
        row.required = true;
        const bool dir_ok = in.data_dir_mode == "0700";
        const bool file_ok = !in.config_exists || in.config_mode == "0600";
        row.ok = dir_ok && file_ok;
        if (row.ok) {
            row.detail = std::string("data dir 0700") +
                         (in.config_exists ? ", config 0600" : "");
        } else {
            row.detail = "data dir " +
                         (in.data_dir_mode.empty() ? std::string("<missing>") : in.data_dir_mode) +
                         (in.config_exists ? ", config " + in.config_mode : "");
            row.fix = "chmod 700 '" + in.data_dir + "'";
            if (in.config_exists && in.config_mode != "0600") {
                row.fix += " && chmod 600 '" + in.config_path + "'";
            }
        }
        add(row);
    }

    // Config parseable (E-14) - required.
    {
        CheckResult row;
        row.name = "config";
        row.required = true;
        row.ok = in.config_ok;
        if (!in.config_ok) {
            // U3 (2026-12-21 review): the load itself quarantined the file - a
            // corrupt config.json is renamed to config.json.bad and defaults
            // (or the last .bak) are used. The old fix pointed at a file that
            // no longer exists; name the quarantine and the recovery.
            row.detail = "corrupt - quarantined to " + in.config_path + ".bad " +
                         "(defaults or the last backup loaded)";
            row.fix = "fix the JSON in the .bad file and rename it back (mv '" +
                      in.config_path + ".bad' '" + in.config_path + "'), or delete " +
                      "it to start from defaults";
            row.catalog_id = "E-14";
        } else if (in.config_exists) {
            row.detail = "loaded (" + in.config_path + ")";
        } else if (in.config_bad_exists) {
            // U3: an earlier run quarantined the corrupt config; this run
            // loads defaults without a word unless the row speaks up. Not ok:
            // the user's settings were silently discarded and the row's fix
            // line only prints on a failing row.
            row.ok = false;
            row.detail = "defaults (no config.json - the corrupt one was "
                         "quarantined to " +
                         in.config_path + ".bad)";
            row.fix = "fix the JSON in the .bad file and rename it back (mv '" +
                      in.config_path + ".bad' '" + in.config_path + "'), or delete " +
                      "it to start from defaults";
            row.catalog_id = "E-14";
        } else {
            row.detail = "defaults (no config yet)";
        }
        add(row);
    }

    // systemd user manager + autostart state (informational).
    {
        CheckResult row;
        row.name = "systemd user manager";
        row.informational = true;
        row.ok = true;
        if (in.systemd_user) {
            // U10 (2026-12-21 review): surface the enabled-state drift when
            // it is known - "unit present but disabled" used to read as
            // fine. "" (not gathered / not determinable) keeps the previous
            // honest wording.
            std::string state;
            if (!in.autostart_unit_exists) {
                state = "autostart not configured";
            } else if (in.autostart_state == "enabled") {
                state = "autostart enabled";
            } else if (in.autostart_state == "disabled") {
                state = "autostart unit present but not enabled (run: "
                        "local-wisper-flow autostart enable)";
            } else {
                state = "autostart unit present";
            }
            row.detail = "reachable; " + state + " (local-wisper-flow autostart status)";
        } else {
            row.detail = "not reachable in this session (autostart unit " +
                         std::string(in.autostart_unit_exists ? "present" : "not configured") +
                         "); it activates on the next systemd login";
        }
        add(row);
    }

    // Daemon state (informational when not running or not probed; warns with
    // an actionable fix when running PID fails the live backend probe).
    {
        CheckResult row;
        row.name = "daemon";
        // U6 (2026-12-21 review): "not running" used to render as a green
        // [ok] - a dead daemon is the most common real-world failure, so
        // the row is a neutral [info] with the start command, plus the
        // drift hint when the unit exists (U10).
        row.informational = true;
        row.ok = true;
        if (in.daemon_pid > 0) {
            if (in.daemon_probe == ProbeStatus::Failed) {
                row.informational = false;
                row.required = false;
                row.ok = false;
                row.detail = "running (pid " + std::to_string(in.daemon_pid) +
                             ") but live probe failed: " +
                             (in.daemon_probe_detail.empty()
                                  ? std::string("backend unreachable or degraded")
                                  : in.daemon_probe_detail);
                row.fix = "restart the daemon (pkill -x local-wisper-flow && "
                          "local-wisper-flow --daemon) and inspect "
                          "local-wisper-flow report";
            } else if (in.daemon_probe == ProbeStatus::Ok) {
                row.detail = "running (pid " + std::to_string(in.daemon_pid) +
                             ") - responsive";
                if (!in.daemon_probe_detail.empty()) {
                    row.detail += " (" + in.daemon_probe_detail + ")";
                }
            } else {
                row.detail = "running (pid " + std::to_string(in.daemon_pid) + ")";
            }
        } else if (in.autostart_unit_exists && in.autostart_state == "enabled") {
            row.detail = "not running - autostart is enabled, so it starts with the "
                         "next graphical session (or run: local-wisper-flow --daemon)";
        } else if (in.autostart_unit_exists && in.autostart_state == "disabled") {
            row.detail = "not running (start: local-wisper-flow --daemon; the "
                         "autostart unit is present but not enabled)";
        } else {
            row.detail = "not running (start: local-wisper-flow --daemon)";
        }
        add(row);
    }

    // Guided end-to-end dictation check (issue #88) - emitted only when
    // explicitly requested (--e2e) or populated by tests so existing doctor
    // output and fast reports stay unchanged.
    if (in.e2e_probe != ProbeStatus::NotProbed) {
        CheckResult row;
        row.name = "end-to-end dictation";
        row.required = true;
        if (in.e2e_probe == ProbeStatus::Ok) {
            row.ok = true;
            row.detail = in.e2e_probe_detail.empty()
                             ? "guided dictation confirmed"
                             : in.e2e_probe_detail;
        } else if (in.e2e_probe == ProbeStatus::Skipped) {
            row.required = false;
            row.informational = true;
            row.ok = true;
            row.detail = "skipped (" +
                         (in.e2e_probe_detail.empty() ? std::string("non-interactive")
                                                      : in.e2e_probe_detail) +
                         ")";
        } else {
            row.ok = false;
            row.detail = in.e2e_probe_detail.empty()
                             ? "dictation did not complete"
                             : in.e2e_probe_detail;
            row.fix = "run `local-wisper-flow status`, inspect "
                      "`local-wisper-flow report`, and retry `local-wisper-flow "
                      "doctor --e2e`";
        }
        add(row);
    }

    // Terminal (TERM) - U10 (2026-12-21 review, cheap row): the settings
    // TUI dies inside ncurses with a terse "Error opening terminal" when
    // $TERM is unset or unusable. Advisory: the daemon and the whole CLI
    // work fine without a terminal.
    {
        CheckResult row;
        row.name = "terminal (TERM)";
        row.required = false;
        row.ok = !in.term.empty() && in.term != "dumb" && in.term != "unknown";
        if (in.term.empty()) {
            row.detail = "TERM is not set - the settings TUI needs a terminal";
            row.fix = "run from a real terminal (or set TERM=xterm-256color)";
        } else if (in.term == "dumb" || in.term == "unknown") {
            row.detail = "TERM=" + in.term + " has no cursor control - the settings "
                                                "TUI cannot render";
            row.fix = "set TERM=xterm-256color (or run from a real terminal)";
        } else {
            row.detail = "TERM=" + in.term + " (usable by the settings TUI)";
        }
        add(row);
    }

    return results;
}

bool AllRequiredPass(const std::vector<CheckResult>& results) {
    for (const CheckResult& row : results) {
        if (row.required && !row.ok) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> FormatChecks(const std::vector<CheckResult>& results) {
    std::vector<std::string> lines;
    for (const CheckResult& row : results) {
        // U6 (2026-12-21 review): "[FAIL] ... (optional)" read as a
        // contradiction. A failing REQUIRED row is [FAIL]; a failing
        // advisory row is [warn]; a state row is [info] and never red.
        std::string line;
        if (row.informational) {
            line = " [info] ";
        } else if (row.ok) {
            line = " [ok]   ";
        } else if (row.required) {
            line = " [FAIL] ";
        } else {
            line = " [warn] ";
        }
        line += row.name + ": " + row.detail;
        if (!row.required && !row.informational) {
            line += " (optional)";
        }
        lines.push_back(line);
        if (!row.ok && !row.fix.empty()) {
            std::string fix_line = "        fix: " + row.fix;
            // U7 (2026-12-21 review): decode the E-code on the fix line -
            // the catalog already holds the human text, the fix line
            // already IS the next step.
            if (!row.catalog_id.empty()) {
                const auto entry = lwf::catalog::Find(row.catalog_id);
                if (entry.has_value()) {
                    fix_line += " [" + std::string(row.catalog_id) + ": " +
                                std::string(entry->message) + "]";
                }
            }
            lines.push_back(fix_line);
        }
    }
    return lines;
}

}  // namespace lwf::cli
