// Doctor tests (P2-3, FR-13): the diagnosis is a pure function of gathered
// inputs - light-build honesty (E-01 required), model presence/hash rows
// (E-02/E-03), the session-dependent hotkey policy (required on X11,
// advisory on Wayland with the toggle fallback), the P1-9 permission row,
// the exit-code contract (required rows only), and the #30 mic_device
// rows (advisory flag on a configured name that matches no enumerated
// capture device, informational row naming the device the setup mic test
// exercises). Issue #88 adds the live daemon row (part 1) and the model /
// vad load rows (part 2a): a fixed reason vocabulary, required in a full
// build, informational in a light one, delegated to a daemon that already
// loaded the models, and never a path.

#include "cli/Doctor.h"
#include "cli/E2eDictation.h"
#include "cli/ModelLoad.h"
#include "cli/TriggerSocket.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <iterator>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

lwf::cli::DoctorInputs BaseInputs() {
    lwf::cli::DoctorInputs in;
    // A healthy full-build X11 desktop with everything present.
    in.session = lwf::linuxplatform::Session::X11;
    in.caps.x11_hotkey = true;
    in.caps.evdev_hotkey = false;
    in.build_has_engine = true;
    in.build_has_capture = true;
    in.build_has_vad = true;
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = true;
    in.model_expected_sha = std::string(64, 'a');
    in.model_actual_sha = std::string(64, 'a');
    in.model_size_bytes = 147964211ull;
    in.vad_model_present = true;
    // #88 (part 2a): a full build with VAD that loaded both models itself.
    in.model_load.state = lwf::cli::LoadProbe::State::Loaded;
    in.model_load.ms = 812;
    in.vad_load.state = lwf::cli::LoadProbe::State::Loaded;
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.config_exists = true;
    in.clipboard_tool = "xclip";
    in.toasts_available = true;
    in.systemd_user = true;
    in.autostart_unit_exists = false;
    in.daemon_pid = 0;
    in.data_dir_mode = "0700";
    in.config_mode = "0600";
    in.sound_cards_present = true;
    return in;
}

const lwf::cli::CheckResult* Find(const std::vector<lwf::cli::CheckResult>& rows,
                                  const std::string& name) {
    for (const auto& row : rows) {
        if (row.name == name) {
            return &row;
        }
    }
    return nullptr;
}

}  // namespace

TEST_CASE("a configured desktop passes every required check") {
    const auto rows = lwf::cli::Diagnose(BaseInputs());
    REQUIRE_FALSE(rows.empty());
    CHECK(lwf::cli::AllRequiredPass(rows));
    for (const auto& row : rows) {
        if (row.required) {
            CHECK(row.ok);
        }
    }
    // #30 (d): the new mic_device rows change nothing about the existing
    // surface - every row the diagnosis had before this change is still
    // there, in a full-build input set with the two new rows added.
    for (const char* name : {"session", "speech engine (build)", "speech model", "model",
                             "hotkey backend", "evdev input group", "microphone",
                             "silence gating (VAD)", "vad", "clipboard tool",
                             "notifications", "data dir permissions", "config",
                             "systemd user manager", "daemon", "terminal (TERM)",
                             "daemon (live)", "dictation (e2e)"}) {
        CHECK(Find(rows, name) != nullptr);
    }
    // 14 original rows + microphone selection + test device + daemon (live)
    // (#88 part 1) + model + vad (#88 part 2a) + dictation (e2e) (#88 part 2b).
    CHECK(rows.size() == 20);
}

TEST_CASE("VAD doctor row does not pass when a model exists but the binary lacks ONNX support") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.build_has_vad = false;       // model file alone is not enough
    in.vad_model_present = true;

    const auto rows = lwf::cli::Diagnose(in);
    const auto* vad = Find(rows, "silence gating (VAD)");
    REQUIRE(vad != nullptr);
    CHECK_FALSE(vad->ok);
    CHECK_FALSE(vad->required);
    CHECK(vad->detail.find("built without ONNX VAD") != std::string::npos);
    CHECK(vad->fix.find("LWF_REQUIRE_VAD=ON") != std::string::npos);
}

TEST_CASE("VAD doctor row reports a missing model when the provider is compiled") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.build_has_vad = true;
    in.vad_model_present = false;

    const auto rows = lwf::cli::Diagnose(in);
    const auto* vad = Find(rows, "silence gating (VAD)");
    REQUIRE(vad != nullptr);
    CHECK_FALSE(vad->ok);
    // The detail names the exact file (more actionable than "model is
    // missing"): "Silero VAD provider built, but silero_vad.onnx is missing".
    CHECK(vad->detail.find("silero_vad.onnx is missing") != std::string::npos);
}

TEST_CASE("light build fails the required engine row with E-01") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.build_has_engine = false;
    in.build_has_capture = false;
    const auto rows = lwf::cli::Diagnose(in);
    const auto* engine = Find(rows, "speech engine (build)");
    REQUIRE(engine != nullptr);
    CHECK_FALSE(engine->ok);
    CHECK(engine->required);
    CHECK(engine->catalog_id == "E-01");
    CHECK(engine->fix.find("LWF_BUILD_FULL=ON") != std::string::npos);
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
    // the model row is NOT required in a build that cannot transcribe
    const auto* model = Find(rows, "speech model");
    REQUIRE(model != nullptr);
    CHECK_FALSE(model->required);
}

TEST_CASE("missing model in a full build fails with E-02 and a fix command") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.model_exists = false;
    const auto rows = lwf::cli::Diagnose(in);
    const auto* model = Find(rows, "speech model");
    REQUIRE(model != nullptr);
    CHECK_FALSE(model->ok);
    CHECK(model->required);
    CHECK(model->catalog_id == "E-02");
    CHECK(model->fix == "local-wisper-flow model install");
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
}

TEST_CASE("hash mismatch fails with E-03") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.model_actual_sha = std::string(64, 'b');
    const auto rows = lwf::cli::Diagnose(in);
    const auto* model = Find(rows, "speech model");
    REQUIRE(model != nullptr);
    CHECK_FALSE(model->ok);
    CHECK(model->catalog_id == "E-03");
}

TEST_CASE("hotkey policy: required on X11, advisory on Wayland and headless") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.caps.x11_hotkey = false;
    in.session = lwf::linuxplatform::Session::X11;
    auto rows = lwf::cli::Diagnose(in);
    const auto* hotkey = Find(rows, "hotkey backend");
    REQUIRE(hotkey != nullptr);
    CHECK_FALSE(hotkey->ok);
    CHECK(hotkey->required);
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));

    in.session = lwf::linuxplatform::Session::Wayland;
    in.caps.x11_hotkey = true;  // irrelevant on Wayland
    in.caps.evdev_hotkey = false;
    rows = lwf::cli::Diagnose(in);
    hotkey = Find(rows, "hotkey backend");
    REQUIRE(hotkey != nullptr);
    CHECK_FALSE(hotkey->ok);
    CHECK_FALSE(hotkey->required);  // the --trigger fallback keeps dictation reachable
    CHECK(hotkey->catalog_id == "E-05");
    CHECK(lwf::cli::AllRequiredPass(rows));

    in.caps.evdev_hotkey = true;
    in.evdev_enabled = false;
    rows = lwf::cli::Diagnose(in);
    hotkey = Find(rows, "hotkey backend");
    REQUIRE(hotkey != nullptr);
    CHECK_FALSE(hotkey->ok);
    CHECK(hotkey->detail.find("available but disabled") != std::string::npos);

    in.evdev_enabled = true;
    rows = lwf::cli::Diagnose(in);
    hotkey = Find(rows, "hotkey backend");
    REQUIRE(hotkey != nullptr);
    CHECK(hotkey->ok);
    CHECK(hotkey->detail.find("evdev enabled") != std::string::npos);
}

TEST_CASE("data dir permissions are required (P1-9 contract)") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.data_dir_mode = "0755";
    auto rows = lwf::cli::Diagnose(in);
    const auto* perms = Find(rows, "data dir permissions");
    REQUIRE(perms != nullptr);
    CHECK_FALSE(perms->ok);
    CHECK(perms->required);
    CHECK(perms->fix.find("chmod 700") != std::string::npos);
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));

    in.data_dir_mode = "0700";
    in.config_mode = "0644";
    rows = lwf::cli::Diagnose(in);
    perms = Find(rows, "data dir permissions");
    REQUIRE(perms != nullptr);
    CHECK_FALSE(perms->ok);
    CHECK(perms->fix.find("chmod 600") != std::string::npos);
}

TEST_CASE("corrupt config fails with E-14") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.config_ok = false;
    const auto rows = lwf::cli::Diagnose(in);
    const auto* config = Find(rows, "config");
    REQUIRE(config != nullptr);
    CHECK_FALSE(config->ok);
    CHECK(config->required);
    CHECK(config->catalog_id == "E-14");
}

TEST_CASE("advisory rows can be red without failing doctor") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.clipboard_tool = "";
    in.toasts_available = false;
    in.vad_model_present = false;
    in.sound_cards_present = false;
    in.systemd_user = false;
    const auto rows = lwf::cli::Diagnose(in);
    CHECK(lwf::cli::AllRequiredPass(rows));
    int red = 0;
    for (const auto& row : rows) {
        if (!row.ok) {
            CHECK_FALSE(row.required);
            ++red;
        }
    }
    CHECK(red >= 4);
}

