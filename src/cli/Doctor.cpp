#include "cli/Doctor.h"
#include "cli/TriggerSocket.h"

#include "core/ConsentGate.h"
#include "core/MessageCatalog.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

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

}

namespace {

// Issue #88: "a; b" for the daemon (live) headline's list of problems.
std::string JoinProblems(const std::vector<std::string>& problems) {
    std::string out;
    for (const std::string& problem : problems) {
        if (!out.empty()) {
            out += "; ";
        }
        out += problem;
    }
    return out;
}

// Issue #88 (part 2a): the model's catalog name is its file name (the key
// models.json and `status` both use) - never its directory, which is the
// user's to keep out of a pasted doctor line.
std::string ModelDisplayName(const std::string& model_path) {
    const std::string name = std::filesystem::path(model_path).filename().string();
    return name.empty() ? std::string("the speech model") : name;
}

// Issue #88 (part 2b): a listened time in seconds for the no-speech row -
// whole seconds when the window was heard out to the second, one decimal
// otherwise (the engine's own recording limit can end the test between
// seconds).
std::string FormatSeconds(std::uint64_t ms) {
    const std::uint64_t seconds = ms / 1000;
    if (ms % 1000 == 0) {
        return std::to_string(seconds) + " s";
    }
    return std::to_string(seconds) + "." + std::to_string((ms % 1000) / 100) + " s";
}

// Issue #88 (part 2a): the words for a load the gatherer could not run on
// this surface - the report, which must stay fast. Informational, never a
// claim either way.
CheckResult NotCheckedOnThisSurface(const char* name) {
    CheckResult row;
    row.name = name;
    row.informational = true;
    row.ok = true;
    row.detail = "not checked on this surface (run: local-wisper-flow doctor)";
    return row;
}

}  // namespace

DoctorArgs ParseDoctorArgs(const std::vector<std::string>& args) {
    DoctorArgs parsed;
    for (const std::string& arg : args) {
        if (arg == "--e2e") {
            parsed.e2e = true;
            continue;
        }
        // R16-4's rule: a value the surface does not take is named, not
        // ignored - `doctor --e2e 5` must not silently run a test with a
        // window the user did not get.
        parsed.e2e = false;
        parsed.error = "usage: local-wisper-flow doctor [--e2e]\n"
                       "  --e2e: run one guided dictation through the live daemon (it records\n"
                       "         audio; nothing is typed, pasted or saved to history - doctor reads\n"
                       "         back a word count)\n"
                       "  unknown argument: " +
                       arg + "\n";
        return parsed;
    }
    return parsed;
}

