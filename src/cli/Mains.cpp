// CLI mains (Lane LE, P2-1..P2-5, P2-7): the input-gathering and printing
// layer. Every decision lives in the pure modules (Doctor::Diagnose,
// StatusCommand::FormatStatus/RenderReport, model::CatalogState,
// setup::ParseChoice, trigger::ParseCommand) which the test binary links;
// this TU is app-only because it touches the platform layer (session probe,
// capabilities), the config, the downloader and stdout/stdin.

#include "cli/Autostart.h"
#include "cli/CliAlias.h"
#include "os/LinuxSecrets.h"
#include "cli/CalibrateCommand.h"
#include "cli/Doctor.h"
#include "cli/ModelCommand.h"
#include "cli/SetupFlow.h"
#include "cli/SttCommand.h"
#include "cli/SttTest.h"
#include "cli/StatusCommand.h"
#include "cli/TriggerSocket.h"
#include "stt/cloud/LinuxCloudFactory.h"
#include "audio/CaptureDevices.h"
#include "core/AppVersion.h"
#include "core/ConfigManager.h"
#include "core/ConsentGate.h"
#include "core/HistoryStore.h"
#include "core/Log.h"
#include "core/Onboarding.h"
#include "core/Sha256.h"
#include "core/SttEngineStatus.h"
#include "os/DataDir.h"
#include "os/LinuxDownloader.h"
#include "os/LinuxKeysym.h"
#include "os/LinuxPlatform.h"
#include "os/LinuxTextInjector.h"
#include "ui/tui/SettingsMenuModel.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#ifdef LWF_BUILD_FULL
#include "audio/MiniaudioCapture.h"
#include "stt/LocalWhisperProvider.h"
#endif

#ifdef LWF_HAVE_VAD
#include "vad/SileroVadProvider.h"
#endif

// Issue #49: the calibration capture harness is portable (IAudioCapture +
// IClock only); the real clock and the sleep-based wait keep the CLI loop
// trivial while the fakes drive the tests.
#include "audio/VadCalibrator.h"
#include "core/IClock.h"

namespace lwf::cli {
namespace {

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string UtcNowIso() {
    const std::time_t now = static_cast<std::time_t>(NowSeconds());
    std::tm tmval{};
    if (gmtime_r(&now, &tmval) == nullptr) {
        return "unknown";
    }
    char buffer[32];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tmval) == 0) {
        return "unknown";
    }
    return buffer;
}

std::string ModeString(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return "";
    }
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "%04o", st.st_mode & 07777);
    return buffer;
}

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

std::string CatalogPath() {
    return GetExeDir() + "/models.json";
}

// The models.json pin matching the configured model's basename ("" when
// unpinned or unmatched).
std::string PinForModel(const std::string& model_path) {
    const std::string name = std::filesystem::path(model_path).filename().string();
    const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(CatalogPath());
    for (const auto& entry : catalog.whisper) {
        if (entry.name == name) {
            return entry.sha256;
        }
    }
    return "";
}

bool SoundCardsPresent() {
    std::ifstream cards("/proc/asound/cards");
    if (!cards.is_open()) {
        return false;
    }
    std::string line;
    while (std::getline(cards, line)) {
        if (line.find("]: ") != std::string::npos) {
            return true;
        }
    }
    return false;
}

// #48: capture device enumeration moved to the shared seam
// (src/audio/CaptureDevices.cpp) so setup, doctor and the TUI mic picker
// enumerate through ONE function instead of an app-only helper here.

std::string ModelState(const std::string& model_path, bool* exists) {
    *exists = std::filesystem::is_regular_file(model_path);
    if (!*exists) {
        return "missing (E-02)";
    }
    const std::string name = std::filesystem::path(model_path).filename().string();
    const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(CatalogPath());
    for (const auto& entry : catalog.whisper) {
        if (entry.name == name) {
            if (entry.sha256.empty()) {
                return "present (unpinned entry - unverified)";
            }
            bool ok = false;
            const std::string digest = lwf_sha256::HexDigestOfFile(model_path, ok);
            if (!ok) {
                return "present (hash unreadable)";
            }
            if (digest == entry.sha256) {
                return "present, sha256 verified";
            }
            return "present, sha256 MISMATCH (E-03)";
        }
    }
    return "present (not in catalog - unverified)";
}

// Reads one line from stdin; nullopt on EOF (a closed pipe, a non-interactive
// run). Every interactive prompt treats that as "skip this step" - never as
// an empty answer that silently accepts a default (R14-3/R14-7).
std::optional<std::string> ReadLine() {
    std::string line;
    if (!std::getline(std::cin, line)) {
        return std::nullopt;
    }
    return line;
}

// U9 (2026-12-21 review): interactive answers are compared trimmed and
// lowercased - "YES ", "Yes" and "yes" are one intent, not three (the
// prompts used to parse "YES" as a no).
std::string NormalizeAnswer(const std::string& answer) {
    std::string normalized;
    normalized.reserve(answer.size());
    for (const char c : answer) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            continue;
        }
        normalized += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return normalized;
}

// U2/U3 (2026-12-21 review): the DoctorInputs block DoctorMain and ReportMain
// share - session, caps, build flags, config load state, permission modes,
// autostart unit presence. The report's private copy forgot the mode inputs,
// so EVERY report carried a false required "[FAIL] data dir <missing>" row
// with a bogus chmod fix; one helper keeps the two surfaces from drifting
// again.
DoctorInputs GatherDoctorInputs(const std::string& data_dir,
                                 const std::string& config_path) {
    DoctorInputs in;
    in.session = lwf::linuxplatform::DetectSession();
    in.caps = lwf::linuxplatform::ProbeCapabilities();
#ifdef LWF_BUILD_FULL
    in.build_has_engine = true;
    in.build_has_capture = true;
    // #30/#48: the enumerated capture device names doctor compares mic_device
    // against (the daemon's own resolution path) - via the shared seam so the
    // TUI picker enumerates identically.
    in.capture_devices = lwf::audio::EnumerateCaptureDevices();
#endif
#ifdef LWF_HAVE_CURL
    // Issue #55: the cloud STT transport flag the doctor row reports.
    in.build_has_curl = true;
#endif
    in.data_dir = data_dir;
    in.config_path = config_path;
    {
        ConfigManager config(config_path);
        in.evdev_enabled = config.Store().GetBool("hotkey_evdev_enabled");
        in.model_path = ResolveModelPath(config.WhisperModelPath());
        in.config_ok = !config.Store().CorruptOnLastLoad();
        // #30: the same mic_device read the daemon does (config.Store().
        // GetString("mic_device")), so doctor checks the device dictation
        // actually opens instead of merely "some sound card exists".
        in.mic_device = config.Store().GetString("mic_device");
        // Issue #55: the honest cloud STT verdict inputs - the configured
        // provider, the recorded consent and the env-only key presence.
        in.stt_provider = config.SttProvider();
        in.stt_consent = config.SttConsentAccepted();
        const char* key_env = ApiKeyEnvFor(in.stt_provider);
        in.stt_api_key_present =
            key_env != nullptr &&
            lwf::secrets::HasSecret(key_env, lwf::secrets::SecretsPath(data_dir));
    }
    // U3: stat AFTER the load - a corrupt config.json is quarantined to
    // config.json.bad by that very load, so exists/mode describe what is on
    // disk NOW (the old before/after split made the perms row dangle with
    // "config " and recommend chmod on a renamed file).
    in.config_exists = std::filesystem::is_regular_file(config_path);
    in.config_mode = ModeString(config_path);
    in.data_dir_mode = ModeString(data_dir);
    // U3: a .bad with no config.json beside it means an earlier run
    // quarantined the user's settings - the load silently falls back to
    // defaults and the surfaces must say so instead of reading as a fresh
    // install.
    in.config_bad_exists = !in.config_exists &&
                           std::filesystem::is_regular_file(config_path + ".bad");
    // File-level autostart state (R14-2): the .deb's system-wide unit counts
    // as "unit present". No systemctl probe here - the report stays fast and
    // doctor adds the probe-driven state itself.
    in.autostart_unit_exists =
        autostart::UnitFileExists() || autostart::SystemUnitInstalled();
    return in;
}