TEST_CASE("the systemd row reports a present unit truthfully (R14-2)") {
    // The .deb path installs the unit system-wide (/usr/lib/systemd/user)
    // without writing the user-level unit file - the row must say the unit
    // is present, not "not configured".
    lwf::cli::DoctorInputs in = BaseInputs();
    in.autostart_unit_exists = true;
    auto rows = lwf::cli::Diagnose(in);
    const auto* systemd = Find(rows, "systemd user manager");
    REQUIRE(systemd != nullptr);
    CHECK(systemd->ok);
    CHECK(systemd->detail.find("unit present") != std::string::npos);
    CHECK(systemd->detail.find("not configured") == std::string::npos);

    in.autostart_unit_exists = false;
    rows = lwf::cli::Diagnose(in);
    systemd = Find(rows, "systemd user manager");
    REQUIRE(systemd != nullptr);
    CHECK(systemd->detail.find("not configured") != std::string::npos);
}

TEST_CASE("FormatChecks marks failures with a fix line and advisory rows") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.model_exists = false;
    const auto rows = lwf::cli::Diagnose(in);
    const auto lines = lwf::cli::FormatChecks(rows);
    REQUIRE_FALSE(lines.empty());
    bool saw_model_fix = false;
    bool saw_optional_marker = false;
    for (const std::string& line : lines) {
        if (line.find("speech model") != std::string::npos && line.find("[FAIL]") != std::string::npos) {
            saw_model_fix = true;
        }
        if (line.find("(optional)") != std::string::npos) {
            saw_optional_marker = true;
        }
    }
    CHECK(saw_model_fix);
    CHECK(saw_optional_marker);
    // every FAIL row with a fix prints the fix line
    for (const auto& row : rows) {
        if (!row.ok && !row.fix.empty()) {
            const auto it = std::find_if(lines.begin(), lines.end(), [&](const std::string& l) {
                return l.find(row.fix) != std::string::npos;
            });
            CHECK(it != lines.end());
        }
    }
}

TEST_CASE("#30: mic_device set and present - no flag, the info row names it") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.mic_device = "USB Mic";
    in.capture_devices = {"Built-in Mic", "USB Mic"};
    const auto rows = lwf::cli::Diagnose(in);
    const auto* selection = Find(rows, "microphone selection");
    REQUIRE(selection != nullptr);
    CHECK(selection->ok);
    CHECK_FALSE(selection->required);  // advisory: consistent with the microphone row
    CHECK(selection->fix.empty());
    const auto* test_device = Find(rows, "microphone test device");
    REQUIRE(test_device != nullptr);
    CHECK(test_device->informational);
    CHECK(test_device->ok);
    CHECK(test_device->detail.find("USB Mic") != std::string::npos);
    CHECK(lwf::cli::AllRequiredPass(rows));
}

TEST_CASE("#30: mic_device set but absent - flagged advisory, doctor stays green") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.mic_device = "Gone Mic";
    in.capture_devices = {"Built-in Mic"};
    const auto rows = lwf::cli::Diagnose(in);
    const auto* selection = Find(rows, "microphone selection");
    REQUIRE(selection != nullptr);
    CHECK_FALSE(selection->ok);
    CHECK_FALSE(selection->required);  // dictation still works on the default
    CHECK(selection->catalog_id == "E-10");
    CHECK_FALSE(selection->fix.empty());
    // advisory red never gates the exit code
    CHECK(lwf::cli::AllRequiredPass(rows));
    // the info row still names the configured device
    const auto* test_device = Find(rows, "microphone test device");
    REQUIRE(test_device != nullptr);
    CHECK(test_device->informational);
    CHECK(test_device->detail.find("Gone Mic") != std::string::npos);
}

TEST_CASE("#30: mic_device empty (default) - no flag, the default is always OK") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.capture_devices = {"Built-in Mic"};
    const auto rows = lwf::cli::Diagnose(in);
    const auto* selection = Find(rows, "microphone selection");
    REQUIRE(selection != nullptr);
    CHECK(selection->ok);
    CHECK(selection->fix.empty());
    CHECK(lwf::cli::AllRequiredPass(rows));
    const auto* test_device = Find(rows, "microphone test device");
    REQUIRE(test_device != nullptr);
    CHECK(test_device->detail.find("default") != std::string::npos);
    // a capture list alone (without a configured name) never trips anything
}

TEST_CASE("#30: a light build emits no mic_device rows - nothing to enumerate") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.build_has_engine = false;
    in.build_has_capture = false;
    in.mic_device = "Cannot Verify";  // set or not: a light build cannot check it
    const auto rows = lwf::cli::Diagnose(in);
    CHECK(Find(rows, "microphone selection") == nullptr);
    CHECK(Find(rows, "microphone test device") == nullptr);
    // the E-01 microphone row owns the light-build story
    const auto* microphone = Find(rows, "microphone");
    REQUIRE(microphone != nullptr);
    CHECK_FALSE(microphone->ok);
    CHECK(microphone->catalog_id == "E-01");
}

// Issue #55: the honest cloud STT row - present only for a cloud provider
// selection, advisory (local dictation keeps working), and each degrade
// reason (no libcurl transport in the build / consent not accepted / key
// not in the environment) gets its own wording with a fix.
TEST_CASE("#55: a cloud provider verdict row is emitted only for a cloud selection") {
    lwf::cli::DoctorInputs in = BaseInputs();
    const auto rows = lwf::cli::Diagnose(in);
    CHECK(Find(rows, "cloud STT (gnani)") == nullptr);
    CHECK(Find(rows, "cloud STT (elevenlabs)") == nullptr);
    CHECK(Find(rows, "cloud STT (muse)") == nullptr);
}

TEST_CASE("#55: cloud STT row is green when transport, consent and key are all present") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.stt_provider = "gnani";
    in.build_has_curl = true;
    in.stt_consent = true;
    in.stt_api_key_present = true;
    const auto rows = lwf::cli::Diagnose(in);
    const auto* cloud = Find(rows, "cloud STT (gnani)");
    REQUIRE(cloud != nullptr);
    CHECK(cloud->ok);
    CHECK_FALSE(cloud->required);  // advisory: local dictation keeps working
    CHECK(cloud->detail == "libcurl transport, consent accepted, key present");
    CHECK(cloud->fix.empty());
    CHECK(lwf::cli::AllRequiredPass(rows));
}

TEST_CASE("#55: no libcurl transport degrades the cloud row honestly") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.stt_provider = "elevenlabs";
    in.build_has_curl = false;
    in.stt_consent = true;
    in.stt_api_key_present = true;
    const auto rows = lwf::cli::Diagnose(in);
    const auto* cloud = Find(rows, "cloud STT (elevenlabs)");
    REQUIRE(cloud != nullptr);
    CHECK_FALSE(cloud->ok);
    CHECK_FALSE(cloud->required);  // still advisory: routing local keeps dictation
    CHECK(cloud->detail == "no libcurl transport in this build - routing local");
    CHECK_FALSE(cloud->fix.empty());
    // advisory red never gates the exit code
    CHECK(lwf::cli::AllRequiredPass(rows));
}

TEST_CASE("#55: consent and env key degrades name the exact reason") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.stt_provider = "gnani";
    in.build_has_curl = true;
    in.stt_consent = false;
    in.stt_api_key_present = true;
    {
        const auto rows = lwf::cli::Diagnose(in);
        const auto* cloud = Find(rows, "cloud STT (gnani)");
        REQUIRE(cloud != nullptr);
        CHECK_FALSE(cloud->ok);
        CHECK(cloud->detail == "consent not accepted - routing local");
        CHECK_FALSE(cloud->fix.empty());
    }
    in.stt_consent = true;
    in.stt_api_key_present = false;
    {
        const auto rows = lwf::cli::Diagnose(in);
        const auto* cloud = Find(rows, "cloud STT (gnani)");
        REQUIRE(cloud != nullptr);
        CHECK_FALSE(cloud->ok);
        // env var names only - never a key value, never an endpoint
        CHECK(cloud->detail == "GNANI_API_KEY not set - routing local");
        CHECK(cloud->fix.find("GNANI_API_KEY") != std::string::npos);
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
}

// ---- Issue #88 (part 1): the "daemon (live)" row -------------------------
namespace {

using lwf::cli::trigger::DaemonStatus;
using StatusOutcome = lwf::cli::DoctorInputs::DaemonProbe;

// A daemon that answered the probe with the given live status.
lwf::cli::DoctorInputs LiveDaemon(const DaemonStatus& status, int pid = 4242) {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.daemon_pid = pid;
    in.daemon_probe.outcome = lwf::cli::DoctorInputs::DaemonProbe::Answered;
    in.daemon_probe.status = status;
    return in;
}

DaemonStatus HealthyX11() {
    using namespace lwf::cli::trigger::status;
    return {kEngineReady, kVadActive, kCaptureOk, kHotkeyX11, kInjectionXtest, kStateIdle,
            kDictationEnabled};
}

}  // namespace

