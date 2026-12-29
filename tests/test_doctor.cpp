// Doctor tests (P2-3, FR-13): the diagnosis is a pure function of gathered
// inputs - light-build honesty (E-01 required), model presence/hash rows
// (E-02/E-03), the session-dependent hotkey policy (required on X11,
// advisory on Wayland with the toggle fallback), the P1-9 permission row,
// the exit-code contract (required rows only), and the #30 mic_device
// rows (advisory flag on a configured name that matches no enumerated
// capture device, informational row naming the device the setup mic test
// exercises).

#include "cli/Doctor.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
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
    for (const char* name : {"session", "speech engine (build)", "speech model",
                             "hotkey backend", "evdev input group", "microphone",
                             "silence gating (VAD)", "clipboard tool", "notifications",
                             "data dir permissions", "config", "systemd user manager",
                             "daemon", "terminal (TERM)"}) {
        CHECK(Find(rows, name) != nullptr);
    }
    CHECK(rows.size() == 16);  // 14 original rows + microphone selection + test device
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

// Issue #88: behavioral probes (model load, VAD load, live daemon readiness,
// guided end-to-end dictation check, CLI arg parsing, and binary sanity).

TEST_CASE("#88: ParseDoctorArgs handles --e2e and rejects unknown arguments") {
    {
        const auto parsed = lwf::cli::ParseDoctorArgs({});
        CHECK_FALSE(parsed.e2e);
        CHECK(parsed.error.empty());
    }
    {
        const auto parsed = lwf::cli::ParseDoctorArgs({"--e2e"});
        CHECK(parsed.e2e);
        CHECK(parsed.error.empty());
    }
    {
        const auto parsed = lwf::cli::ParseDoctorArgs({"--bogus"});
        CHECK_FALSE(parsed.error.empty());
        CHECK(parsed.error.find("usage: local-wisper-flow doctor [--e2e]") != std::string::npos);
    }
}

TEST_CASE("#88: corrupt or unloadable speech model fails required check with E-03") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.model_load_probe = lwf::cli::ProbeStatus::Failed;
    in.model_load_detail = "invalid ggml magic header";
    const auto rows = lwf::cli::Diagnose(in);
    const auto* model = Find(rows, "speech model");
    REQUIRE(model != nullptr);
    CHECK_FALSE(model->ok);
    CHECK(model->required);
    CHECK(model->catalog_id == "E-03");
    CHECK(model->detail.find("invalid ggml magic header") != std::string::npos);
    CHECK(model->fix.find("model install") != std::string::npos);
    CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
}

TEST_CASE("#88: speech model load probe Ok and Skipped report honestly") {
    {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.model_load_probe = lwf::cli::ProbeStatus::Ok;
        in.model_load_detail = "loaded by whisper runtime";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* model = Find(rows, "speech model");
        REQUIRE(model != nullptr);
        CHECK(model->ok);
        CHECK(model->detail.find("loaded by whisper runtime") != std::string::npos);
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.model_load_probe = lwf::cli::ProbeStatus::Skipped;
        in.model_load_detail = "ggml header valid; full load skipped (core build)";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* model = Find(rows, "speech model");
        REQUIRE(model != nullptr);
        CHECK(model->ok);
        CHECK(model->detail.find("core build") != std::string::npos);
    }
}

TEST_CASE("#88: degraded VAD load probe warns advisory with fix command") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.vad_model_present = true;
    in.vad_load_probe = lwf::cli::ProbeStatus::Failed;
    in.vad_load_detail = "truncated ONNX file (< 16 bytes)";
    const auto rows = lwf::cli::Diagnose(in);
    const auto* vad = Find(rows, "silence gating (VAD)");
    REQUIRE(vad != nullptr);
    CHECK_FALSE(vad->ok);
    CHECK_FALSE(vad->required);
    CHECK(vad->detail.find("truncated ONNX file") != std::string::npos);
    CHECK(vad->fix.find("silero_vad.onnx") != std::string::npos);
    CHECK(lwf::cli::AllRequiredPass(rows));

    in.vad_load_probe = lwf::cli::ProbeStatus::Ok;
    in.vad_load_detail = "loaded by ONNX Runtime";
    const auto ok_rows = lwf::cli::Diagnose(in);
    const auto* vad_ok = Find(ok_rows, "silence gating (VAD)");
    REQUIRE(vad_ok != nullptr);
    CHECK(vad_ok->ok);
    CHECK(vad_ok->detail.find("loaded by ONNX Runtime") != std::string::npos);
}