void ProbeSpeechModel(const std::string& model_path,
                      ProbeStatus& status,
                      std::string& detail) {
    std::string header_detail;
    if (!ValidateGgmlHeader(model_path, header_detail)) {
        status = ProbeStatus::Failed;
        detail = header_detail;
        return;
    }
#ifdef LWF_BUILD_FULL
    try {
        LocalWhisperProvider probe(model_path);
        (void)probe;
        status = ProbeStatus::Ok;
        detail = "loaded by whisper runtime";
    } catch (const std::exception& e) {
        status = ProbeStatus::Failed;
        detail = e.what();
    }
#else
    status = ProbeStatus::Skipped;
    detail = header_detail + "; full load skipped (core build)";
#endif
}

void ProbeVadModel(const std::string& vad_path,
                   ProbeStatus& status,
                   std::string& detail) {
    std::string sanity_detail;
    if (!ValidateOnnxSanity(vad_path, sanity_detail)) {
        status = ProbeStatus::Failed;
        detail = sanity_detail;
        return;
    }
#ifdef LWF_HAVE_VAD
    try {
        SileroVadProvider probe(vad_path, 0.5f);
        (void)probe;
        status = ProbeStatus::Ok;
        detail = "loaded by ONNX Runtime";
    } catch (const std::exception& e) {
        status = ProbeStatus::Failed;
        detail = e.what();
    }
#else
    status = ProbeStatus::Skipped;
    detail = sanity_detail + "; runtime load skipped (built without ONNX Runtime)";
#endif
}

void ProbeDaemonBackend(ProbeStatus& status, std::string& detail) {
    const trigger::ClientResult reply = trigger::Send(trigger::Command::Ping, 1000);
    if (!reply.ok) {
        status = ProbeStatus::Failed;
        detail = reply.response;
        return;
    }
    std::string info = reply.response;
    const std::string prefix = "ok: pong";
    if (info.rfind(prefix, 0) == 0) {
        info.erase(0, prefix.size());
        while (!info.empty() && info.front() == ' ') {
            info.erase(info.begin());
        }
    }
    // Surface honest backend degradation reported by the live daemon even
    // though its control socket responded.
    if (info.find("engine=missing") != std::string::npos ||
        info.find("hotkey=none") != std::string::npos ||
        info.find("capture=none") != std::string::npos) {
        status = ProbeStatus::Failed;
        detail = info.empty() ? "daemon reported degraded backend" : info;
        return;
    }
    status = ProbeStatus::Ok;
    detail = info;
}

void RunGuidedE2eCheck(int daemon_pid, ProbeStatus& status, std::string& detail) {
    if (daemon_pid <= 0) {
        status = ProbeStatus::Failed;
        detail = "daemon is not running (start it with: local-wisper-flow --daemon)";
        return;
    }
    std::cout << "\nGuided end-to-end dictation check (--e2e)\n"
              << "  1. Focus a text box or scratch editor.\n"
              << "  2. Press Enter when ready to start a hands-free test dictation (or EOF to skip): ";
    std::cout.flush();
    const std::optional<std::string> ready = ReadLine();
    if (!ready.has_value()) {
        status = ProbeStatus::Skipped;
        detail = "non-interactive stdin (EOF)";
        return;
    }
    const trigger::ClientResult start = trigger::Send(trigger::Command::Toggle, 1500);
    if (!start.ok) {
        status = ProbeStatus::Failed;
        detail = "failed to trigger daemon: " + start.response;
        return;
    }
    std::cout << "  Speak a short phrase (e.g. \"testing one two three\"), then press Enter to stop: ";
    std::cout.flush();
    const std::optional<std::string> stop_prompt = ReadLine();
    if (!stop_prompt.has_value()) {
        (void)trigger::Send(trigger::Command::Cancel, 1500);
        status = ProbeStatus::Skipped;
        detail = "input closed during test dictation (cancelled)";
        return;
    }
    const trigger::ClientResult stop = trigger::Send(trigger::Command::Toggle, 1500);
    if (!stop.ok) {
        status = ProbeStatus::Failed;
        detail = "failed to stop test dictation: " + stop.response;
        return;
    }
    std::cout << "  Did the dictated text appear correctly in your focused app? [y/N]: ";
    std::cout.flush();
    const std::optional<std::string> answer = ReadLine();
    if (!answer.has_value()) {
        status = ProbeStatus::Skipped;
        detail = "input closed before confirmation";
        return;
    }
    const std::string norm = NormalizeAnswer(*answer);
    if (norm == "y" || norm == "yes") {
        status = ProbeStatus::Ok;
        detail = "user confirmed dictation delivered";
    } else {
        status = ProbeStatus::Failed;
        detail = "dictation was not confirmed by user";
    }
}

}  // namespace

int DoctorMain(const DoctorArgs& args) {
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);

    DoctorInputs in = GatherDoctorInputs(data_dir, config_path);
    in.model_exists = std::filesystem::is_regular_file(in.model_path);
    if (in.model_exists) {
        std::error_code ec;
        const std::uintmax_t size = std::filesystem::file_size(in.model_path, ec);
        if (!ec) {
            in.model_size_bytes = static_cast<std::uint64_t>(size);
        }
        in.model_expected_sha = PinForModel(in.model_path);
        if (!in.model_expected_sha.empty()) {
            bool ok = false;
            const std::string digest = lwf_sha256::HexDigestOfFile(in.model_path, ok);
            if (ok) {
                in.model_actual_sha = digest;
            }
        }
        if (in.model_expected_sha.empty() || in.model_expected_sha == in.model_actual_sha) {
            ProbeSpeechModel(in.model_path, in.model_load_probe, in.model_load_detail);
        }
    }
#ifdef LWF_HAVE_VAD
    in.build_has_vad = true;