TEST_CASE("#88: a healthy live daemon is a required row that passes") {
    const auto rows = lwf::cli::Diagnose(LiveDaemon(HealthyX11()));
    const auto* live = Find(rows, "daemon (live)");
    REQUIRE(live != nullptr);
    CHECK(live->required);
    CHECK(live->ok);
    CHECK_FALSE(live->informational);
    CHECK(live->fix.empty());
    CHECK(lwf::cli::AllRequiredPass(rows));
    CHECK(live->detail.find("pid 4242 reports a backend that can dictate") == 0);
    // one human-readable line per reported field
    for (const char* field : {"engine: ready", "vad: active", "capture: ok", "hotkey: x11",
                              "injection: xtest", "state: idle", "dictation: enabled"}) {
        CHECK(live->detail.find(field) != std::string::npos);
    }
    // injection=xtest means the XTest paste path is enabled for this session
    // - a capability, not a verified paste.
    CHECK(live->detail.find("injection: xtest (XTest paste is enabled for this session)") !=
          std::string::npos);
    // capture=ok is the daemon's start-up verdict only (the flag its capture
    // constructor sets; nothing updates it when the device is lost later),
    // so the line claims exactly that and not an open microphone "now".
    CHECK(live->detail.find("capture: ok (microphone opened when the daemon started; a later "
                            "device loss is not reported here)") != std::string::npos);
    // the row renders as one [ok] line followed by its field lines
    const auto lines = lwf::cli::FormatChecks(rows);
    const auto it = std::find_if(lines.begin(), lines.end(), [](const std::string& l) {
        return l.find("daemon (live)") != std::string::npos;
    });
    REQUIRE(it != lines.end());
    CHECK(it->find(" [ok]   ") == 0);
    CHECK(it->find("(optional)") == std::string::npos);
}

TEST_CASE("#88: a daemon whose model failed to load fails doctor") {
    DaemonStatus status = HealthyX11();
    status.engine = lwf::cli::trigger::status::kEngineModelLoadFailed;
    const auto rows = lwf::cli::Diagnose(LiveDaemon(status));
    const auto* live = Find(rows, "daemon (live)");
    REQUIRE(live != nullptr);
    CHECK(live->required);
    CHECK_FALSE(live->ok);
    CHECK(live->detail.find("model_load_failed") != std::string::npos);
    CHECK(live->fix.find("restart the daemon") != std::string::npos);
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
}

TEST_CASE("#88: an engineless daemon fails only a full install") {
    DaemonStatus status = HealthyX11();
    status.engine = lwf::cli::trigger::status::kEngineUnavailable;
    // Full install: the running daemon is the wrong binary.
    lwf::cli::DoctorInputs full = LiveDaemon(status);
    const auto full_rows = lwf::cli::Diagnose(full);
    const auto* live = Find(full_rows, "daemon (live)");
    REQUIRE(live != nullptr);
    CHECK(live->required);
    CHECK_FALSE(live->ok);
    CHECK(live->fix.find("restart the daemon") != std::string::npos);
    // Core build: the E-01 row owns that failure; the live row stays green.
    lwf::cli::DoctorInputs core = LiveDaemon(status);
    core.build_has_engine = false;
    const auto core_rows = lwf::cli::Diagnose(core);
    const auto* core_live = Find(core_rows, "daemon (live)");
    REQUIRE(core_live != nullptr);
    CHECK(core_live->ok);
    CHECK(core_live->detail.find("engine: unavailable") != std::string::npos);
}

TEST_CASE("#88: a daemon without microphone capture fails doctor") {
    DaemonStatus status = HealthyX11();
    status.capture = lwf::cli::trigger::status::kCaptureUnavailable;
    // A capture-capable doctor: the daemon's own E-10 state is its problem.
    const auto rows = lwf::cli::Diagnose(LiveDaemon(status));
    const auto* live = Find(rows, "daemon (live)");
    REQUIRE(live != nullptr);
    CHECK(live->required);
    CHECK_FALSE(live->ok);
    CHECK_FALSE(live->informational);
    CHECK(live->detail.find("capture: unavailable") != std::string::npos);
    CHECK(live->detail.find("the daemon has no microphone capture") != std::string::npos);
    CHECK(live->fix.find("microphone") != std::string::npos);
    CHECK(live->fix.find("restart the daemon") != std::string::npos);
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
    // The failure stacks with the engine's: a model that failed to load
    // AND no microphone names both, and the first problem keeps the fix.
    status.engine = lwf::cli::trigger::status::kEngineModelLoadFailed;
    const auto both_rows = lwf::cli::Diagnose(LiveDaemon(status));
    const auto* both = Find(both_rows, "daemon (live)");
    REQUIRE(both != nullptr);
    CHECK_FALSE(both->ok);
    CHECK(both->detail.find("the speech model failed to load in the daemon; the daemon has no "
                            "microphone capture") != std::string::npos);
    CHECK(both->fix.find("speech model row") != std::string::npos);
    // A core doctor against a CORE daemon. A light build has no engine, so
    // it always answers engine=unavailable: that daemon has no capture by
    // build and the doctor's microphone row already reports it (E-01) - the
    // live row does not pile a second, misleading "connect a microphone"
    // onto it.
    status.engine = lwf::cli::trigger::status::kEngineUnavailable;
    lwf::cli::DoctorInputs core = LiveDaemon(status);
    core.build_has_engine = false;
    core.build_has_capture = false;
    const auto core_rows = lwf::cli::Diagnose(core);
    const auto* core_live = Find(core_rows, "daemon (live)");
    REQUIRE(core_live != nullptr);
    CHECK(core_live->ok);
    CHECK(core_live->fix.empty());
    CHECK(core_live->detail.find("capture: unavailable") != std::string::npos);
    // A core doctor against a FULL daemon that could not open its
    // microphone. This doctor cannot capture either, but the daemon's
    // engine token proves the daemon has capture code (only a light build
    // answers engine=unavailable), so the missing microphone is the
    // daemon's own failure and the row fails.
    status.engine = lwf::cli::trigger::status::kEngineReady;
    lwf::cli::DoctorInputs light = LiveDaemon(status);
    light.build_has_engine = false;
    light.build_has_capture = false;
    const auto light_rows = lwf::cli::Diagnose(light);
    const auto* light_live = Find(light_rows, "daemon (live)");
    REQUIRE(light_live != nullptr);
    CHECK_FALSE(light_live->ok);
    CHECK(light_live->detail.find("the daemon has no microphone capture") != std::string::npos);
    CHECK(light_live->fix.find("restart the daemon") != std::string::npos);
}

TEST_CASE("#88: no working hotkey fails on X11 and is advisory elsewhere") {
    using lwf::linuxplatform::Session;
    for (const auto dead : {lwf::cli::trigger::status::kHotkeyNone,
                            lwf::cli::trigger::status::kHotkeyX11Ungrabbed}) {
        DaemonStatus status = HealthyX11();
        status.hotkey = dead;
        lwf::cli::DoctorInputs x11 = LiveDaemon(status);
        x11.session = Session::X11;
        const auto x11_rows = lwf::cli::Diagnose(x11);
        const auto* live = Find(x11_rows, "daemon (live)");
        REQUIRE(live != nullptr);
        CHECK_FALSE(live->ok);
        CHECK(live->required);
        CHECK(live->fix.find("graphical session") != std::string::npos);

        // Wayland and headless: --trigger toggle keeps dictation reachable.
        for (const Session session : {Session::Wayland, Session::Headless}) {
            lwf::cli::DoctorInputs other = LiveDaemon(status);
            other.session = session;
            const auto other_rows = lwf::cli::Diagnose(other);
            const auto* advisory = Find(other_rows, "daemon (live)");
            REQUIRE(advisory != nullptr);
            CHECK(advisory->ok);
            CHECK(advisory->detail.find(std::string(dead)) != std::string::npos);
        }
    }
    // The mirror of the hotkey policy: on X11 an evdev listener still dicts.
    DaemonStatus evdev = HealthyX11();
    evdev.hotkey = lwf::cli::trigger::status::kHotkeyEvdev;
    evdev.injection = lwf::cli::trigger::status::kInjectionWaylandManual;
    CHECK(Find(lwf::cli::Diagnose(LiveDaemon(evdev)), "daemon (live)")->ok);
}

TEST_CASE("#88: a paused daemon is reported loudly but does not fail doctor") {
    DaemonStatus status = HealthyX11();
    status.dictation = lwf::cli::trigger::status::kDictationPaused;
    const auto rows = lwf::cli::Diagnose(LiveDaemon(status));
    const auto* live = Find(rows, "daemon (live)");
    REQUIRE(live != nullptr);
    CHECK(live->ok);
    CHECK(live->required);
    CHECK(lwf::cli::AllRequiredPass(rows));
    CHECK(live->detail.find("dictation is PAUSED (advisory)") != std::string::npos);
    CHECK(live->detail.find("dictation: paused - the hotkey and --trigger toggle are ignored") !=
          std::string::npos);
}