TEST_CASE("#88: live daemon probe warns when PID exists but backend is unreachable or degraded") {
    lwf::cli::DoctorInputs in = BaseInputs();
    in.daemon_pid = 12345;
    in.daemon_probe = lwf::cli::ProbeStatus::Failed;
    in.daemon_probe_detail = "daemon not reachable: Connection refused";
    const auto rows = lwf::cli::Diagnose(in);
    const auto* daemon = Find(rows, "daemon");
    REQUIRE(daemon != nullptr);
    CHECK_FALSE(daemon->informational);
    CHECK_FALSE(daemon->ok);
    CHECK_FALSE(daemon->required);
    CHECK(daemon->detail.find("12345") != std::string::npos);
    CHECK(daemon->detail.find("Connection refused") != std::string::npos);
    CHECK_FALSE(daemon->fix.empty());

    const auto lines = lwf::cli::FormatChecks(rows);
    const bool has_warn = std::any_of(lines.begin(), lines.end(), [](const std::string& l) {
        return l.find("[warn]") != std::string::npos && l.find("daemon:") != std::string::npos;
    });
    CHECK(has_warn);
    CHECK(lwf::cli::AllRequiredPass(rows));

    // When responsive, daemon stays informational with readiness details.
    in.daemon_probe = lwf::cli::ProbeStatus::Ok;
    in.daemon_probe_detail = "engine=ok hotkey=ok capture=ok vad=ok state=IDLE";
    const auto ok_rows = lwf::cli::Diagnose(in);
    const auto* daemon_ok = Find(ok_rows, "daemon");
    REQUIRE(daemon_ok != nullptr);
    CHECK(daemon_ok->informational);
    CHECK(daemon_ok->ok);
    CHECK(daemon_ok->detail.find("responsive") != std::string::npos);
    CHECK(daemon_ok->detail.find("engine=ok") != std::string::npos);
}