#endif
    const std::string data_vad_path = data_dir + "/models/silero_vad.onnx";
    const std::string exe_vad_path = GetExeDir() + "/silero_vad.onnx";
    std::string vad_path;
    if (std::filesystem::is_regular_file(data_vad_path)) {
        vad_path = data_vad_path;
    } else if (std::filesystem::is_regular_file(exe_vad_path)) {
        vad_path = exe_vad_path;
    }
    in.vad_model_present = !vad_path.empty();
    if (in.vad_model_present) {
        ProbeVadModel(vad_path, in.vad_load_probe, in.vad_load_detail);
    }
    in.clipboard_tool = LinuxTextInjector::ChooseClipboardTool(
        LinuxTextInjector::DetectSession());
    in.toasts_available = in.caps.toasts;
    in.systemd_user = autostart::SystemdUserReachable();
    in.daemon_pid = lwf::linuxplatform::ReadDaemonPid();
    if (in.daemon_pid > 0) {
        ProbeDaemonBackend(in.daemon_probe, in.daemon_probe_detail);
    }
    in.sound_cards_present = SoundCardsPresent();
    // U10 (2026-12-21 review, cheap rows): the TERM the settings TUI would
    // inherit, and the autostart enabled-state drift probe.
    if (const char* term = std::getenv("TERM")) {
        in.term = term;
    }
    if (in.autostart_unit_exists) {
        switch (autostart::ProbeEnabled()) {
            case autostart::EnabledState::Enabled:
                in.autostart_state = "enabled";
                break;
            case autostart::EnabledState::Disabled:
                in.autostart_state = "disabled";
                break;
            case autostart::EnabledState::Unknown:
                break;
        }
    }

    if (args.e2e) {
        RunGuidedE2eCheck(in.daemon_pid, in.e2e_probe, in.e2e_probe_detail);
    }

    const std::vector<CheckResult> results = Diagnose(in);
    std::cout << "Local WisperFlow doctor\n";
    for (const std::string& line : FormatChecks(results)) {
        std::cout << line << "\n";
    }
    const int failed = [&] {
        int n = 0;
        for (const CheckResult& row : results) {
            if (!row.ok) {
                ++n;
            }
        }
        return n;
    }();
    if (AllRequiredPass(results)) {
        std::cout << "required checks: all pass (" << failed << " advisory row(s) red)\n";
        return 0;
    }
    // U6 (2026-12-21 review): name the required failures - "fix the rows
    // above" pointed at every red row while only the required ones gate
    // the exit code.
    std::string failed_names;
    for (const CheckResult& row : results) {
        if (row.required && !row.ok) {
            if (!failed_names.empty()) {
                failed_names += ", ";
            }
            failed_names += row.name;
        }
    }
    std::cout << "required checks: FAILED - " << failed_names << "; fix commands above\n";
    return 1;
}

int StatusMain() {
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);

    StatusSnapshot snapshot;
    snapshot.version = lwf::AppVersion();
    snapshot.daemon_pid = lwf::linuxplatform::ReadDaemonPid();
    snapshot.session = lwf::linuxplatform::ToString(lwf::linuxplatform::DetectSession());
    snapshot.caps = lwf::linuxplatform::ProbeCapabilities();
#ifdef LWF_BUILD_FULL
    snapshot.build_has_engine = true;
#endif
    {
        ConfigManager config(config_path);
        // U3 (2026-12-21 review): a corrupt config was silently quarantined
        // by this very load - status used to print the healthy shape while
        // the user's edits sat renamed in config.json.bad. Say so (and keep
        // saying so on later runs while the .bad lingers and no config.json
        // exists).
        snapshot.config_quarantined = config.Store().CorruptOnLastLoad();
        snapshot.evdev_enabled = config.Store().GetBool("hotkey_evdev_enabled");
        const std::string model_path = ResolveModelPath(config.WhisperModelPath());
        snapshot.model_name = std::filesystem::path(model_path).filename().string();
        bool exists = false;
        snapshot.model_state = ModelState(model_path, &exists);
        // Issue #55: the honest STT routing verdict - the provider the
        // config selects plus the transport/consent/key inputs the router
        // re-evaluates live per utterance.
        snapshot.stt_provider = config.SttProvider();
        snapshot.stt_consent = config.SttConsentAccepted();
        const char* key_env = ApiKeyEnvFor(snapshot.stt_provider);
        snapshot.stt_api_key_present =
            key_env != nullptr &&
            lwf::secrets::HasSecret(key_env, lwf::secrets::SecretsPath(data_dir));
    }
#ifdef LWF_HAVE_CURL
    snapshot.stt_cloud_transport = true;
#endif
    snapshot.config_bad_lingers =
        !snapshot.config_quarantined &&
        !std::filesystem::is_regular_file(config_path) &&
        std::filesystem::is_regular_file(config_path + ".bad");
    {
        StatsStore stats(data_dir + "/stats.json");
        const std::string today = StatsStore::DateKey(NowSeconds());
        const std::map<std::string, DayStats> days = stats.Snapshot();
        const auto it = days.find(today);
        if (it != days.end()) {
            snapshot.today_dictations = it->second.dictations;
            snapshot.today_delivered = it->second.delivered;
            snapshot.today_failed = it->second.failed;
            snapshot.today_words = it->second.words;
            snapshot.today_by_reason = it->second.by_reason;
        }
        // Issue #54: the persisted last-engine record (written by the
        // daemon's router sink) - the CLI process needs no live daemon to
        // answer "cloud or local, and why".
        if (const std::optional<SttEngineStatus> last = stats.LastEngine()) {
            snapshot.last_engine = EngineStatusSummary(*last);
        }
    }
    snapshot.config_path = config_path;
    snapshot.data_dir = data_dir;

    for (const std::string& line : FormatStatus(snapshot)) {
        std::cout << line << "\n";
    }
    return 0;
}

int ReportMain(const std::string& out_path) {
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);

    ReportModel model;
    model.version = lwf::AppVersion();
    model.generated_utc = UtcNowIso();
    model.session = lwf::linuxplatform::ToString(lwf::linuxplatform::DetectSession());

    // Capability set: doctor's diagnosis without re-hashing the model
    // (presence only) - the report must stay fast even with a 1.6 GiB model.
    // U2 (2026-12-21 review): gathered by the same helper doctor uses, so
    // the permission modes are real and the report can no longer carry a
    // false "[FAIL] data dir <missing>" row with a bogus chmod fix.
    {
        DoctorInputs in = GatherDoctorInputs(data_dir, config_path);
        in.model_exists = std::filesystem::is_regular_file(in.model_path);
        model.capability_rows = Diagnose(in);
    }

    {
        StatsStore stats(data_dir + "/stats.json");
        model.days = stats.Snapshot();
    }

    model.log_lines = SettingsMenuModel::TailFile(data_dir + "/logs/lwf.log", 100);

    // FR-14 redaction: recent transcripts must never reach the report. The
    // phrases come from history (last 50 entries, text and raw), gathered
    // via the same helper the tests pin. The store is READ-ONLY
    // (enabled=false): a disabled store never compacts (P0 fix,
    // 2026-12-21), so gathering phrases can never rewrite history.jsonl.
    {
        HistoryStore history(data_dir + "/history.jsonl", /*enabled=*/false,
                             /*keep_raw=*/false, /*max_entries=*/0, /*max_age_days=*/0);
        model.redaction_phrases = RedactionPhrasesFromHistory(history);
    }

    const std::string body = RenderReport(model);
    const std::string target = !out_path.empty() ? out_path : (data_dir + "/report.txt");
    {
        std::ofstream file(target, std::ios::trunc);
        if (!file.is_open()) {
            std::cerr << "could not write report to " << target << std::endl;
            return 1;
        }
        file << body;
        if (!file) {
            std::cerr << "failed while writing report to " << target << std::endl;
            return 1;
        }
    }
    ::chmod(target.c_str(), 0600);
    std::cout << "report written to " << target << " (" << body.size() << " bytes, "
              << model.redaction_phrases.size() << " transcript phrase(s) redacted)\n";
    return 0;
}