// Without an answer the live row never gates the exit code, but it is
// green only when there is demonstrably nothing to report on. A daemon that
// is up and cannot report is advisory-red: doctor could not verify the live
// backend, and the earlier green [info] hid exactly that.
TEST_CASE("#88: without an answer the live row is informational only when nothing is up") {
    using lwf::cli::DoctorInputs;
    const auto rendered = [](const std::vector<lwf::cli::CheckResult>& rows) {
        const auto lines = lwf::cli::FormatChecks(rows);
        const auto it = std::find_if(lines.begin(), lines.end(), [](const std::string& l) {
            return l.find("daemon (live)") != std::string::npos;
        });
        REQUIRE(it != lines.end());
        return *it;
    };
    // Nothing listens, no lock-file pid: not running, with the start command.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 0;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::Unreachable;
        in.daemon_probe.error = "daemon not reachable (/run/user/1000/localwisperflow.sock)";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        CHECK(live->informational);
        CHECK(live->ok);
        CHECK_FALSE(live->required);
        CHECK(live->detail.find("not running") == 0);
        CHECK(live->detail.find("--daemon") != std::string::npos);
        CHECK(rendered(rows).find(" [info] ") == 0);
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    // The report gathers inputs without probing: it must say so, not
    // "not running" - and not turn red even though it knows a pid.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 7;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::NotRun;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        CHECK(live->informational);
        CHECK(live->ok);
        CHECK(live->detail.find("not probed on this surface") == 0);
        CHECK(rendered(rows).find(" [info] ") == 0);
    }
    // Everything below is a daemon that is up but cannot report: [warn],
    // advisory (not required), counted in the red tally, with a fix line.
    const auto advisory_red = [](const lwf::cli::CheckResult& live) {
        CHECK_FALSE(live.informational);
        CHECK_FALSE(live.ok);
        CHECK_FALSE(live.required);
        CHECK_FALSE(live.fix.empty());
    };
    // A pid but no socket: the daemon runs somewhere this session cannot
    // reach.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 7;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::Unreachable;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        advisory_red(*live);
        CHECK(live->detail.find("running (pid 7) but its trigger socket is not reachable") == 0);
        CHECK(live->fix.find("restart the daemon") != std::string::npos);
        CHECK(rendered(rows).find(" [warn] ") == 0);
        // Advisory: doctor's exit code is still decided by the required rows.
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    // A daemon too old for the command.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 7;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::NoStatus;
        in.daemon_probe.error = lwf::cli::trigger::kErrUnknownCommand;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        advisory_red(*live);
        CHECK(live->detail.find("running (pid 7) but too old to report status") == 0);
        CHECK(live->fix.find("restart it so the new daemon takes over") == 0);
        CHECK(rendered(rows).find(" [warn] ") == 0);
        // Pinned end to end: this [warn] row carries no "(optional)". That
        // suffix names a feature dictation works without; on a row that says
        // "doctor could not verify the live daemon" it would read as
        // "verifying the daemon is optional" - the opposite of the warning.
        CHECK(rendered(rows) ==
              " [warn] daemon (live): running (pid 7) but too old to report status (it predates "
              "the status command)");
    }
    // A stalled daemon (client deadline) and an unreadable line.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 7;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::NoStatus;
        in.daemon_probe.error = "no reply from the daemon";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        advisory_red(*live);
        CHECK(live->detail ==
              "running (pid 7) but sent no usable status: no reply from the daemon");
        CHECK(live->fix.find("restart the daemon") != std::string::npos);
        CHECK(rendered(rows).find(" [warn] ") == 0);
    }
    // The socket accepted but the lock file names no pid: something is up.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 0;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::NoStatus;
        in.daemon_probe.error = "no reply from the daemon";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        advisory_red(*live);
        CHECK(live->detail.find("a daemon is listening (its lock file does not identify it) but "
                                "sent no usable status") == 0);
    }
    // An inconsistent input (Answered without a status) is handled as an
    // unanswered probe: red, with a named reason - never a double space or
    // an empty error where the reply should be.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 7;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::Answered;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        advisory_red(*live);
        CHECK(live->detail == "running (pid 7) but sent no usable status: an empty reply");
        CHECK(live->detail.find("  ") == std::string::npos);
        CHECK(live->detail.find(":  ") == std::string::npos);
    }
    // The same fixed phrase when a NoStatus input carries no reply text.
    {
        DoctorInputs in = BaseInputs();
        in.daemon_pid = 7;
        in.daemon_probe.outcome = DoctorInputs::DaemonProbe::NoStatus;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* live = Find(rows, "daemon (live)");
        REQUIRE(live != nullptr);
        advisory_red(*live);
        CHECK(live->detail == "running (pid 7) but sent no usable status: an empty reply");
    }
    // The red tally doctor prints ("N advisory row(s) red") counts ok=false
    // rows: an up-but-unreporting daemon adds exactly one to it, where the
    // old [info] row (ok=true) added none.
    {
        const auto red = [](const lwf::cli::DoctorInputs& in) {
            int n = 0;
            for (const auto& row : lwf::cli::Diagnose(in)) {
                if (!row.ok) {
                    ++n;
                }
            }
            return n;
        };
        DoctorInputs too_old = BaseInputs();
        too_old.daemon_pid = 7;
        too_old.daemon_probe.outcome = DoctorInputs::DaemonProbe::NoStatus;
        too_old.daemon_probe.error = lwf::cli::trigger::kErrUnknownCommand;
        DoctorInputs stopped = BaseInputs();
        stopped.daemon_pid = 0;
        stopped.daemon_probe.outcome = DoctorInputs::DaemonProbe::Unreachable;
        CHECK(red(too_old) == red(stopped) + 1);
    }
}

// ---- Issue #88 (part 2a): the "model" and "vad" load rows -----------------
// A FULL build's doctor loads the speech model and the VAD model through the
// daemon's own factories and renders what happened from a fixed vocabulary;
// a light build cannot, and says so. The gatherer (Mains.cpp) reports facts
// (LoadProbe); Diagnose alone turns them into words, so no loader message -
// which carries the model path - can ever reach a line.
namespace {

using LoadState = lwf::cli::LoadProbe::State;

const char* const kLightBuildDetail =
    "not checked in this build - the speech engine row above says why";
const char* const kNotRunDetail = "not checked on this surface (run: local-wisper-flow doctor)";
const char* const kVadCompiledOutDetail =
    "not checked in this build - VAD support was not compiled in (ONNX Runtime was missing "
    "when this binary was built; see docs/UBUNTU_DEPS.md)";
const char* const kByDaemonDetail = "loaded by the running daemon";

// The one rendered line of a named row (its detail line, not its fix line),
// byte-identical to what FormatChecks prints for it - including the
// "(optional)" suffix the formatter gives a non-required, non-informational
// row that has not opted out (the advisory vad load row since review round 3).
std::string RenderedRow(const std::vector<lwf::cli::CheckResult>& rows, const char* name) {
    const auto* row = Find(rows, name);
    REQUIRE(row != nullptr);
    const char* tag = row->informational ? " [info] " : (row->ok ? " [ok]   "
                                      : (row->required ? " [FAIL] " : " [warn] "));
    std::string line = tag + std::string(name) + ": " + row->detail;
    if (!row->required && !row->informational && row->optional_suffix) {
        line += " (optional)";
    }
    return line;
}

lwf::cli::DoctorInputs NotProbed(lwf::cli::DoctorInputs in) {
    // The report's shape: a full build that never loaded (must stay fast).
    in.model_load = lwf::cli::LoadProbe{};
    in.vad_load = lwf::cli::LoadProbe{};
    return in;
}

}  // namespace

TEST_CASE("#88: the load rows are informational in a light build and required in a full build") {
    using lwf::cli::DoctorInputs;
    // Light build: nothing can be loaded, so nothing is claimed. The speech
    // engine row owns the light-build failure (E-01); these rows never gate.
    {
        DoctorInputs in = BaseInputs();
        in.build_has_engine = false;
        in.build_has_capture = false;
        in.build_has_vad = false;
        const auto rows = lwf::cli::Diagnose(in);
        for (const char* name : {"model", "vad"}) {
            const auto* row = Find(rows, name);
            REQUIRE(row != nullptr);
            CHECK(row->informational);
            CHECK(row->ok);
            CHECK_FALSE(row->required);
            CHECK(row->detail == kLightBuildDetail);
            CHECK(row->fix.empty());
            CHECK(RenderedRow(rows, name).find(" [info] ") == 0);
        }
        // The exit code is still the light build's own: only the engine row
        // is a required failure, exactly as before these rows existed.
        int required_failures = 0;
        for (const auto& row : rows) {
            if (row.required && !row.ok) {
                ++required_failures;
                CHECK(row.name == "speech engine (build)");
            }
        }
        CHECK(required_failures == 1);
        CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
    }
    // Full build: the speech model is required (without it nothing can
    // transcribe); the VAD load is advisory (review round 3: dictation works
    // without silence gating, like the presence row above it and the daemon
    // row's vad=off say) - and a load that succeeded passes either way.
    {
        const auto rows = lwf::cli::Diagnose(BaseInputs());
        const auto* model = Find(rows, "model");
        REQUIRE(model != nullptr);
        CHECK(model->required);
        CHECK_FALSE(model->informational);
        CHECK(model->ok);
        CHECK(model->fix.empty());
        const auto* vad = Find(rows, "vad");
        REQUIRE(vad != nullptr);
        CHECK_FALSE(vad->required);
        CHECK_FALSE(vad->informational);
        CHECK(vad->ok);
        CHECK(vad->fix.empty());
        CHECK(RenderedRow(rows, "model").find(" [ok]   ") == 0);
        CHECK(RenderedRow(rows, "vad").find(" [ok]   ") == 0);
        CHECK(lwf::cli::AllRequiredPass(rows));
        // No "(optional)" on a required row.
        CHECK(RenderedRow(rows, "model").find("(optional)") == std::string::npos);
    }
}