DaemonLoadedModels WhatTheDaemonLoaded(const DoctorInputs::DaemonProbeResult& probe) {
    DaemonLoadedModels loaded;
    if (probe.outcome != DoctorInputs::DaemonProbe::Answered || !probe.status.has_value()) {
        return loaded;
    }
    loaded.speech_model = probe.status->engine == trigger::status::kEngineReady;
    loaded.vad = probe.status->vad == trigger::status::kVadActive;
    return loaded;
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

    // Model LOAD (issue #88, part 2a) - required in a build that can
    // transcribe: a present file is not a model. A FULL build's doctor
    // loads the configured model through the daemon's own factory
    // (DoctorMain), and this row renders what happened from a fixed
    // vocabulary of reason classes - never a loader's message, which
    // carries the path. The file-level row above keeps the E-codes and
    // the path; this row says whether dictation's engine can start.
    // The daemon vouches for the LOAD, never for the file: when it already
    // holds a model (engine=ready) doctor skips the factory but still
    // triages its own configured file, so a missing or unreadable one is
    // named here even while the daemon dictates.
    {
        const DaemonLoadedModels daemon = WhatTheDaemonLoaded(in.daemon_probe);
        CheckResult row;
        row.name = "model";
        row.required = in.build_has_engine;
        if (!in.build_has_engine) {
            // A light build cannot load anything; the speech engine row
            // owns that failure (E-01), so this row never gates.
            row.informational = true;
            row.ok = true;
            row.detail = "not checked in this build - the speech engine row above says why";
        } else {
            switch (in.model_load.state) {
                case LoadProbe::State::NotRun:
                    if (daemon.speech_model) {
                        // Loading it again here would cost seconds and
                        // double the memory for nothing doctor could learn.
                        row.ok = true;
                        row.detail = "loaded by the running daemon";
                    } else {
                        // The report: a full build that deliberately did
                        // not load (it must stay fast). Says so; never
                        // reads as ok.
                        row = NotCheckedOnThisSurface("model");
                    }
                    break;
                case LoadProbe::State::Loaded:
                    row.ok = true;
                    row.detail = "loaded " + ModelDisplayName(in.model_path) + " in " +
                                 std::to_string(in.model_load.ms) + " ms";
                    break;
                case LoadProbe::State::MissingFile:
                    row.detail = "missing file";
                    row.fix = "local-wisper-flow model install";
                    break;
                case LoadProbe::State::UnreadableFile:
                    row.detail = "unreadable file";
                    row.fix = "make the model file readable by this user (chmod u+r; the speech "
                              "model row above names the file)";
                    break;
                case LoadProbe::State::Rejected: {
                    // The loader rejected a file it could read. Which of
                    // the vocabulary's reasons that is depends on what
                    // else doctor knows about the bytes: a catalog pin is
                    // the only evidence that separates "the file is wrong"
                    // from "the loader's environment is".
                    const bool pinned = !in.model_expected_sha.empty();
                    if (pinned && in.model_expected_sha == in.model_actual_sha) {
                        row.detail = "provider/backend unavailable";
                        row.fix =
                            "the file matches its catalog pin, so the loader itself failed - "
                            "check free memory and the loader's message printed above, then run "
                            "local-wisper-flow doctor again";
                    } else if (pinned) {
                        row.detail = "corrupt or unsupported model";
                        row.fix = "local-wisper-flow model install  # re-download and verify";
                    } else {
                        row.detail = "load failed";
                        row.fix = "the file has no catalog pin, so doctor cannot tell a corrupt "
                                  "download from an unsupported model - re-download it, or run "
                                  "local-wisper-flow model install for a pinned model";
                    }
                    break;
                }
                case LoadProbe::State::OutOfMemory:
                    row.detail = "load failed";
                    row.fix = "not enough memory for this model - close other applications, or "
                              "install a smaller one (local-wisper-flow model list)";
                    break;
            }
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
        row.ok = in.build_has_vad && in.vad_model_present;
        if (!in.build_has_vad) {
            row.detail = "this binary was built without ONNX VAD support";
            row.fix = "install ONNX Runtime, then rebuild with LWF_REQUIRE_VAD=ON";
        } else if (in.vad_model_present) {
            row.detail = "Silero VAD provider and model available";
        } else {
            row.detail = "Silero VAD provider built, but silero_vad.onnx is missing";
            row.fix = "scripts/install_ubuntu_deps.sh  # fetches the pinned model";
        }
        add(row);
    }

    // VAD LOAD (issue #88, part 2a) - ADVISORY in every build shape, like
    // the presence row above it and the daemon (live) row's `vad=off` (a
    // state, never a failure): dictation works without silence gating - the
    // engine degrades to no gating, push-to-talk ends on the release and
    // the guided dictation ends on its window - so a missing or rejected
    // VAD model must not turn doctor red for a setup that dictates (review
    // round 3: the row used to be required in a FULL build with VAD support,
    // which failed doctor - exit 1 - for a working configuration while the
    // row right above it called the same missing file "optional"). The same
    // factory the daemon uses (DoctorMain) still loads the file, so the row
    // keeps its honest load verdict and fix command; a build without VAD
    // support (no ONNX Runtime at configure time) says so and never loads.
    // The VAD model has no catalog pin, so a loader that rejects a readable
    // file can only be the honest generic class; its fix names the re-fetch.
    // As above, the daemon vouches for the load (vad=active), never for the
    // file.
    {
        const DaemonLoadedModels daemon = WhatTheDaemonLoaded(in.daemon_probe);
        CheckResult row;
        row.name = "vad";
        row.required = false;
        if (!in.build_has_engine) {
            row.informational = true;
            row.ok = true;
            row.detail = "not checked in this build - the speech engine row above says why";
        } else if (!in.build_has_vad) {
            row.informational = true;
            row.ok = true;
            row.detail = "not checked in this build - VAD support was not compiled in (ONNX "
                          "Runtime was missing when this binary was built; see "
                          "docs/UBUNTU_DEPS.md)";
        } else {
            switch (in.vad_load.state) {
                case LoadProbe::State::NotRun:
                    if (daemon.vad) {
                        row.ok = true;
                        row.detail = "loaded by the running daemon";
                    } else {
                        row = NotCheckedOnThisSurface("vad");
                    }
                    break;
                case LoadProbe::State::Loaded:
                    row.ok = true;
                    row.detail = "loaded";
                    break;
                case LoadProbe::State::MissingFile:
                    row.detail = "missing file";
                    row.fix = "scripts/install_ubuntu_deps.sh  # fetches silero_vad.onnx";
                    break;
                case LoadProbe::State::UnreadableFile:
                    row.detail = "unreadable file";
                    row.fix = "make the VAD model file readable by this user (chmod u+r "
                              "silero_vad.onnx in the data dir's models folder)";
                    break;
                case LoadProbe::State::Rejected:
                    row.detail = "load failed";
                    row.fix = "re-fetch the file (scripts/install_ubuntu_deps.sh  # fetches "
                              "silero_vad.onnx); if it still fails, the loader's message is "
                              "printed above";
                    break;
                case LoadProbe::State::OutOfMemory:
                    row.detail = "load failed";
                    row.fix = "not enough memory to load the VAD model - close other applications "
                              "and run local-wisper-flow doctor again";
                    break;
            }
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

    // Daemon state (informational - status owns the live view).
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
            row.detail = "running (pid " + std::to_string(in.daemon_pid) + ")";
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

    // Daemon (live) - Issue #88 part 1: what the RUNNING daemon says its
    // engine, VAD, capture, hotkey and injection are doing (trigger socket
    // `status`), which no file check can prove. A daemon that answered is a
    // required row: it fails only on a backend that cannot dictate (model
    // load failed, no engine in a full install, no microphone capture, no
    // working hotkey on X11); a paused dictation is an advisory line, not a
    // failure. Without an answer, "not probed" and "not running" are [info]
    // and a daemon that is up but cannot report is [warn] - never required,
    // so the row never gates the exit code in that case.
    {
        using namespace lwf::cli::trigger::status;
        const auto& probe = in.daemon_probe;
        CheckResult row;
        row.name = "daemon (live)";
        if (probe.outcome == DoctorInputs::DaemonProbe::Answered && probe.status.has_value()) {
            const auto& s = *probe.status;
            row.required = true;
            row.ok = true;
            std::vector<std::string> problems;
            const auto fail = [&](const std::string& what, const std::string& fix) {
                if (row.ok) {
                    row.fix = fix;  // the first problem owns the fix line
                }
                row.ok = false;
                problems.push_back(what);
            };
            // Engine: the daemon's own verdict. "unavailable" only fails a
            // full install - in a core build the E-01 row already owns that.
            std::string engine_line;
            if (s.engine == kEngineReady) {
                engine_line = "engine: ready (the speech model is loaded)";
            } else if (s.engine == kEngineModelLoadFailed) {
                engine_line = "engine: model_load_failed (the daemon could not load its speech "
                              "model)";
                fail("the speech model failed to load in the daemon",
                     "fix the speech model row above, then restart the daemon (systemctl --user "
                     "restart localwisperflow.service, or relaunch local-wisper-flow --daemon)");
            } else {
                engine_line = "engine: unavailable (the running daemon has no speech engine)";
                if (in.build_has_engine) {
                    fail("the running daemon is a core build while this is a full install",
                         "restart the daemon from this install (systemctl --user restart "
                         "localwisperflow.service, or relaunch local-wisper-flow --daemon)");
                }
            }
            // VAD: a state, never a failure (dictation works without it).
            std::string vad_line;
            if (s.vad == kVadActive) {
                vad_line = "vad: active (Silero VAD gates silence)";
            } else if (s.vad == kVadOff) {
                vad_line = "vad: off (the daemon runs without silence gating - its VAD model "
                           "did not load)";
            } else {
                vad_line = "vad: unavailable (the running daemon was built without VAD)";
            }
            // Capture: the daemon's own E-10 verdict - with no microphone
            // nothing reaches the engine, whatever engine= says. Same
            // ownership rule as the engine check above: a core daemon has
            // no capture by build and a core doctor's microphone row
            // already reports that (E-01). But a daemon that answers
            // anything but engine=unavailable is a full build (a light
            // build has no engine to report), so its "unavailable" is a
            // microphone it failed to open - the daemon's problem whatever
            // this doctor's own build is. capture=ok itself is only the
            // start-up verdict: the daemon's capture constructor sets the
            // flag once and nothing updates it - not a device lost later
            // (#26 recovery), not a failed device switch on reload - so the
            // line claims exactly that.
            std::string capture_line;
            if (s.capture == kCaptureOk) {
                capture_line =
                    "capture: ok (microphone opened when the daemon started; a later device "
                    "loss is not reported here)";
            } else {
                capture_line = "capture: unavailable (the daemon could not open a microphone)";
                if (in.build_has_capture || s.engine != kEngineUnavailable) {
                    fail("the daemon has no microphone capture",
                         "connect a microphone (see the microphone row above), then restart the "
                         "daemon (systemctl --user restart localwisperflow.service, or relaunch "
                         "local-wisper-flow --daemon)");
                }
            }
            // Hotkey: mirrors the hotkey backend row's policy - required on
            // X11, advisory elsewhere (--trigger toggle keeps dictation
            // reachable on Wayland).
            std::string hotkey_line;
            bool hotkey_dead = false;
            if (s.hotkey == kHotkeyX11) {
                hotkey_line = "hotkey: x11 (X11 key grabs are installed)";
            } else if (s.hotkey == kHotkeyX11Ungrabbed) {
                hotkey_line = "hotkey: x11-ungrabbed (the X11 listener runs but holds no key "
                              "grab - every binding failed to grab, or none is configured)";
                hotkey_dead = true;
            } else if (s.hotkey == kHotkeyEvdev) {
                hotkey_line = "hotkey: evdev (the evdev listener is running)";
            } else {
                hotkey_line = "hotkey: none (no hotkey backend is running in the daemon)";
                hotkey_dead = true;
            }
            if (hotkey_dead && in.session == lwf::linuxplatform::Session::X11) {
                fail("no working hotkey in the daemon on an X11 session",
                     "restart the daemon from the graphical session (systemctl --user restart "
                     "localwisperflow.service, or relaunch local-wisper-flow --daemon) and check "
                     "a hotkey binding is configured");
            }
            // Injection: the path the daemon's injector takes; the clipboard
            // tool row owns whether that path has its helper. xtest says
            // the XTest paste path is ENABLED for this session (the build has
            // XTest and the session is X11) - not that a paste was verified.
            std::string injection_line;
            if (s.injection == kInjectionXtest) {
                injection_line = "injection: xtest (XTest paste is enabled for this session)";
            } else if (s.injection == kInjectionClipboard) {
                injection_line = "injection: clipboard (text is placed on the clipboard - paste "
                                 "with Ctrl+V)";
            } else if (s.injection == kInjectionWaylandManual) {
                injection_line = "injection: wayland-manual (text is placed on the clipboard "
                                 "and a toast asks you to paste)";
            } else {
                injection_line = "injection: none (no display server - text cannot be placed)";
            }
            // Paused is the user's own switch: reported loudly, never red.
            const bool paused = s.dictation == kDictationPaused;
            std::string headline = "pid " + std::to_string(in.daemon_pid) + " reports ";
            if (in.daemon_pid == 0) {
                headline = "the daemon reports ";
            }
            headline += problems.empty() ? "a backend that can dictate" : JoinProblems(problems);
            if (paused) {
                headline += "; dictation is PAUSED (advisory)";
            }
            // One allocation: sized for the headline and every field line
            // before the first append (the pieces are byte-identical to the
            // concatenation they replace).
            constexpr std::string_view kIndent = "\n        ";
            constexpr std::string_view kStateKey = "state: ";
            constexpr std::string_view kDictationKey = "dictation: ";
            const std::string_view dictation_line =
                paused ? "paused - the hotkey and --trigger toggle are ignored until you "
                         "resume it (settings TUI)"
                       : "enabled";
            std::string detail;
            detail.reserve(headline.size() + 7 * kIndent.size() + engine_line.size() +
                           vad_line.size() + capture_line.size() + hotkey_line.size() +
                           injection_line.size() + kStateKey.size() + s.state.size() +
                           kDictationKey.size() + dictation_line.size());
            detail += headline;
            detail += kIndent;
            detail += engine_line;
            detail += kIndent;
            detail += vad_line;
            detail += kIndent;
            detail += capture_line;
            detail += kIndent;
            detail += hotkey_line;
            detail += kIndent;
            detail += injection_line;
            detail += kIndent;
            detail += kStateKey;
            detail += s.state;
            detail += kIndent;
            detail += kDictationKey;
            detail += dictation_line;
            row.detail = std::move(detail);
        } else {
            // No answer. [info] only when there is demonstrably nothing to
            // report on: this surface did not probe, or nothing listens and
            // no pid is recorded ("not running"). Anything else is a daemon
            // that is UP but cannot report - too old for the command, stalled
            // inside the 1.5 s deadline, a socket this session cannot reach,
            // or an inconsistent Answered without a status - and that is
            // advisory-red ([warn]): doctor could not verify the live
            // backend, and a green row hid exactly that. Advisory, never
            // required: the file checks above gate the exit code on their
            // own (same reasoning as the daemon row, U6).
            const bool nothing_to_report =
                probe.outcome == DoctorInputs::DaemonProbe::NotRun ||
                (probe.outcome == DoctorInputs::DaemonProbe::Unreachable && in.daemon_pid == 0);
            row.informational = nothing_to_report;
            row.ok = nothing_to_report;
            // #88 (review round 2): the [warn] shapes opt out of the
            // "(optional)" suffix. Elsewhere it names a feature dictation
            // works without; here it would read as "checking the live
            // daemon is optional", and a user who takes that at face value
            // skips the restart an upgraded install needs.
            if (!nothing_to_report) {
                row.optional_suffix = false;
            }
            const std::string restart =
                "systemctl --user restart localwisperflow.service, or relaunch "
                "local-wisper-flow --daemon";
            // Who is up: the pid when the lock file names it, else "a daemon
            // is listening" (the socket accepted, so something runs).
            const std::string who = in.daemon_pid > 0
                                        ? "running (pid " + std::to_string(in.daemon_pid) + ")"
                                        : "a daemon is listening (its lock file does not identify "
                                          "it)";
            if (probe.outcome == DoctorInputs::DaemonProbe::NotRun) {
                row.detail = "not probed on this surface (run: local-wisper-flow doctor)";
            } else if (nothing_to_report) {
                row.detail = "not running - nothing answers the trigger socket (start: "
                             "local-wisper-flow --daemon)";
            } else if (probe.outcome == DoctorInputs::DaemonProbe::Unreachable) {
                row.detail = who + " but its trigger socket is not reachable from this session (a "
                                   "different $XDG_RUNTIME_DIR?)";
                row.fix = "restart the daemon from the session doctor runs in (" + restart + ")";
            } else if (probe.error == lwf::cli::trigger::kErrUnknownCommand) {
                // NoStatus with this reply is the daemon-too-old case by
                // construction: a daemon that knows the command never says
                // "unknown command" to it.
                row.detail = who + " but too old to report status (it predates the status command)";
                row.fix = "restart it so the new daemon takes over (" + restart + ")";
            } else {
                // NoStatus with any other reply (a stalled daemon answers
                // "no reply from the daemon"), or the inconsistent
                // Answered-without-status input. An empty error would render
                // "no usable status:  (..." - name it instead of printing it.
                const std::string reason =
                    probe.error.empty() ? "an empty reply" : probe.error;
                row.detail = who + " but sent no usable status: " + reason;
                row.fix = "restart the daemon (" + restart + ")";
            }
        }
        add(row);
    }

    // Dictation (e2e) - Issue #88 part 2b: one guided dictation through the
    // LIVE daemon, as a dry run. The row is the test's verdict in a fixed
    // vocabulary: a word count and the transcription time on success, or
    // one named reason with its fix. It is required whenever doctor was
    // asked to run the test, so a failed test fails doctor; without --e2e
    // it is informational and says so (plain doctor never records audio).
    // The transcript itself never reaches doctor: the daemon's reply is the
    // count and two clock readings (cli/E2eDictation.h), and the row is
    // built from the probe's outcome and counts alone.
    {
        using lwf::cli::e2e::Outcome;
        const auto& e2e = in.e2e;
        CheckResult row;
        row.name = "dictation (e2e)";
        const bool ran = e2e.outcome != Outcome::NotRun;
        row.required = ran;
        row.ok = true;
        switch (e2e.outcome) {
            case Outcome::NotRun:
                row.informational = true;
                row.detail = "not run (opt in with: local-wisper-flow doctor --e2e)";
                break;
            case Outcome::Words: {
                row.detail = std::to_string(e2e.words) +
                             (e2e.words == 1 ? " word recognised in " : " words recognised in ") +
                             std::to_string(e2e.ms) + " ms";
                // Which engine recognised the words and how a real dictation
                // would deliver them come from the daemon's status line:
                // the engine token is fixed for the daemon's lifetime and
                // the injection path for the session's, so the probe doctor
                // took moments earlier is the honest source. (An input with
                // a recognised dictation but no status cannot come from the
                // gatherer - the arm needs the daemon the status came from -
                // and renders its verdict without inventing tokens.)
                if (in.daemon_probe.status.has_value()) {
                    row.detail += " (engine=" + std::string(in.daemon_probe.status->engine) +
                                  ", injection=" + std::string(in.daemon_probe.status->injection) +
                                  ")";
                }
                break;
            }
            case Outcome::NoSpeech:
                row.ok = false;
                row.detail = "no speech detected - speak after the prompt (VAD gated " +
                             FormatSeconds(e2e.ms) + " of audio)";
                row.fix = "speak a short sentence right after the \"listening\" line, while the "
                          "window is open; check the microphone is not muted and that the "
                          "microphone row above is green";
                break;
            case Outcome::TimedOut:
                row.ok = false;
                row.detail = "the daemon did not answer in time";
                row.fix = "the daemon did not finish the test - if this repeats, restart the "
                          "daemon (systemctl --user restart localwisperflow.service, or relaunch "
                          "local-wisper-flow --daemon) and run local-wisper-flow doctor --e2e "
                          "again";
                break;
            case Outcome::SttError:
                row.ok = false;
                row.detail = "transcription failed (the engine returned an error)";
                row.fix = "the engine failed while transcribing - read the engine error line in "
                          "the daemon's log (logs/lwf.log under the data dir), fix what it names, "
                          "then run local-wisper-flow doctor --e2e again";
                break;
            case Outcome::SttEmpty:
                row.ok = false;
                row.detail = "transcription failed (the engine returned no text)";
                row.fix = "speech was heard but nothing was recognised - speak a full sentence a "
                          "little louder and run local-wisper-flow doctor --e2e again; if this "
                          "repeats, try a larger model (local-wisper-flow model list)";
                break;
            case Outcome::NoEngine:
                row.ok = false;
                row.detail = "transcription failed (the daemon has no speech engine)";
                row.fix = "fix the daemon (live) row above first - it names why the daemon cannot "
                          "transcribe - then run local-wisper-flow doctor --e2e again";
                break;
            case Outcome::MicUnavailable:
                row.ok = false;
                row.detail = "microphone unavailable";
                row.fix = "connect or unmute a microphone, restart the daemon (systemctl --user "
                          "restart localwisperflow.service, or relaunch local-wisper-flow "
                          "--daemon), then run local-wisper-flow doctor --e2e again";
                break;
            case Outcome::Cancelled:
                row.ok = false;
                row.detail = "cancelled (Escape or the cancel chord)";
                row.fix = "run local-wisper-flow doctor --e2e again and let the test finish - "
                          "Escape or the cancel chord ends it like any dictation";
                break;
            case Outcome::DictationInProgress:
                row.ok = false;
                row.detail = "the daemon was busy";
                row.fix = "finish or cancel the dictation in progress, then run "
                          "local-wisper-flow doctor --e2e again";
                break;
            case Outcome::Paused:
                row.ok = false;
                row.detail = "dictation is paused in the daemon";
                row.fix = "resume dictation in the settings TUI, then run local-wisper-flow doctor "
                          "--e2e again";
                break;
            case Outcome::Unreachable:
                row.ok = false;
                row.detail = "no daemon answered the trigger socket";
                row.fix = "start the daemon (local-wisper-flow --daemon) and run "
                          "local-wisper-flow doctor --e2e again";
                break;
            case Outcome::TooOld:
                row.ok = false;
                row.detail = "the daemon is too old to run a test dictation (it predates the e2e "
                             "command)";
                row.fix = "restart it so the new daemon takes over (systemctl --user restart "
                          "localwisperflow.service, or relaunch local-wisper-flow --daemon), then "
                          "run local-wisper-flow doctor --e2e again";
                break;
            case Outcome::Malformed:
                row.ok = false;
                // The one place the probe's raw reply is read: a line doctor
                // could not classify (a daemon that lost the test, or a reply
                // outside the vocabulary). An empty reply would render a
                // double space - name it instead.
                row.detail = "the daemon sent a reply doctor could not use: " +
                             (e2e.error.empty() ? std::string("an empty reply") : e2e.error);
                row.fix = "restart the daemon (systemctl --user restart localwisperflow.service, "
                          "or relaunch local-wisper-flow --daemon) and run local-wisper-flow "
                          "doctor --e2e again; if this repeats, include the line above in a bug "
                          "report";
                break;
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
    lines.reserve(results.size());
    for (const CheckResult& row : results) {
        // U6 (2026-12-21 review): "[FAIL] ... (optional)" read as a
        // contradiction. A failing REQUIRED row is [FAIL]; a failing
        // advisory row is [warn]; a state row is [info] and never red.
        std::string line;
        // One allocation per row: sized for everything that can be appended
        // (prefix, name, separator, detail, suffix) before the first append.
        constexpr std::string_view kOptional = " (optional)";
        line.reserve(8 + row.name.size() + 2 + row.detail.size() + kOptional.size());
        if (row.informational) {
            line = " [info] ";
        } else if (row.ok) {
            line = " [ok]   ";
        } else if (row.required) {
            line = " [FAIL] ";
        } else {
            line = " [warn] ";
        }
        line += row.name;
        line += ": ";
        line += row.detail;
        // The suffix says "dictation works without this"; a row that is not
        // about such a feature (#88: a daemon that is up but cannot report)
        // opts out.
        if (!row.required && !row.informational && row.optional_suffix) {
            line += kOptional;
        }
        lines.push_back(std::move(line));
        if (!row.ok && !row.fix.empty()) {
            std::string fix_line;
            fix_line.reserve(13 + row.fix.size());
            fix_line += "        fix: ";
            fix_line += row.fix;
            // U7 (2026-12-21 review): decode the E-code on the fix line -
            // the catalog already holds the human text, the fix line
            // already IS the next step.
            if (!row.catalog_id.empty()) {
                const auto entry = lwf::catalog::Find(row.catalog_id);
                if (entry.has_value()) {
                    fix_line += " [";
                    fix_line += row.catalog_id;
                    fix_line += ": ";
                    fix_line += std::string(entry->message);
                    fix_line += "]";
                }
            }
            lines.push_back(std::move(fix_line));
        }
    }
    return lines;
}

}  // namespace lwf::cli