TEST_CASE("#88: guided E2E row is emitted only when probed and gates exit code on failure") {
    {
        const auto rows = lwf::cli::Diagnose(BaseInputs());
        CHECK(Find(rows, "end-to-end dictation") == nullptr);
    }
    {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.e2e_probe = lwf::cli::ProbeStatus::Ok;
        in.e2e_probe_detail = "user confirmed dictation delivered";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* e2e = Find(rows, "end-to-end dictation");
        REQUIRE(e2e != nullptr);
        CHECK(e2e->ok);
        CHECK(e2e->required);
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
    {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.e2e_probe = lwf::cli::ProbeStatus::Failed;
        in.e2e_probe_detail = "dictation was not confirmed by user";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* e2e = Find(rows, "end-to-end dictation");
        REQUIRE(e2e != nullptr);
        CHECK_FALSE(e2e->ok);
        CHECK(e2e->required);
        CHECK_FALSE(e2e->fix.empty());
        CHECK_FALSE(lwf::cli::AllRequiredPass(rows));
    }
    {
        lwf::cli::DoctorInputs in = BaseInputs();
        in.e2e_probe = lwf::cli::ProbeStatus::Skipped;
        in.e2e_probe_detail = "non-interactive stdin (EOF)";
        const auto rows = lwf::cli::Diagnose(in);
        const auto* e2e = Find(rows, "end-to-end dictation");
        REQUIRE(e2e != nullptr);
        CHECK(e2e->informational);
        CHECK(e2e->ok);
        CHECK_FALSE(e2e->required);
        CHECK(lwf::cli::AllRequiredPass(rows));
    }
}

TEST_CASE("#88: ValidateGgmlHeader and ValidateOnnxSanity reject corrupt files") {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("lwf_doctor_probes_" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    // Valid GGML little-endian magic ("lmgg" = 0x67676d6c).
    const std::string valid_ggml = (dir / "valid.bin").string();
    {
        std::ofstream f(valid_ggml, std::ios::binary);
        const unsigned char bytes[] = {0x6c, 0x6d, 0x67, 0x67, 0x00, 0x00};
        f.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    std::string detail;
    CHECK(lwf::cli::ValidateGgmlHeader(valid_ggml, detail));
    CHECK(detail.find("valid") != std::string::npos);

    // Valid ggla little-endian magic ("algg" = 0x67676c61).
    const std::string valid_ggla = (dir / "valid_ggla.bin").string();
    {
        std::ofstream f(valid_ggla, std::ios::binary);
        const unsigned char bytes[] = {0x61, 0x6c, 0x67, 0x67, 0x00, 0x00};
        f.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    CHECK(lwf::cli::ValidateGgmlHeader(valid_ggla, detail));

    // Valid GGUF magic ("GGUF" = 0x46554747 little-endian).
    const std::string valid_gguf = (dir / "valid.gguf").string();
    {
        std::ofstream f(valid_gguf, std::ios::binary);
        const unsigned char bytes[] = {'G', 'G', 'U', 'F', 0x03, 0x00, 0x00, 0x00};
        f.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    CHECK(lwf::cli::ValidateGgmlHeader(valid_gguf, detail));

    // Typoed "mfgg" (0x6767666d) must be rejected.
    const std::string bad_mfgg = (dir / "mfgg.bin").string();
    {
        std::ofstream f(bad_mfgg, std::ios::binary);
        const unsigned char bytes[] = {0x6d, 0x66, 0x67, 0x67, 0x00, 0x00};
        f.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    CHECK_FALSE(lwf::cli::ValidateGgmlHeader(bad_mfgg, detail));

    // Truncated GGML file.
    const std::string trunc_ggml = (dir / "trunc.bin").string();
    {
        std::ofstream f(trunc_ggml, std::ios::binary);
        f << "lm";
    }
    CHECK_FALSE(lwf::cli::ValidateGgmlHeader(trunc_ggml, detail));
    CHECK(detail.find("truncated") != std::string::npos);

    // HTML error page masquerading as model file.
    const std::string html_ggml = (dir / "html.bin").string();
    {
        std::ofstream f(html_ggml, std::ios::binary);
        f << "<!DOCTYPE html><html>404</html>";
    }
    CHECK_FALSE(lwf::cli::ValidateGgmlHeader(html_ggml, detail));
    CHECK(detail.find("HTML") != std::string::npos);

    // Random garbage magic.
    const std::string garbage_ggml = (dir / "garbage.bin").string();
    {
        std::ofstream f(garbage_ggml, std::ios::binary);
        const unsigned char bytes[] = {0xde, 0xad, 0xbe, 0xef};
        f.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    CHECK_FALSE(lwf::cli::ValidateGgmlHeader(garbage_ggml, detail));

    // Missing file.
    CHECK_FALSE(lwf::cli::ValidateGgmlHeader((dir / "missing.bin").string(), detail));

    // ONNX sanity: valid-looking protobuf >= 16 bytes vs truncated vs HTML vs garbage.
    const std::string valid_onnx = (dir / "valid.onnx").string();
    {
        std::ofstream f(valid_onnx, std::ios::binary);
        const char bytes[24] = {0x08, 0x07, 0x12, 0x04, 't', 'e', 's', 't'};
        f.write(bytes, sizeof(bytes));
    }
    CHECK(lwf::cli::ValidateOnnxSanity(valid_onnx, detail));

    const std::string trunc_onnx = (dir / "trunc.onnx").string();
    {
        std::ofstream f(trunc_onnx, std::ios::binary);
        f << "short";
    }
    CHECK_FALSE(lwf::cli::ValidateOnnxSanity(trunc_onnx, detail));

    const std::string html_onnx = (dir / "html.onnx").string();
    {
        std::ofstream f(html_onnx, std::ios::binary);
        f << "<html><body>Error</body></html>";
    }
    CHECK_FALSE(lwf::cli::ValidateOnnxSanity(html_onnx, detail));

    const std::string ws_html_onnx = (dir / "ws_html.onnx").string();
    {
        std::ofstream f(ws_html_onnx, std::ios::binary);
        f << "  \t\r\n<html><body>404</body></html>";
    }
    CHECK_FALSE(lwf::cli::ValidateOnnxSanity(ws_html_onnx, detail));
    CHECK(detail.find("HTML") != std::string::npos);

    const std::string text_onnx = (dir / "text.onnx").string();
    {
        std::ofstream f(text_onnx, std::ios::binary);
        f << "404 Not Found - model missing";
    }
    CHECK_FALSE(lwf::cli::ValidateOnnxSanity(text_onnx, detail));

    const std::string garbage_onnx = (dir / "garbage.onnx").string();
    {
        std::ofstream f(garbage_onnx, std::ios::binary);
        const unsigned char bytes[24] = {0xde, 0xad, 0xbe, 0xef};
        f.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    CHECK_FALSE(lwf::cli::ValidateOnnxSanity(garbage_onnx, detail));

    std::filesystem::remove_all(dir, ec);
}