int SttTestMain() {
    // Issue #54: the CLI test button. The pure gate/refusal logic and the
    // output lines live in cli/SttTest.cpp (linked into lwf_tests); this is
    // the app-only glue that reads the config and the key environment and
    // runs them.
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);
    ConfigManager config(config_path);

    const std::string provider = config.SttProvider();
    const bool consent = config.SttConsentAccepted();
    const char* key_env = ApiKeyEnvFor(provider);
    const std::string secrets_path = lwf::secrets::SecretsPath(data_dir);
    const std::string resolved_key =
        key_env != nullptr ? lwf::secrets::ResolveSecret(key_env, secrets_path) : std::string();
    const bool key_present = !resolved_key.empty();

    SttTestResult result = EvaluateSttTestGate(provider, consent, key_present);
    if (result.gate == SttTestGate::CloudConfigured) {
#ifdef LWF_HAVE_CURL
        const std::string api_key = resolved_key;
        lwf::cloud::LinuxCloudProviderBundle bundle =
            lwf::cloud::BuildLinuxCloudProvider(
                provider, consent, api_key, config.SttLanguage(),
                config.SttTimeoutMs(), static_cast<std::size_t>(config.SttMaxClips()), {});
        if (bundle.provider != nullptr) {
            result = RunProviderConnectivityTest(provider, *bundle.provider);
        } else {
            result.detail = bundle.status_message;
        }
#else
        result.detail =
            "this build has no cloud transport (libcurl dev headers were absent at "
            "configure time; install libcurl4-openssl-dev and rebuild, see "
            "docs/UBUNTU_DEPS.md)";
#endif
    }

    for (const std::string& line : FormatSttTestLines(result)) {
        std::cout << line << "\n";
    }
    // Exit code: 0 only for a green round-trip; refusals, the degrade and
    // failures are all "cloud not proven usable" for scripting.
    return result.attempted && result.ok ? 0 : 1;
}

int stt::SttListMain() {
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);
    ConfigManager config(config_path);

    const std::string secrets_path = lwf::secrets::SecretsPath(data_dir);
    const auto env_lookup = [secrets_path](const std::string& env_name) {
        return lwf::secrets::HasSecret(env_name, secrets_path);
    };
    const stt::CommandResult result =
        stt::ListProviders(config.SttProvider(), config.SttConsentAccepted(), env_lookup);
    for (const std::string& line : result.lines) {
        std::cout << line << "\n";
    }
    return result.exit_code;
}

int stt::SttSetMain(const std::vector<std::string>& args) {
    const stt::SttSetArgs parsed = stt::ParseSttSetArgs(args);
    if (!parsed.valid) {
        std::cerr << parsed.error << "\n";
        return 2;
    }

    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);
    ConfigManager config(config_path);

    const std::string secrets_path = lwf::secrets::SecretsPath(data_dir);
    const auto env_lookup = [secrets_path](const std::string& env_name) {
        return lwf::secrets::HasSecret(env_name, secrets_path);
    };

    const bool interactive = ::isatty(STDIN_FILENO) != 0;
    const stt::ConfirmConsentFn confirm =
        interactive ? stt::ConfirmConsentFn([](const std::string& provider,
                                               const std::string& host) {
            std::cout << "Enable cloud STT provider '" << provider << "'";
            if (!host.empty()) {
                std::cout << " (audio uploaded to " << host << ")";
            }
            std::cout << "? [y/N]: ";
            const std::optional<std::string> answer = ReadLine();
            if (!answer.has_value()) {
                return false;
            }
            const std::string normalized = NormalizeAnswer(*answer);
            return normalized == "y" || normalized == "yes";
        })
                    : stt::ConfirmConsentFn{};

    const stt::CommandResult result = stt::ApplySttSet(
        config.Store(), parsed.provider, parsed.accept_consent, confirm, env_lookup);
    if (result.exit_code == 0 && !config.Save()) {
        std::cerr << "error: could not save config at " << config_path << "\n";
        return 1;
    }
    for (const std::string& line : result.lines) {
        std::cout << line << "\n";
    }
    return result.exit_code;
}

namespace {

// U9 (2026-12-21 review): a source build has the catalog one directory up
// (the repository root) while CatalogPath() is exe-relative by design - the
// "no models" dead-end must at least say where models.json comes from.
void HintMissingCatalog() {
    if (!std::filesystem::exists(CatalogPath())) {
        std::cout << "hint: no models.json next to the binary - on a source build, copy it "
                     "from the repository root next to the binary (or install the .deb)\n";
    }
}

}  // namespace

int model::ListMain() {
    const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(CatalogPath());
    for (const std::string& warning : catalog.warnings) {
        std::cout << "warning: " << warning << "\n";
    }
    const std::vector<model::Row> rows = model::CatalogState(catalog, model::ModelsDir());
    if (rows.empty()) {
        HintMissingCatalog();
    }
    for (const std::string& line : model::FormatList(rows)) {
        std::cout << line << "\n";
    }
    return 0;
}

int model::InstallMain(const std::string& name, bool assume_yes) {
    // W08-4 (2026-12-21 review): the dispatcher takes NAME positionally at
    // argv[3], so `model install --yes NAME` used to arrive here as
    // name="--yes" and die as "unknown model: --yes". Refuse a
    // flag-shaped name with the real usage (which also documents --yes)
    // instead of printing a bogus model error.
    if (name.rfind("--", 0) == 0) {
        std::cerr << "usage: local-wisper-flow model install [--yes] NAME\n";
        std::cerr << "  (--yes skips the download confirmation; it may come before or "
                     "after the model name)\n";
        return 2;
    }
    const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(CatalogPath());
    for (const std::string& warning : catalog.warnings) {
        std::cout << "warning: " << warning << "\n";
    }
    const std::vector<model::Row> rows = model::CatalogState(catalog, model::ModelsDir());
    if (rows.empty()) {
        HintMissingCatalog();
    }
    for (const model::Row& candidate : rows) {
        if (candidate.name == name) {
            return model::InstallRow(candidate, assume_yes);
        }
    }
    std::cerr << "unknown model: " << name << "\n";
    std::cerr << "models in the catalog:\n";
    for (const std::string& line : model::FormatList(rows)) {
        std::cerr << "  " << line << "\n";
    }
    return 2;
}