TEST_CASE("#88: a loaded model is named by its file name and load time, never its path") {
    const auto rows = lwf::cli::Diagnose(BaseInputs());
    const auto* model = Find(rows, "model");
    REQUIRE(model != nullptr);
    CHECK(model->detail == "loaded ggml-base.en.bin in 812 ms");
    CHECK(model->detail.find("/data") == std::string::npos);
    CHECK(model->detail.find('/') == std::string::npos);
    const auto* vad = Find(rows, "vad");
    REQUIRE(vad != nullptr);
    CHECK(vad->detail == "loaded");
    // A zero duration and an unknown name render without oddities.
    lwf::cli::DoctorInputs in = BaseInputs();
    in.model_load.ms = 0;
    in.model_path = "/data/models/";
    const auto odd = lwf::cli::Diagnose(in);
    const auto* odd_model = Find(odd, "model");
    REQUIRE(odd_model != nullptr);
    CHECK(odd_model->detail == "loaded the speech model in 0 ms");
}

TEST_CASE("#88: the model row names each reason class from a fixed vocabulary and fails doctor") {
    struct Shape {
        LoadState state;
        const char* expected_sha;  // "" = unpinned
        const char* actual_sha;
        const char* detail;
        const char* fix;
    };
    const Shape shapes[] = {
        {LoadState::MissingFile, "", "", "missing file", "local-wisper-flow model install"},
        {LoadState::UnreadableFile, "", "", "unreadable file",
         "make the model file readable by this user (chmod u+r; the speech model row above names "
         "the file)"},
        // The bytes match the catalog pin, so the file is provably intact
        // and the loader's own environment is what failed.
        {LoadState::Rejected, "aaaa", "aaaa", "provider/backend unavailable",
         "the file matches its catalog pin, so the loader itself failed - check free memory and "
         "the loader's message printed above, then run local-wisper-flow doctor again"},
        // The bytes are NOT the pinned model: corrupt download or a different
        // file under the pinned name.
        {LoadState::Rejected, "aaaa", "bbbb", "corrupt or unsupported model",
         "local-wisper-flow model install  # re-download and verify"},
        // No pin to compare against: doctor honestly cannot say which.
        {LoadState::Rejected, "", "", "load failed",
         "the file has no catalog pin, so doctor cannot tell a corrupt download from an "
         "unsupported model - re-download it, or run local-wisper-flow model install for a "
         "pinned model"},
        {LoadState::OutOfMemory, "aaaa", "aaaa", "load failed",
         "not enough memory for this model - close other applications, or install a smaller one "
         "(local-wisper-flow model list)"},
    };
    for (const Shape& shape : shapes) {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.model_load.state = shape.state;
        in.model_expected_sha = shape.expected_sha;
        in.model_actual_sha = shape.actual_sha;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* model = Find(rows, "model");
        REQUIRE(model != nullptr);
        CHECK(model->detail == shape.detail);
        CHECK_FALSE(model->ok);
        CHECK(model->required);
        CHECK_FALSE(model->informational);
        CHECK(model->fix == shape.fix);
        CHECK(model->catalog_id.empty());  // the file-level rows own the E-codes
        CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
        CHECK(RenderedRow(rows, "model").find(" [FAIL] model: ") == 0);
        // the fix line follows the row, verbatim
        const auto lines = lwf::cli::FormatChecks(rows);
        const auto it = std::find(lines.begin(), lines.end(), "        fix: " + std::string(shape.fix));
        CHECK(it != lines.end());
    }
}

TEST_CASE("#88: the vad row names each reason class as an advisory warning; compiled out is informational") {
    struct Shape {
        LoadState state;
        const char* detail;
        const char* fix;
    };
    const Shape shapes[] = {
        {LoadState::MissingFile, "missing file",
         "scripts/install_ubuntu_deps.sh  # fetches silero_vad.onnx"},
        {LoadState::UnreadableFile, "unreadable file",
         "make the VAD model file readable by this user (chmod u+r silero_vad.onnx in the data "
         "dir's models folder)"},
        // The VAD model has no catalog pin, so a loader that rejects a
        // readable file can only be reported as the honest generic class.
        {LoadState::Rejected, "load failed",
         "re-fetch the file (scripts/install_ubuntu_deps.sh  # fetches silero_vad.onnx); if it "
         "still fails, the loader's message is printed above"},
        {LoadState::OutOfMemory, "load failed",
         "not enough memory to load the VAD model - close other applications and run "
         "local-wisper-flow doctor again"},
    };
    for (const Shape& shape : shapes) {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.vad_load.state = shape.state;
        const auto rows = lwf::cli::Diagnose(in);
        const auto* vad = Find(rows, "vad");
        REQUIRE(vad != nullptr);
        CHECK(vad->detail == shape.detail);
        CHECK_FALSE(vad->ok);
        // Review round 3: ADVISORY, like the presence row directly above and
        // the daemon (live) row's vad=off - dictation works without silence
        // gating, so a missing or rejected VAD model is a warning with its
        // fix command, never a red doctor for a setup that dictates.
        CHECK_FALSE(vad->required);
        CHECK_FALSE(vad->informational);
        CHECK(vad->fix == shape.fix);
        CHECK(vad->catalog_id.empty());
        CHECK(lwf::cli::AllRequiredPass(rows));
        CHECK(RenderedRow(rows, "vad").find(" [warn] vad: ") == 0);
        // The presence row beside it agrees: advisory, and red for the same
        // reason.
        const auto* presence = Find(rows, "silence gating (VAD)");
        REQUIRE(presence != nullptr);
        CHECK_FALSE(presence->required);
        CHECK(presence->ok == in.vad_model_present);
        // the model row is unaffected
        CHECK(Find(rows, "model")->ok);
    }
    // A full build without VAD support (no ONNX Runtime at configure time)
    // says so and never gates: dictation works without silence gating.
    {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.build_has_vad = false;
        in.vad_load.state = LoadState::Rejected;  // whatever a stale input claims
        const auto rows = lwf::cli::Diagnose(in);
        const auto* vad = Find(rows, "vad");
        REQUIRE(vad != nullptr);
        CHECK(vad->informational);
        CHECK(vad->ok);
        CHECK_FALSE(vad->required);
        CHECK(vad->detail == kVadCompiledOutDetail);
        CHECK(vad->fix.empty());
        CHECK(RenderedRow(rows, "vad").find(" [info] ") == 0);
        CHECK(lwf::cli::AllRequiredPass(rows));
        // the model row is unaffected
        CHECK(Find(rows, "model")->ok);
    }
}

TEST_CASE("#88: a surface that never loaded (the report) says so and stays informational") {
    const auto rows = lwf::cli::Diagnose(NotProbed(BaseInputs()));
    for (const char* name : {"model", "vad"}) {
        const auto* row = Find(rows, name);
        REQUIRE(row != nullptr);
        CHECK(row->informational);
        CHECK(row->ok);
        CHECK_FALSE(row->required);
        CHECK(row->detail == kNotRunDetail);
        CHECK(row->fix.empty());
        CHECK(RenderedRow(rows, name) == std::string(" [info] ") + name + ": " + kNotRunDetail);
    }
    CHECK(lwf::cli::AllRequiredPass(rows));
}

