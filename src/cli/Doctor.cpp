#include "cli/Doctor.h"

#include <cstdio>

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

std::vector<CheckResult> Diagnose(const DoctorInputs& in) {
    std::vector<CheckResult> results;
    const auto add = [&results](CheckResult row) {
        results.push_back(std::move(row));
    };

    // Session (informational: the hotkey row owns the pass/fail policy).
    {
        CheckResult row;
        row.name = "session";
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
        } else if (!in.model_expected_sha.empty()) {
            row.ok = true;
            row.detail = "present, sha256 verified (" +
                         HumanSize(in.model_size_bytes) + "): " + in.model_path;
        } else {
            row.ok = true;
            row.detail = "present (no catalog pin - unverified): " + in.model_path;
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
                if (in.caps.evdev_hotkey) {
                    row.ok = true;
                    row.detail = "evdev (opt-in)";
                } else {
                    row.ok = false;
                    row.detail = "Wayland without evdev: use the --trigger "
                                 "toggle fallback or a desktop shortcut";
                    row.fix = "local-wisper-flow autostart + a desktop "
                              "shortcut, or enable hotkey_evdev_enabled "
                              "(needs the input group: sudo usermod -aG "
                              "input $USER)";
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
    // step 3 (a real 3-second recording) and the daemon's own device-lost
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
            row.detail = "sound hardware present (see setup step 3 for a live test)";
        } else {
            row.ok = false;
            row.detail = "no sound cards detected";
            row.fix = "check the input device in system settings; "
                      "local-wisper-flow setup runs a live test";
            row.catalog_id = "E-10";
        }
        add(row);
    }

    // VAD model (ONNX) - advisory: dictation works without it (silence
    // gating degrades, documented).
    {
        CheckResult row;
        row.name = "silence gating (VAD)";
        row.required = false;
        row.ok = in.vad_model_present;
        if (in.vad_model_present) {
            row.detail = "silero_vad.onnx present";
        } else {
            row.detail = "silero_vad.onnx missing - no silence gating";
            row.fix = "scripts/install_ubuntu_deps.sh  # fetches silero_vad.onnx";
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
        if (in.config_ok) {
            row.detail = in.config_exists ? "loaded (" + in.config_path + ")"
                                          : "defaults (no config yet)";
        } else {
            row.detail = "corrupt - defaults were loaded";
            row.fix = "edit " + in.config_path + " (or delete it to regenerate)";
            row.catalog_id = "E-14";
        }
        add(row);
    }

    // systemd user manager + autostart state (informational).
    {
        CheckResult row;
        row.name = "systemd user manager";
        row.ok = true;
        if (in.systemd_user) {
            row.detail = std::string("reachable; autostart ") +
                         (in.autostart_unit_exists ? "unit present" : "not configured") +
                         " (local-wisper-flow autostart status)";
        } else {
            row.detail = "not reachable in this session (autostart unit " +
                         std::string(in.autostart_unit_exists ? "present" : "not configured") +
                         "); it activates on the next systemd login";
        }
        add(row);
    }

    // Daemon state (informational - status owns the live view).
    {
        CheckResult row;
        row.name = "daemon";
        row.ok = true;
        if (in.daemon_pid > 0) {
            row.detail = "running (pid " + std::to_string(in.daemon_pid) + ")";
        } else {
            row.detail = "not running (local-wisper-flow --daemon)";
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
        std::string line =
            std::string(row.ok ? " [ok]   " : " [FAIL] ") + row.name + ": " + row.detail;
        if (!row.required) {
            line += " (optional)";
        }
        lines.push_back(line);
        if (!row.ok && !row.fix.empty()) {
            lines.push_back("        fix: " + row.fix);
        }
    }
    return lines;
}

}  // namespace lwf::cli