// The install flow for an already-resolved catalog row. Setup passes its
// computed rows here so the catalog is parsed and installed models hashed
// exactly once per run (R15-5) - and the consent prompt names the host from
// the row's own URL instead of re-reading the catalog for it.
int model::InstallRow(const model::Row& row, bool assume_yes) {
    if (row.sha256.empty()) {
        std::cerr << row.name << " has no sha256 pin in models.json - refusing to install (FR-03)."
                  << " Add a pinned entry to install it.\n";
        return 1;
    }
    if (row.installed && row.installed_state == "installed, verified") {
        std::cout << row.name << " is already installed and verified (" << model::ModelsDir() << "/"
                  << row.name << ")\n";
        return 0;
    }

    // Consent (FR-03 / D-4): the host and the size are on the table before
    // any byte moves.
    std::cout << "download " << row.name << " (" << HumanSize(row.size_bytes) << ") from "
              << model::HostOfUrl(row.url) << "?\n";
    if (!assume_yes) {
        std::cout << "Proceed? [y/N] ";
        const std::optional<std::string> answer = ReadLine();
        if (!answer.has_value()) {
            std::cerr << "input closed - install aborted\n";
            return 1;
        }
        // U9 (2026-12-21 review): trimmed + lowercased - "YES" used to be
        // parsed as a no.
        const std::string normalized = NormalizeAnswer(*answer);
        if (normalized != "y" && normalized != "yes") {
            std::cout << "aborted\n";
            return 1;
        }
    }
    if (!lwf::download::Available()) {
        std::cerr << "this build has no downloader (install libcurl4-openssl-dev and rebuild, "
                     "see docs/UBUNTU_DEPS.md) - or download the model manually into "
                  << model::ModelsDir() << "\n";
        return 1;
    }

    const std::string dest = model::ModelsDir() + "/" + row.name;
    const auto progress = [](const lwf::download::Progress& p) {
        if (p.total_bytes > 0) {
            std::cerr << "\r" << (p.downloaded_bytes / (1024 * 1024)) << " / "
                      << (p.total_bytes / (1024 * 1024)) << " MiB " << std::flush;
        } else {
            std::cerr << "\r" << (p.downloaded_bytes / (1024 * 1024)) << " MiB " << std::flush;
        }
    };
    // D-11 (R15-6): models.json carries the artifact size - pass it so the
    // disk preflight uses the strict free > size rule and a stale .part
    // larger than the artifact is detected up front, not at the 416
    // fallback. The sha256 pin stays the acceptance authority.
    const lwf::download::Result result =
        lwf::download::Fetch(row.url, dest, row.sha256, progress, row.size_bytes);
    std::cerr << "\n";
    if (!result.ok) {
        std::cerr << "install failed: " << result.error << "\n";
        return 1;
    }
    std::cout << "installed and verified: " << result.path << "\n";

    // Point the config at the new model so the daemon (and setup's final
    // doctor pass) picks it up on the next start/reload.
    const std::string config_path = GetDataDir() + "/config.json";
    ConfigManager config(config_path);
    const std::string key = PointConfigAtModel(config, row);
    if (!config.Save()) {
        // R14-5: the download succeeded but the pin was not persisted - say
        // so and fail honestly instead of printing success.
        std::cerr << "error: " << row.name << " was installed and verified, but the config at "
                  << config_path << " could not be saved - set " << key << " to models/"
                  << row.name << " manually\n";
        return 1;
    }
    std::cout << "config: " << key << "=models/" << row.name
              << " (applies on the next daemon start)\n";
    return 0;
}

int model::RemoveMain(const std::string& name) {
    // Issue #80 (2026-12-28): the argument used to be appended to the
    // models directory unchecked, so `model remove ../config.json` (or any
    // NAME with a separator / "." / "..") deleted a file OUTSIDE it.
    // Accept a bare model filename only - the names `model list` prints.
    if (!model::IsBareModelFilename(name)) {
        std::cerr << "refusing: '" << name
                  << "' is not a bare model filename - model remove takes a name from "
                     "'model list', not a path\n";
        return 1;
    }
    const std::string path = model::ModelsDir() + "/" + name;
    if (!std::filesystem::is_regular_file(path)) {
        std::cerr << "not installed: " << name << "\n";
        return 1;
    }
    std::error_code ec;
    if (!std::filesystem::remove(path, ec)) {
        std::cerr << "could not remove " << path << ": " << ec.message() << "\n";
        return 1;
    }
    std::cout << "removed " << path << "\n";
    return 0;
}