// The no-double-load rule: a daemon that already holds the models vouches
// for the rows, so doctor does not load them a second time. The delegation
// is per field - engine=ready speaks for the speech model, vad=active for
// the VAD - and a daemon whose line FAILS still fails doctor.
TEST_CASE("#88: a daemon that already loaded the models vouches for the rows - no second load") {
    using lwf::cli::trigger::status::kEngineModelLoadFailed;
    using lwf::cli::trigger::status::kEngineReady;
    using lwf::cli::trigger::status::kVadActive;
    using lwf::cli::trigger::status::kVadOff;
    // Both delegated: the probes say NotRun (doctor skipped both loads).
    {
        lwf::cli::DoctorInputs in = NotProbed(LiveDaemon(HealthyX11()));
        const auto rows = lwf::cli::Diagnose(in);
        const auto* model = Find(rows, "model");
        const auto* vad = Find(rows, "vad");
        REQUIRE(model != nullptr);
        REQUIRE(vad != nullptr);
        CHECK(model->ok);
        CHECK(model->required);
        CHECK_FALSE(model->informational);
        CHECK(model->detail == kByDaemonDetail);
        CHECK(model->fix.empty());
        // The vad row is advisory in every shape (review round 3); a
        // vouching daemon still passes it.
        CHECK(vad->ok);
        CHECK_FALSE(vad->required);
        CHECK_FALSE(vad->informational);
        CHECK(vad->detail == kByDaemonDetail);
        CHECK(vad->fix.empty());
        CHECK(RenderedRow(rows, "model") == " [ok]   model: loaded by the running daemon");
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    // Per field: a ready engine vouches for the model even though the
    // daemon's VAD is off; the VAD then comes from doctor's own load. That
    // verdict is advisory (review round 3): a missing VAD model is a warning
    // beside a vouching model, not a red doctor - dictation works without
    // silence gating, exactly as the daemon's vad=off line says.
    {
        DaemonStatus status = HealthyX11();
        status.vad = kVadOff;
        lwf::cli::DoctorInputs in = LiveDaemon(status);
        in.model_load = lwf::cli::LoadProbe{};  // skipped: delegated
        in.vad_load.state = LoadState::MissingFile;  // doctor's own verdict
        const auto rows = lwf::cli::Diagnose(in);
        CHECK(Find(rows, "model")->detail == kByDaemonDetail);
        const auto* vad = Find(rows, "vad");
        REQUIRE(vad != nullptr);
        CHECK_FALSE(vad->ok);
        CHECK_FALSE(vad->required);
        CHECK(vad->detail == "missing file");
        CHECK(RenderedRow(rows, "vad").find(" [warn] vad: missing file") == 0);
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    // The daemon vouches for the LOAD, never for the file: doctor's own
    // configured file is still triaged when the load is delegated, so one
    // that is missing or unreadable is named - and fails doctor - even
    // while the daemon dictates.
    {
        const std::pair<LoadState, const char*> shapes[] = {
            {LoadState::MissingFile, "missing file"},
            {LoadState::UnreadableFile, "unreadable file"},
        };
        for (const auto& shape : shapes) {
            lwf::cli::DoctorInputs in = LiveDaemon(HealthyX11());
            in.model_load.state = shape.first;
            const auto rows = lwf::cli::Diagnose(in);
            const auto* model = Find(rows, "model");
            REQUIRE(model != nullptr);
            CHECK_FALSE(model->ok);
            CHECK(model->required);
            CHECK(model->detail == shape.second);
            CHECK(model->detail.find(kByDaemonDetail) == std::string::npos);
            CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
            in.vad_load.state = shape.first;
            const auto vad_rows = lwf::cli::Diagnose(in);
            REQUIRE(Find(vad_rows, "vad") != nullptr);
            CHECK_FALSE(Find(vad_rows, "vad")->ok);
            CHECK(Find(vad_rows, "vad")->detail == shape.second);
        }
    }
    // A daemon whose model failed to load vouches for nothing: the model
    // row is doctor's own verdict, and the daemon (live) row still fails.
    // Its vad=active still vouches for the VAD, which doctor did not load.
    {
        DaemonStatus status = HealthyX11();
        status.engine = kEngineModelLoadFailed;
        lwf::cli::DoctorInputs in = LiveDaemon(status);  // model Loaded by doctor
        in.vad_load = lwf::cli::LoadProbe{};             // VAD skipped: delegated
        const auto rows = lwf::cli::Diagnose(in);
        const auto* model = Find(rows, "model");
        REQUIRE(model != nullptr);
        CHECK(model->ok);
        CHECK(model->detail == "loaded ggml-base.en.bin in 812 ms");
        CHECK(Find(rows, "vad")->detail == kByDaemonDetail);
        CHECK_FALSE(lwf::cli::AllRequiredPass(rows));  // the daemon's own line fails
        // A load doctor DID run is always its own verdict, never delegated:
        // the daemon's word never overwrites what this binary saw.
        in.vad_load.state = LoadState::Loaded;
        CHECK(Find(lwf::cli::Diagnose(in), "vad")->detail == "loaded");
    }
    // Delegation never hides a failing daemon line: the models are loaded
    // (by the daemon) and doctor still exits non-zero on its microphone.
    {
        DaemonStatus status = HealthyX11();
        status.capture = lwf::cli::trigger::status::kCaptureUnavailable;
        const auto rows = lwf::cli::Diagnose(NotProbed(LiveDaemon(status)));
        CHECK(Find(rows, "model")->detail == kByDaemonDetail);
        CHECK(Find(rows, "vad")->detail == kByDaemonDetail);
        CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
    }
    // An engineless daemon (a core build) vouches for nothing: doctor's own
    // load decides, and a stale NotRun would surface as the report shape.
    {
        DaemonStatus status = HealthyX11();
        status.engine = lwf::cli::trigger::status::kEngineUnavailable;
        status.vad = lwf::cli::trigger::status::kVadUnavailable;
        const auto rows = lwf::cli::Diagnose(NotProbed(LiveDaemon(status)));
        CHECK(Find(rows, "model")->detail == kNotRunDetail);
        CHECK(Find(rows, "vad")->detail == kNotRunDetail);
    }
}

TEST_CASE("#88: WhatTheDaemonLoaded reads the status line alone") {
    using lwf::cli::DoctorInputs;
    using lwf::cli::trigger::status::kCaptureOk;
    using lwf::cli::trigger::status::kDictationEnabled;
    using lwf::cli::trigger::status::kEngineModelLoadFailed;
    using lwf::cli::trigger::status::kEngineReady;
    using lwf::cli::trigger::status::kEngineUnavailable;
    using lwf::cli::trigger::status::kHotkeyX11;
    using lwf::cli::trigger::status::kInjectionXtest;
    using lwf::cli::trigger::status::kStateIdle;
    using lwf::cli::trigger::status::kVadActive;
    using lwf::cli::trigger::status::kVadOff;
    using lwf::cli::trigger::status::kVadUnavailable;
    const auto none = [](const DoctorInputs::DaemonProbeResult& probe) {
        const auto loaded = lwf::cli::WhatTheDaemonLoaded(probe);
        CHECK_FALSE(loaded.speech_model);
        CHECK_FALSE(loaded.vad);
    };
    // No answer in any shape delegates nothing.
    {
        DoctorInputs::DaemonProbeResult probe;
        none(probe);  // NotRun
        probe.outcome = DoctorInputs::DaemonProbe::Unreachable;
        none(probe);
        probe.outcome = DoctorInputs::DaemonProbe::NoStatus;
        probe.error = "ok: engine=ready vad=active";  // text, not a parsed status
        none(probe);
        probe.outcome = DoctorInputs::DaemonProbe::Answered;  // inconsistent: no status
        none(probe);
    }
    const auto answered = [](DaemonStatus status) {
        DoctorInputs::DaemonProbeResult probe;
        probe.outcome = DoctorInputs::DaemonProbe::Answered;
        probe.status = status;
        return lwf::cli::WhatTheDaemonLoaded(probe);
    };
    DaemonStatus s{kEngineReady, kVadActive, kCaptureOk, kHotkeyX11, kInjectionXtest, kStateIdle,
                   kDictationEnabled};
    CHECK(answered(s).speech_model);
    CHECK(answered(s).vad);
    s.engine = kEngineModelLoadFailed;
    CHECK_FALSE(answered(s).speech_model);
    CHECK(answered(s).vad);
    s.engine = kEngineUnavailable;
    s.vad = kVadOff;
    CHECK_FALSE(answered(s).speech_model);
    CHECK_FALSE(answered(s).vad);
    s.engine = kEngineReady;
    s.vad = kVadUnavailable;
    CHECK(answered(s).speech_model);
    CHECK_FALSE(answered(s).vad);
}

TEST_CASE("#88: RunModelLoad triages the file before the factory and drops the loader's message") {
    using lwf::cli::LoadProbe;
    using lwf::cli::ModelFileState;
    using State = LoadProbe::State;
    bool called = false;
    // A missing or unreadable file never reaches the factory.
    for (const auto& pair : {std::make_pair(ModelFileState::Missing, State::MissingFile),
                             std::make_pair(ModelFileState::Unreadable, State::UnreadableFile)}) {
        called = false;
        const LoadProbe probe = lwf::cli::RunModelLoad(pair.first, [&] { called = true; });
        CHECK(probe.state == pair.second);
        CHECK_FALSE(called);
        CHECK(probe.ms == 0);
    }
    // A factory that returns loaded the model; the duration is recorded.
    {
        const LoadProbe probe = lwf::cli::RunModelLoad(ModelFileState::Present, [] {});
        CHECK(probe.state == State::Loaded);
    }
    // What the loader says is dropped: only the throw's class survives.
    {
        const LoadProbe oom = lwf::cli::RunModelLoad(ModelFileState::Present, [] {
            throw std::bad_alloc();
        });
        CHECK(oom.state == State::OutOfMemory);
        CHECK(oom.ms == 0);
        const LoadProbe rejected = lwf::cli::RunModelLoad(ModelFileState::Present, [] {
            throw std::runtime_error(
                "LocalWhisperProvider: failed to load model '/secret/model.bin'");
        });
        CHECK(rejected.state == State::Rejected);
        CHECK(rejected.ms == 0);
        const LoadProbe alien = lwf::cli::RunModelLoad(ModelFileState::Present, [] {
            throw 42;  // a non-standard exception is still a rejection
        });
        CHECK(alien.state == State::Rejected);
    }
    // The triage alone, for a load the daemon vouches for: a file that
    // passes stays NotRun (nothing loaded here - Diagnose reads that as
    // delegated only while the daemon vouches), one that fails is named.
    {
        CHECK(lwf::cli::RunModelTriage(ModelFileState::Present).state == State::NotRun);
        CHECK(lwf::cli::RunModelTriage(ModelFileState::Present).ms == 0);
        CHECK(lwf::cli::RunModelTriage(ModelFileState::Missing).state == State::MissingFile);
        CHECK(lwf::cli::RunModelTriage(ModelFileState::Unreadable).state ==
              State::UnreadableFile);
        CHECK_FALSE(lwf::cli::TriageVerdict(ModelFileState::Present).has_value());
        CHECK(lwf::cli::TriageVerdict(ModelFileState::Missing).value() == State::MissingFile);
        CHECK(lwf::cli::TriageVerdict(ModelFileState::Unreadable).value() ==
              State::UnreadableFile);
    }
    // The verdict structure has nowhere to keep a message - pinned by the
    // type system, and by the path sweep in the next case.
    static_assert(std::is_same<decltype(LoadProbe::state), State>::value, "state is the verdict");
    static_assert(std::is_same<decltype(LoadProbe::ms), std::uint64_t>::value, "ms is a count");
}

TEST_CASE("#88: no model or vad line renders a file path") {
    using lwf::cli::DoctorInputs;
    // Paths that would be a leak if any rendered model/vad line carried
    // them: the configured model path, its directory and the data dir.
    lwf::cli::DoctorInputs in = BaseInputs();
    in.model_path = "/home/alice/.local/share/LocalWisperFlow/models/ggml-base.en.bin";
    in.data_dir = "/home/alice/.local/share/LocalWisperFlow";
    const char* const leaks[] = {"/home/alice", in.model_path.c_str(), in.data_dir.c_str()};
    const auto sweep = [&](const DoctorInputs& inputs) {
        const auto rows = lwf::cli::Diagnose(inputs);
        const auto lines = lwf::cli::FormatChecks(rows);
        for (const char* name : {"model", "vad"}) {
            const auto* row = Find(rows, name);
            REQUIRE(row != nullptr);
            // No user path reaches the reason class or the fix. (A blanket
            // "no slash" rule would be wrong: the VAD-compiled-out detail
            // points at docs/UBUNTU_DEPS.md, the same documented reference
            // the E-01 fix line makes. Each state's wording is pinned
            // byte-exact in the cases above, which is the stronger guard.)
            for (const char* leak : leaks) {
                CHECK(row->detail.find(leak) == std::string::npos);
                CHECK(row->fix.find(leak) == std::string::npos);
            }
            // ... and neither does the rendered line. The row line is
            // located by its whole label ("<tag> <name>: ") because
            // "speech model: " also ends in "model: ".
            const std::string rendered = RenderedRow(rows, name);
            const auto it = std::find(lines.begin(), lines.end(), rendered);
            REQUIRE(it != lines.end());
            for (const char* leak : leaks) {
                CHECK(it->find(leak) == std::string::npos);
            }
            if (!row->fix.empty()) {
                const auto fix = std::next(it);
                REQUIRE(fix != lines.end());
                CHECK(*fix == "        fix: " + row->fix);
                for (const char* leak : leaks) {
                    CHECK(fix->find(leak) == std::string::npos);
                }
            }
        }
    };
    const LoadState states[] = {LoadState::NotRun,          LoadState::Loaded,
                                LoadState::MissingFile,     LoadState::UnreadableFile,
                                LoadState::Rejected,        LoadState::OutOfMemory};
    // Every state under every pin fact, in a full build with VAD.
    for (const LoadState state : states) {
        for (const char* pin : {"", "aaaa"}) {
            DoctorInputs full = in;
            full.model_load.state = state;
            full.vad_load.state = state;
            full.model_expected_sha = pin;
            full.model_actual_sha = pin[0] == '\0' ? "" : "bbbb";
            sweep(full);
        }
    }
    // Light, VAD compiled out, delegated.
    DoctorInputs light = in;
    light.build_has_engine = false;
    light.build_has_vad = false;
    sweep(light);
    DoctorInputs no_vad = in;
    no_vad.build_has_vad = false;
    sweep(no_vad);
    sweep(NotProbed(LiveDaemon(HealthyX11())));
}

// ---- Issue #88 (part 2b): the "dictation (e2e)" row -----------------------
namespace {

using lwf::cli::e2e::Outcome;

// A doctor --e2e run whose test ended with the given outcome.
lwf::cli::DoctorInputs E2eRun(Outcome outcome, std::size_t words = 0, std::uint64_t ms = 0,
                              const std::string& error = "") {
    lwf::cli::DoctorInputs in = LiveDaemon(HealthyX11());
    in.e2e.outcome = outcome;
    in.e2e.words = words;
    in.e2e.ms = ms;
    in.e2e.error = error;
    return in;
}

}  // namespace

TEST_CASE("#88: the dictation (e2e) row is informational when not run and required once doctor --e2e was given") {
    using lwf::cli::DoctorInputs;
    // Plain doctor, the report, the TUI: no test was asked for, so the row
    // says so and never gates - and never counts as a red advisory row.
    {
        const auto rows = lwf::cli::Diagnose(BaseInputs());
        const auto* row = Find(rows, "dictation (e2e)");
        REQUIRE(row != nullptr);
        CHECK(row->informational);
        CHECK(row->ok);
        CHECK_FALSE(row->required);
        CHECK(row->fix.empty());
        CHECK(RenderedRow(rows, "dictation (e2e)") ==
              " [info] dictation (e2e): not run (opt in with: local-wisper-flow doctor --e2e)");
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    // The report's shape (a full build that never loaded) carries the same row.
    {
        const auto rows = lwf::cli::Diagnose(NotProbed(LiveDaemon(HealthyX11())));
        CHECK(RenderedRow(rows, "dictation (e2e)").find(" [info] ") == 0);
    }
    // doctor --e2e: the row is required - a green test passes it...
    {
        const auto rows = lwf::cli::Diagnose(E2eRun(Outcome::Words, 3, 1200));
        const auto* row = Find(rows, "dictation (e2e)");
        REQUIRE(row != nullptr);
        CHECK(row->required);
        CHECK_FALSE(row->informational);
        CHECK(row->ok);
        CHECK(row->fix.empty());
        CHECK(lwf::cli::AllRequiredPass(rows));
        CHECK(RenderedRow(rows, "dictation (e2e)").find(" [ok]   ") == 0);
    }
    // ... and every other outcome fails it, whatever the rest of the
    // diagnosis says (a healthy daemon and desktop otherwise).
    for (const Outcome outcome : {Outcome::Unreachable, Outcome::TooOld, Outcome::Malformed,
                                  Outcome::NoSpeech, Outcome::TimedOut, Outcome::SttError,
                                  Outcome::SttEmpty, Outcome::NoEngine, Outcome::MicUnavailable,
                                  Outcome::Cancelled, Outcome::DictationInProgress, Outcome::Paused}) {
        const auto rows = lwf::cli::Diagnose(E2eRun(outcome, 0, 10000, "err: no-test"));
        const auto* row = Find(rows, "dictation (e2e)");
        REQUIRE(row != nullptr);
        CHECK(row->required);
        CHECK_FALSE(row->ok);
        CHECK_FALSE(row->fix.empty());
        CHECK(RenderedRow(rows, "dictation (e2e)").find(" [FAIL] ") == 0);
        CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
        // No "(optional)" on a required failure.
        CHECK(RenderedRow(rows, "dictation (e2e)").find("(optional)") == std::string::npos);
    }
}

TEST_CASE("#88: the dictation (e2e) row names every outcome from a fixed vocabulary and gates the exit code") {
    using lwf::cli::DoctorInputs;
    struct Case {
        Outcome outcome;
        std::size_t words;
        std::uint64_t ms;
        const char* error;
        const char* line;
        const char* fix;
    };
    const Case cases[] = {
        {Outcome::Words, 3, 1200, "",
         " [ok]   dictation (e2e): 3 words recognised in 1200 ms (engine=ready, injection=xtest)",
         ""},
        {Outcome::Words, 1, 0, "",
         " [ok]   dictation (e2e): 1 word recognised in 0 ms (engine=ready, injection=xtest)",
         ""},
        {Outcome::NoSpeech, 0, 10000, "",
         " [FAIL] dictation (e2e): no speech detected - speak after the prompt (VAD gated 10 s of audio)",
         "speak a short sentence right after the \"listening\" line, while the window is open; check "
         "the microphone is not muted and that the microphone row above is green"},
        {Outcome::NoSpeech, 0, 4300, "",
         " [FAIL] dictation (e2e): no speech detected - speak after the prompt (VAD gated 4.3 s of audio)",
         "speak a short sentence right after the \"listening\" line, while the window is open; check "
         "the microphone is not muted and that the microphone row above is green"},
        {Outcome::TimedOut, 0, 0, "",
         " [FAIL] dictation (e2e): the daemon did not answer in time",
         "the daemon did not finish the test - if this repeats, restart the daemon (systemctl --user "
         "restart localwisperflow.service, or relaunch local-wisper-flow --daemon) and run "
         "local-wisper-flow doctor --e2e again"},
        {Outcome::SttError, 0, 0, "",
         " [FAIL] dictation (e2e): transcription failed (the engine returned an error)",
         "the engine failed while transcribing - read the engine error line in the daemon's log "
         "(logs/lwf.log under the data dir), fix what it names, then run local-wisper-flow doctor "
         "--e2e again"},
        {Outcome::SttEmpty, 0, 0, "",
         " [FAIL] dictation (e2e): transcription failed (the engine returned no text)",
         "speech was heard but nothing was recognised - speak a full sentence a little louder and "
         "run local-wisper-flow doctor --e2e again; if this repeats, try a larger model "
         "(local-wisper-flow model list)"},
        {Outcome::NoEngine, 0, 0, "",
         " [FAIL] dictation (e2e): transcription failed (the daemon has no speech engine)",
         "fix the daemon (live) row above first - it names why the daemon cannot transcribe - then "
         "run local-wisper-flow doctor --e2e again"},
        {Outcome::MicUnavailable, 0, 0, "",
         " [FAIL] dictation (e2e): microphone unavailable",
         "connect or unmute a microphone, restart the daemon (systemctl --user restart "
         "localwisperflow.service, or relaunch local-wisper-flow --daemon), then run "
         "local-wisper-flow doctor --e2e again"},
        {Outcome::Cancelled, 0, 0, "",
         " [FAIL] dictation (e2e): cancelled (Escape or the cancel chord)",
         "run local-wisper-flow doctor --e2e again and let the test finish - Escape or the cancel "
         "chord ends it like any dictation"},
        {Outcome::DictationInProgress, 0, 0, "",
         " [FAIL] dictation (e2e): the daemon was busy",
         "finish or cancel the dictation in progress, then run local-wisper-flow doctor --e2e again"},
        {Outcome::Paused, 0, 0, "",
         " [FAIL] dictation (e2e): dictation is paused in the daemon",
         "resume dictation in the settings TUI, then run local-wisper-flow doctor --e2e again"},
        {Outcome::Unreachable, 0, 0, "",
         " [FAIL] dictation (e2e): no daemon answered the trigger socket",
         "start the daemon (local-wisper-flow --daemon) and run local-wisper-flow doctor --e2e again"},
        {Outcome::TooOld, 0, 0, "",
         " [FAIL] dictation (e2e): the daemon is too old to run a test dictation (it predates the "
         "e2e command)",
         "restart it so the new daemon takes over (systemctl --user restart "
         "localwisperflow.service, or relaunch local-wisper-flow --daemon), then run "
         "local-wisper-flow doctor --e2e again"},
        {Outcome::Malformed, 0, 0, "err: no-test",
         " [FAIL] dictation (e2e): the daemon sent a reply doctor could not use: err: no-test",
         "restart the daemon (systemctl --user restart localwisperflow.service, or relaunch "
         "local-wisper-flow --daemon) and run local-wisper-flow doctor --e2e again; if this "
         "repeats, include the line above in a bug report"},
        // An empty reply is named, never rendered as a double space.
        {Outcome::Malformed, 0, 0, "",
         " [FAIL] dictation (e2e): the daemon sent a reply doctor could not use: an empty reply",
         "restart the daemon (systemctl --user restart localwisperflow.service, or relaunch "
         "local-wisper-flow --daemon) and run local-wisper-flow doctor --e2e again; if this "
         "repeats, include the line above in a bug report"},
    };
    for (const Case& c : cases) {
        const auto rows = lwf::cli::Diagnose(E2eRun(c.outcome, c.words, c.ms, c.error));
        const auto lines = lwf::cli::FormatChecks(rows);
        const std::string rendered = RenderedRow(rows, "dictation (e2e)");
        CHECK_MESSAGE(rendered == c.line, rendered);
        const auto it = std::find(lines.begin(), lines.end(), rendered);
        REQUIRE(it != lines.end());
        const auto fix = std::next(it);
        if (c.fix[0] == '\0') {
            // A passing row prints no fix line (the row is the last one, so
            // nothing follows it).
            CHECK(fix == lines.end());
        } else {
            REQUIRE(fix != lines.end());
            CHECK(*fix == std::string("        fix: ") + c.fix);
        }
        const bool expect_pass = c.outcome == Outcome::Words;
        CHECK(lwf::cli::AllRequiredPass(rows) == expect_pass);
    }
    // The engine and injection tokens come from the daemon's status line:
    // a cloud-routed Wayland daemon is named as what it is.
    {
        DoctorInputs in = E2eRun(Outcome::Words, 5, 900);
        in.daemon_probe.status = DaemonStatus{lwf::cli::trigger::status::kEngineReady,
                                              lwf::cli::trigger::status::kVadOff,
                                              lwf::cli::trigger::status::kCaptureOk,
                                              lwf::cli::trigger::status::kHotkeyEvdev,
                                              lwf::cli::trigger::status::kInjectionWaylandManual,
                                              lwf::cli::trigger::status::kStateIdle,
                                              lwf::cli::trigger::status::kDictationEnabled};
        CHECK(RenderedRow(lwf::cli::Diagnose(in), "dictation (e2e)") ==
              " [ok]   dictation (e2e): 5 words recognised in 900 ms (engine=ready, "
              "injection=wayland-manual)");
    }
    // A recognised dictation with no status to name (an input the gatherer
    // cannot produce: the arm needs the daemon the status came from) still
    // renders its verdict, without inventing tokens.
    {
        DoctorInputs in = E2eRun(Outcome::Words, 2, 50);
        in.daemon_probe = DoctorInputs::DaemonProbeResult{};
        CHECK(RenderedRow(lwf::cli::Diagnose(in), "dictation (e2e)") ==
              " [ok]   dictation (e2e): 2 words recognised in 50 ms");
    }
}

TEST_CASE("#88: no dictation (e2e) line can carry transcript text") {
    // The probe the row renders from holds an outcome, two counts and the
    // daemon's raw reply for the one case doctor cannot classify - nothing
    // else. A transcript has nowhere to live: it never crosses the socket
    // (the reply grammar has words= and ms= only, pinned in
    // test_e2e_dictation.cpp) and the row never reads one.
    static_assert(std::is_same<decltype(lwf::cli::e2e::Probe::words), std::size_t>::value,
                  "words is a count");
    static_assert(std::is_same<decltype(lwf::cli::e2e::Probe::ms), std::uint64_t>::value,
                  "ms is a count");
    static_assert(std::is_same<decltype(lwf::cli::e2e::Probe::outcome), lwf::cli::e2e::Outcome>::value,
                  "outcome is the fixed vocabulary");
    static_assert(std::is_same<decltype(lwf::cli::e2e::Probe::error), std::string>::value,
                  "error is the daemon's raw reply, the one string a probe can hold");
    // The one string a probe holds is read by exactly one outcome: feed a
    // transcript-shaped string through `error` under every OTHER outcome
    // and no rendered line may carry it (the row builds from the vocabulary
    // and the counts alone). Malformed is the exception by design - it echoes
    // the daemon's reply, which the grammar keeps transcript-free.
    const std::string transcript = "the quick brown fox jumps over the lazy dog";
    for (const Outcome outcome : {Outcome::NotRun, Outcome::Unreachable, Outcome::TooOld,
                                  Outcome::Words, Outcome::NoSpeech, Outcome::TimedOut,
                                  Outcome::SttError, Outcome::SttEmpty, Outcome::NoEngine,
                                  Outcome::MicUnavailable, Outcome::Cancelled, Outcome::DictationInProgress,
                                  Outcome::Paused}) {
        for (const std::string& line :
             lwf::cli::FormatChecks(lwf::cli::Diagnose(E2eRun(outcome, 9, 1200, transcript)))) {
            CHECK_MESSAGE(line.find("brown fox") == std::string::npos, line);
        }
    }
    // End to end at the doctor's edge: the daemon's reply to a dictated
    // transcript parses into an outcome and two counts, and the row renders
    // the count - the text was never in the reply to begin with.
    const std::string reply = lwf::cli::e2e::FormatOk(9, 1200);
    const auto outcome = lwf::cli::e2e::FinalOutcome(lwf::cli::e2e::ParseReply(reply));
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Outcome::Words);
    const auto parsed_reply = lwf::cli::e2e::ParseReply(reply);
    const auto rows = lwf::cli::Diagnose(E2eRun(*outcome, parsed_reply.words, parsed_reply.ms));
    const std::string rendered = RenderedRow(rows, "dictation (e2e)");
    CHECK(rendered.find("fox") == std::string::npos);
    CHECK(rendered.find("9 words recognised in 1200 ms") != std::string::npos);
}

TEST_CASE("#88: doctor --e2e is opt-in and the argument parser refuses anything else") {
    using lwf::cli::ParseDoctorArgs;
    CHECK_FALSE(ParseDoctorArgs({}).e2e);
    CHECK(ParseDoctorArgs({}).error.empty());
    CHECK(ParseDoctorArgs({"--e2e"}).e2e);
    CHECK(ParseDoctorArgs({"--e2e"}).error.empty());
    // A repeated flag is still just the flag.
    CHECK(ParseDoctorArgs({"--e2e", "--e2e"}).e2e);
    // A window argument, a spelling variant, a stray token, an unknown flag.
    for (const std::vector<std::string>& bad : {std::vector<std::string>{"-e"},
                                                std::vector<std::string>{"--e2e=5"},
                                                std::vector<std::string>{"--e2e", "5"},
                                                std::vector<std::string>{"--E2E"},
                                                std::vector<std::string>{"e2e"},
                                                std::vector<std::string>{"foo"},
                                                std::vector<std::string>{"--verbose"}}) {
        const auto args = ParseDoctorArgs(bad);
        CHECK_FALSE(args.e2e);
        CHECK_FALSE(args.error.empty());
        CHECK(args.error.find("usage: local-wisper-flow doctor [--e2e]") != std::string::npos);
    }
}