int setup::SetupMain() {
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);
    ConfigManager config(config_path);

    std::cout << "Local WisperFlow setup\n";
    std::cout << "=======================\n";

    // --- Step 1: session + hotkey backend ---------------------------------
    std::cout << "\n(1 of 5) Checking your desktop session...\n";
    const lwf::linuxplatform::Session session = lwf::linuxplatform::DetectSession();
    const lwf::linuxplatform::Capabilities caps = lwf::linuxplatform::ProbeCapabilities();
    const bool evdev_enabled = config.Store().GetBool("hotkey_evdev_enabled");
    std::cout << "  session: " << lwf::linuxplatform::ToString(session) << "\n";
    if (session == lwf::linuxplatform::Session::X11 && caps.x11_hotkey) {
        std::cout << "  hotkey backend: X11 key grab               OK\n";
    } else if (session == lwf::linuxplatform::Session::Wayland &&
               evdev_enabled && caps.evdev_hotkey) {
        std::cout << "  hotkey backend: evdev (enabled)            OK\n";
    } else if (session == lwf::linuxplatform::Session::Wayland &&
               caps.evdev_hotkey && !evdev_enabled) {
        std::cout << "  hotkey backend: evdev available but DISABLED\n"
                  << "  enable hotkey_evdev_enabled in the Hotkeys settings to use it\n";
    } else if (session == lwf::linuxplatform::Session::Wayland && evdev_enabled) {
        std::cout << "  hotkey backend: evdev enabled but /dev/input is not readable\n"
                  << "  check the input group (see docs/UBUNTU_DEPS.md)\n";
    } else if (session == lwf::linuxplatform::Session::Wayland) {
        std::cout << "  hotkey backend: none - use the --trigger toggle fallback\n"
                  << "  (bind a desktop shortcut to: local-wisper-flow --trigger toggle)\n"
                  << "  or enable evdev later (needs the input group, see docs/UBUNTU_DEPS.md)\n";
    } else {
        std::cout << "  hotkey backend: none (headless session)\n";
    }

    // --- Step 2: dictation key ---------------------------------------------
    std::cout << "\n(2 of 5) Choose a dictation key. Hold it to speak, release to type.\n";
    {
        const int current = config.Store().GetInt("hotkey_keysym");
        const std::string current_ptt = config.Store().GetString("hotkey_ptt");
        const bool has_current = current > 0 || !current_ptt.empty();
        const bool capture_available = lwf::linuxhotkey::CanCaptureChord();
        if (!current_ptt.empty()) {
            std::cout << "  current: " << current_ptt << "\n";
        } else if (current > 0) {
            std::cout << "  current: "
                      << lwf::linuxkeys::KeysymDisplayName(static_cast<std::uint32_t>(current))
                      << "\n";
        }
        for (const std::string& line :
             setup::HotkeyMenuLines(current, current_ptt, capture_available)) {
            std::cout << "  " << line << "\n";
        }
        const auto confirm_and_save_chord = [&](const std::string& chord) -> int {
            const auto tested =
                lwf::linuxhotkey::TestChordSupport(chord, BindingRole::PushToTalk);
            if (!tested.first) {
                std::cout << "  unsupported chord: " << tested.second << "\n";
                return 0;  // keep prompting
            }
            const auto warnings = lwf::linuxhotkey::DetectConflicts(
                tested.second, BindingRole::PushToTalk, config.Store());
            for (const std::string& line : setup::FormatCaptureSummary(tested.second, warnings)) {
                std::cout << "  " << line << "\n";
            }
            std::cout << "  Use this hotkey? [Y/n]: ";
            const std::optional<std::string> confirm = ReadLine();
            if (!confirm.has_value()) {
                std::cout << "  input closed - skipping the dictation key step\n";
                return 2;  // EOF skip
            }
            if (!confirm->empty() && ((*confirm)[0] == 'n' || (*confirm)[0] == 'N')) {
                std::cout << "  discarded - pick another option\n";
                return 0;  // keep prompting
            }
            config.Store().SetString("hotkey_ptt", tested.second);
            config.Store().SetInt("hotkey_keysym", 0);
            if (!config.Save()) {
                std::cerr << "error: could not save the config at " << config_path
                          << " - the dictation key was not changed\n";
                return -1;  // fatal save failure
            }
            std::cout << "  dictation key set to " << tested.second << "\n";
            return 1;  // done
        };
        const auto prompt_typed_chord = [&]() -> int {
            std::cout << "  Type chord (e.g. Ctrl+Shift+F9, RightAlt, CapsLock): ";
            const std::optional<std::string> typed = ReadLine();
            if (!typed.has_value()) {
                std::cout << "  input closed - skipping the dictation key step\n";
                return 2;  // EOF skip
            }
            const auto resolved = setup::ResolveTypedChord(*typed, BindingRole::PushToTalk);
            if (!resolved.first) {
                std::cout << "  invalid chord: " << resolved.second << "\n";
                return 0;
            }
            return confirm_and_save_chord(resolved.second);
        };
        std::cout << "Choice [1]: ";
        for (;;) {
            const std::optional<std::string> answer = ReadLine();
            if (!answer.has_value()) {
                // EOF (R14-7): skip - the key stays whatever it is now.
                std::cout << "  input closed - skipping the dictation key step\n";
                break;
            }
            const auto choice = setup::ParseChoice(*answer, 1, 5);
            if (!choice.has_value() || (*choice == 3 && !has_current)) {
                std::cout << "  enter "
                          << (has_current ? "1-5" : "1, 2, 4, or 5") << ": ";
                continue;
            }
            if (*choice == 4) {
                int outcome = 0;
                if (!capture_available) {
                    std::cout << "  no display backend available for capture - "
                                 "falling back to text entry\n";
                    outcome = prompt_typed_chord();
                } else {
                    std::cout << "  Press the hotkey chord now (Escape cancels, "
                                 "10 s timeout)...\n";
                    const lwf::linuxhotkey::CaptureResult cap =
                        lwf::linuxhotkey::CaptureNextChord();
                    if (cap.status == lwf::linuxhotkey::CaptureStatus::Captured) {
                        outcome = confirm_and_save_chord(cap.binding);
                    } else if (cap.status == lwf::linuxhotkey::CaptureStatus::Unavailable) {
                        std::cout << "  " << cap.message << "\n";
                        outcome = prompt_typed_chord();
                    } else {
                        std::cout << "  " << cap.message << "\n";
                        outcome = 0;
                    }
                }
                if (outcome == -1) {
                    return 1;
                }
                if (outcome == 1 || outcome == 2) {
                    break;
                }
                std::cout << "Choice [1]: ";
                continue;
            }
            if (*choice == 5) {
                const int outcome = prompt_typed_chord();
                if (outcome == -1) {
                    return 1;
                }
                if (outcome == 1 || outcome == 2) {
                    break;
                }
                std::cout << "Choice [1]: ";
                continue;
            }
            const int selection = setup::EffectiveHotkeyChoice(*choice, current);
            if (*choice == 3 && has_current) {
                const std::string label =
                    !current_ptt.empty()
                        ? current_ptt
                        : lwf::linuxkeys::KeysymDisplayName(static_cast<std::uint32_t>(current));
                std::cout << "  keeping the current key (" << label << ")\n";
                break;
            }
            if (*choice == 3 && current <= 0) {
                std::cout << "  no current key set - using the default\n";
            }
            const std::uint32_t keysym = setup::HotkeyKeysymFor(selection);
            config.Store().SetInt("hotkey_keysym", static_cast<int>(keysym));
            // An older chord would otherwise override the key just chosen (#57).
            config.Store().SetString("hotkey_ptt", "");
            if (!config.Save()) {
                // R14-5: the choice was never persisted - say so and fail
                // instead of printing success.
                std::cerr << "error: could not save the config at " << config_path
                          << " - the dictation key was not changed\n";
                return 1;
            }
            std::cout << "  dictation key set to " << lwf::linuxkeys::KeysymDisplayName(keysym)
                      << "\n";
            break;
        }
    }

    // --- Step 3: speech model -----------------------------------------------
    std::cout << "\n(3 of 5) Speech model\n";
    {
        const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(CatalogPath());
        for (const std::string& warning : catalog.warnings) {
            std::cout << "warning: " << warning << "\n";
        }
        const std::vector<model::Row> rows = model::CatalogState(catalog, model::ModelsDir());
        const std::string current_model = config.WhisperModelPath();
        if (!current_model.empty()) {
            std::cout << "  current: " << current_model << "\n";
        }
        // R14-3: an empty catalog means the choice loop below has nothing
        // valid to loop over (the default index 1 would be out of range on a
        // closed stdin) - skip the step instead of spinning.
        if (rows.empty()) {
            std::cout << "  no models in the catalog (models.json next to the binary) - nothing "
                         "to install\n"
                      << "  skipped - dictation stays unavailable until a model is "
                         "installed (E-02)\n";
        } else {
            for (const std::string& line : setup::ModelMenu(rows)) {
                std::cout << "  " << line << "\n";
            }
            std::cout << "Choice [1]: ";
            for (;;) {
                const std::optional<std::string> answer = ReadLine();
                if (!answer.has_value()) {
                    // EOF (R14-3/R14-7): spinning on an empty read or silently
                    // installing the default model would both be wrong.
                    std::cout << "  input closed - skipped - dictation stays unavailable until "
                                 "a model is installed (E-02)\n";
                    break;
                }
                const int index = setup::ModelChoiceIndex(*answer, rows);
                if (index == -2) {
                    std::cout << "  enter 1-" << rows.size() << " or 9: ";
                    continue;
                }
                if (index == -1) {
                    std::cout << "  skipped - dictation stays unavailable until a model is "
                                 "installed (E-02)\n";
                    break;
                }
                // The install prompt names the host and asks before downloading
                // (model command consent gate, FR-03); InstallRow reuses these
                // rows instead of re-reading (and re-hashing) the catalog.
                const int rc = model::InstallRow(rows[static_cast<std::size_t>(index)],
                                                /*assume_yes=*/false);
                if (rc != 0) {
                    std::cout << "  model install failed or was declined - retry with "
                                 "`model install` later\n";
                }
                break;
            }
        }
    }

    // --- Step 4: microphone test --------------------------------------------
    std::cout << "\n(4 of 5) Microphone test\n";
#ifdef LWF_BUILD_FULL
    {
        // #30: the test must exercise the CONFIGURED mic_device - the same
        // config.Store().GetString("mic_device") read the daemon does. A
        // plain MiniaudioCapture(16000, 1) tests whatever the session default
        // happens to be while dictation opens the configured device, so the
        // old test could report OK for a device dictation never used.
        const std::string mic_device = config.Store().GetString("mic_device");
        const std::vector<std::string> devices = lwf::audio::EnumerateCaptureDevices();
        const bool configured_found =
            std::find(devices.begin(), devices.end(), mic_device) != devices.end();
        if (!mic_device.empty() && !configured_found) {
            // The configured device cannot be opened - the test FAILS, which
            // is the point of this step. Running it on the session default
            // instead would print the exact false OK the issue describes; the
            // daemon itself falls back to the default with a logged warning.
            for (const std::string& line : setup::MicDeviceMissingLines(mic_device, devices)) {
                std::cout << "  " << line << "\n";
            }
        } else {
            std::cout << "  say something for 3 seconds...\n";
            try {
                MiniaudioCapture audio(16000, 1, mic_device);
                // #30: report the opened device name ("" only when even the
                // name query fails). A requested device that did not open
                // shows up here as a different name - fail instead of
                // passing the test on another device.
                const std::string opened = audio.DeviceName();
                if (!mic_device.empty() && opened != mic_device) {
                    throw std::runtime_error("configured microphone '" + mic_device +
                                             "' failed to open (fell back to the session "
                                             "default)");
                }
                if (!opened.empty()) {
                    std::cout << "  device: " << opened << "\n";
                }
                audio.Start();
                std::this_thread::sleep_for(std::chrono::seconds(3));
                audio.Stop();
                // Issue #31: the capture records nothing itself anymore - the
                // real-time callback pushes frames into its transport ring and
                // the consumer owns the accumulation. Drain the ring into a
                // local buffer (the stopped device means nothing more can
                // arrive after this loop).
                std::vector<float> samples;
                {
                    float scratch[1024];
                    for (;;) {
                        const std::size_t n = audio.DrainAudio(scratch, sizeof(scratch) / sizeof(scratch[0]));
                        if (n == 0) {
                            break;
                        }
                        samples.insert(samples.end(), scratch, scratch + n);
                    }
                }
                double peak = 0.0;
                double sum_squares = 0.0;
                for (const float s : samples) {
                    peak = std::max(peak, std::abs(static_cast<double>(s)));
                    sum_squares += static_cast<double>(s) * static_cast<double>(s);
                }
                const double rms =
                    samples.empty()
                        ? 0.0
                        : std::sqrt(sum_squares / static_cast<double>(samples.size()));
                if (samples.empty()) {
                    std::cout << "  no samples captured - check the input device (E-10)\n";
                } else if (rms > 0.002) {
                    std::cout << "  heard you (level OK: peak " << peak << ", rms " << rms << ")\n";
                } else {
                    std::cout << "  too quiet (rms " << rms
                              << ") - check the input device in system settings (E-10)\n";
                }
            } catch (const std::exception& e) {
                std::cout << "  microphone test failed: " << e.what() << " (E-10)\n";
            }
        }
    }
#else
    std::cout << "  " << setup::MicTestUnavailableNote() << "\n";
#endif

    // --- Step 5: autostart ----------------------------------------------------
    std::cout << "\n(5 of 5) Start Local WisperFlow when you log in? [Y/n]: ";
    {
        const std::optional<std::string> answer = ReadLine();
        if (!answer.has_value()) {
            // EOF (R14-7): an empty answer is a YES on this prompt - a closed
            // stdin must not silently enable autostart. Skip instead.
            std::cout << "  input closed - autostart skipped (enable later: "
                         "local-wisper-flow autostart enable)\n";
        } else {
            // U9 (2026-12-21 review): trimmed + lowercased - typing "YES"
            // used to silently skip autostart. Empty stays the documented
            // default (yes).
            const std::string normalized = NormalizeAnswer(*answer);
            const bool enable =
                normalized.empty() || normalized == "y" || normalized == "yes";
            if (enable) {
                const autostart::Result result = autostart::Enable("");
                std::cout << "  autostart: " << result.detail << "\n";
            } else {
                std::cout << "  autostart skipped (enable later: local-wisper-flow "
                              "autostart enable)\n";
            }
        }
    }

    // --- Optional: Cloud STT provider ----------------------------------------
    std::cout << "\n(optional) Cloud STT provider\n";
    {
        const std::string current_provider = config.SttProvider();
        for (const std::string& line : setup::SttProviderMenuLines(current_provider)) {
            std::cout << "  " << line << "\n";
        }
        std::cout << "Choose [5]: ";
        const std::optional<std::string> answer = ReadLine();
        if (!answer.has_value()) {
            std::cout << "  input closed - keeping current provider (" << current_provider
                      << ")\n";
        } else {
            const std::optional<std::string> picked =
                setup::ParseSttProviderChoice(*answer, current_provider);
            if (!picked.has_value()) {
                std::cout << "  invalid choice - keeping current provider ("
                          << current_provider << ")\n";
            } else if (!picked->empty()) {
                const std::string secrets_path = lwf::secrets::SecretsPath(data_dir);
                const auto env_lookup = [secrets_path](const std::string& env_name) {
                    return lwf::secrets::HasSecret(env_name, secrets_path);
                };
                const stt::ConfirmConsentFn confirm = [](const std::string& provider,
                                                         const std::string& host) {
                    std::cout << "  Upload dictated audio to " << provider;
                    if (!host.empty()) {
                        std::cout << " (" << host << ")";
                    }
                    std::cout << "? [y/N]: ";
                    const std::optional<std::string> consent_ans = ReadLine();
                    if (!consent_ans.has_value()) {
                        return false;
                    }
                    const std::string normalized = NormalizeAnswer(*consent_ans);
                    return normalized == "y" || normalized == "yes";
                };
                const stt::CommandResult stt_res =
                    stt::ApplySttSet(config.Store(), *picked, false, confirm, env_lookup);
                if (stt_res.exit_code == 0) {
                    if (!config.Save()) {
                        std::cerr << "  warning: could not save config at " << config_path
                                  << "\n";
                    }
                }
                for (const std::string& line : stt_res.lines) {
                    std::cout << "  " << line << "\n";
                }
            }
        }
    }

    // --- Done: notify a running daemon ---------------------------------------
    // Setup writes the Linux-only hotkey keysym into config.json. A running
    // daemon must reload it now; otherwise the wizard says the new key is set
    // while the old key remains active until a manual restart.
    const int running_daemon_pid = lwf::linuxplatform::ReadDaemonPid();
    if (running_daemon_pid > 0) {
        if (lwf::linuxplatform::SendReloadToDaemon(running_daemon_pid)) {
            std::cout << "\n  running daemon notified; hotkey settings reloaded\n";
        } else {
            std::cout << "\n  warning: could not notify the running daemon; "
                         "restart it with systemctl --user restart "
                         "local-wisper-flow.service\n";
        }
    } else {
        std::cout << "\n  no daemon is currently running; the saved settings will "
                     "apply at the next start\n";
    }

    // --- CLI shorthand alias (`lwf`) -------------------------------------------
    {
        const char* path_env_raw = std::getenv("PATH");
        const std::string path_env = path_env_raw != nullptr ? path_env_raw : "";
        const alias::Result alias_res = alias::InstallLwfAlias(
            alias::ResolveTargetExecutable(), alias::DefaultUserBinDir(), path_env);
        if (alias_res.ok) {
            std::cout << "\n  CLI shorthand installed: " << alias_res.detail
                      << " (run `lwf` to open the settings TUI)\n";
            if (!alias_res.in_path) {
                std::cout << "  note: add ~/.local/bin to your PATH to use `lwf` directly:\n"
                          << "    export PATH=\"$HOME/.local/bin:$PATH\"\n";
            }
        } else {
            std::cout << "\n  CLI shorthand `lwf` skipped: " << alias_res.detail << "\n";
        }
    }

    // --- Done: verify with doctor ----------------------------------------------
    std::cout << "\nDone. Verifying the setup...\n";
    const int doctor_rc = DoctorMain();
    std::cout << "\nTry it: hold your dictation key, say \"hello\", release.\n"
              << "Run `lwf` to open the settings TUI, or `lwf doctor` any time to re-check.\n";
    return doctor_rc;
}

int calibrate::CalibrateMain() {
    // Issue #49: the one-click VAD / noise-floor calibration. Everything
    // decision-shaped lives in the pure modules (core/VadCalibration.cpp,
    // audio/VadCalibrator.cpp, the helpers above); this function only
    // gathers input, prints, persists and signals the daemon.
    const std::string data_dir = GetDataDir();
    const std::string config_path = ConfigPathWithSeeding(data_dir);
    ConfigManager config(config_path);

    std::cout << "Local WisperFlow VAD calibration\n";
    std::cout << "==================================\n";

#ifdef LWF_BUILD_FULL
    // #30 lesson (same class as the setup mic test): calibrate the
    // CONFIGURED device, not whatever the session default is. A green
    // calibration on another microphone would write a threshold for a mic
    // the daemon never uses.
    const std::string mic_device = config.Store().GetString("mic_device");
    // Namespaced like the other two call sites (Mains.cpp:206/804): the
    // unqualified spelling only compiled in the light build's ifdef shape -
    // the full build (LWF_BUILD_FULL, the only one that compiles this
    // region) failed with 'EnumerateCaptureDevices was not declared'.
    const std::vector<std::string> devices = lwf::audio::EnumerateCaptureDevices();
    const bool configured_found =
        std::find(devices.begin(), devices.end(), mic_device) != devices.end();
    if (!mic_device.empty() && !configured_found) {
        for (const std::string& line : setup::MicDeviceMissingLines(mic_device, devices)) {
            std::cout << "  " << line << "\n";
        }
        return 1;
    }

    const double current = config.VadThreshold();
    RealClock clock;
    try {
        std::unique_ptr<MiniaudioCapture> audio;
        try {
            audio = std::make_unique<MiniaudioCapture>(16000, 1, mic_device);
        } catch (const std::bad_alloc&) {
            throw;  // out-of-memory stays fatal like every other allocation
        }
        // #30: fail on a requested device that silently fell back to the
        // session default instead of calibrating the wrong microphone.
        const std::string opened = audio->DeviceName();
        if (!mic_device.empty() && opened != mic_device) {
            throw std::runtime_error("configured microphone '" + mic_device +
                                     "' failed to open (fell back to the session default)");
        }
        if (!opened.empty()) {
            std::cout << "  device: " << opened << "\n";
        }

        vadcal::VadCalibrator calibrator(std::move(audio));
        const vadcal::VadCalibrator::Options options;
        const vadcal::VadCalibrator::WaitFn wait = [](std::chrono::milliseconds slice) {
            std::this_thread::sleep_for(slice);
        };
        const vadcal::VadCalibrator::ProgressFn progress =
            [](const vadcal::VadCalibrator::PhaseEvent& event) {
                if (event.phase == vadcal::VadCalibrator::PhaseEvent::Phase::Silence) {
                    std::cout << "\n  stay SILENT for " << event.duration_ms.count() / 1000
                              << " seconds (measuring the noise floor)...\n";
                } else if (event.phase == vadcal::VadCalibrator::PhaseEvent::Phase::Speech) {
                    std::cout << "\n  now SPEAK normally for " << event.duration_ms.count() / 1000
                              << " seconds...\n";
                }
            };

        const vadcal::VadCalibrator::Recording recording =
            calibrator.Collect(clock, options, wait, progress);
        if (!recording.completed) {
            std::cout << "\n  no samples captured - check the input device (E-10)\n";
            return 1;
        }

        const vadcal::Suggestion suggestion =
            vadcal::Calibrate(recording.silence, recording.speech);
        std::cout << "\n";
        for (const std::string& line :
             calibrate::FormatReport(recording.silence, recording.speech, suggestion, current)) {
            std::cout << "  " << line << "\n";
        }

        if (!calibrate::ShouldPersist(suggestion)) {
            std::cout << "\n  nothing was written - re-run and SPEAK during the second "
                         "segment, or edit vad_threshold manually\n";
            return 1;
        }

        config.SetVadThreshold(static_cast<float>(suggestion.vad_threshold));

        // The gain hint is a suggestion, not a silent write: ask before
        // flipping an engine behavior key (and say honestly that it is
        // restart-only on Linux).
        if (suggestion.quiet_speech_boost &&
            !config.Store().GetBool("quiet_speech_boost")) {
            std::cout << "\n  enable quiet_speech_boost as well? [Y/n]: ";
            const std::optional<std::string> answer = ReadLine();
            bool enable = false;
            if (!answer.has_value()) {
                // EOF (R14-7): a closed stdin must not silently accept the
                // default YES - skip the optional hint, keep the calibration.
                std::cout << "\n  input closed - boost hint skipped\n";
            } else {
                const std::string normalized = NormalizeAnswer(*answer);
                enable = normalized.empty() || normalized == "y" || normalized == "yes";
            }
            if (enable) {
                config.Store().SetBool("quiet_speech_boost", true);
                std::cout << "  quiet_speech_boost enabled (applies after a daemon restart)\n";
            }
        }

        if (!config.Save()) {
            std::cerr << "error: could not save the config at " << config_path
                      << " - the threshold was not changed\n";
            return 1;
        }
        char written[32];
        std::snprintf(written, sizeof(written), "%.3f", suggestion.vad_threshold);
        std::cout << "\n  vad_threshold " << written << " written to " << config_path << "\n";

        // Issue #49 "applies live": a running daemon picks the value up
        // through its SIGHUP reload (main.cpp pushes it into the engine via
        // SetVadThreshold). Without a daemon it applies at the next start.
        const int pid = lwf::linuxplatform::ReadDaemonPid();
        const bool reloaded =
            pid > 0 && lwf::linuxplatform::SendReloadToDaemon(pid);
        if (reloaded) {
            std::cout << "  daemon (pid " << pid << ") reloaded - the threshold applies "
                         "live\n";
        } else {
            std::cout << "  no running daemon signaled - the threshold applies at the "
                         "next daemon start\n";
        }
        std::cout << "  fine-tune later: the settings TUI (Speech & STT) or the web GUI's "
                     "VAD sensitivity slider\n";
        return 0;
    } catch (const std::exception& e) {
        std::cout << "  calibration failed: " << e.what() << " (E-10)\n";
        return 1;
    }
#else
    // Light build: no capture stack at all - the same honest E-01 note the
    // setup wizard's mic step prints, instead of a silent no-op command.
    std::cout << "  " << setup::MicTestUnavailableNote() << "\n";
    std::cout << "  VAD calibration needs the full build's capture support\n";
    return 1;
#endif
}

}  // namespace lwf::cli
