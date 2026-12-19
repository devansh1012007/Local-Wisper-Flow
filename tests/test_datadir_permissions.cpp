#include <doctest/doctest.h>
#include "test_env.h"

#include "core/CrashReporter.h"
#include "core/HistoryStore.h"
#include "core/Log.h"
#include "core/SettingsStore.h"
#include "os/DataDir.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

// Scoped environment override (set in the constructor, restored in the
// destructor), following the pattern in tests/test_linux_injector.cpp.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name.c_str(), value.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// stat(2) permission bits of a path (masked to the rwx classes); REQUIREs
// inside so a missing file fails the case with the path in the log.
std::uint32_t ModeOf(const std::string& path) {
    struct stat st {};
    const int rc = ::stat(path.c_str(), &st);
    REQUIRE_MESSAGE(rc == 0, ("stat failed: " + path).c_str());
    return static_cast<std::uint32_t>(st.st_mode & 0777);
}

}  // namespace

TEST_CASE("data dir and daemon files are created private (P1-9, audit M5)") {
    // Transcripts (history.jsonl), logs and the crash report carry
    // dictation content; the data dir and every file under it must be
    // user-private. The daemon sequence below creates exactly what the
    // daemon creates on a fresh profile, and the test asserts the modes
    // WITHOUT relying on the daemon's umask(077) (tests run with the
    // harness umask), so the explicit chmods must do the work.
    const std::filesystem::path base = std::filesystem::temp_directory_path() /
                                      ("lwf-perms-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(base, ec);

    // The daemon-side sequence on a fresh per-user data home: the data dir
    // (GetDataDir), logs dir + first line (Log::Init/Info), history append,
    // settings save, crash report.
    EnvOverride home("LWF_HOME", "");
    lwf_test::UnsetEnv("LWF_HOME");
    EnvOverride xdg("XDG_DATA_HOME", (base / "xdg").string());

    const std::string data_dir = GetDataDir();
    REQUIRE(data_dir == (base / "xdg" / "LocalWisperFlow").string());

    lwf::Log::Init(data_dir + "/logs");
    lwf::Log::Info("permission smoke");

    {
        HistoryStore history(data_dir + "/history.jsonl", /*enabled=*/true, false, 100, 90);
        HistoryEntry entry;
        entry.timestamp = 1;
        entry.text = "transcribed words";
        history.Append(entry);
    }

    {
        SettingsStore settings(data_dir + "/config.json");
        settings.SetBool("dictation_enabled", true);
        settings.Save();
        settings.Save();  // second save produces the .bak copy
    }

    const std::string crash_path =
        lwf::CrashReporter::WriteCrashReport(data_dir + "/logs", "test", "0", "");

    CHECK(ModeOf(data_dir) == 0700);
    CHECK(ModeOf(data_dir + "/logs") == 0700);
    CHECK(ModeOf(data_dir + "/logs/lwf.log") == 0600);
    CHECK(ModeOf(data_dir + "/history.jsonl") == 0600);
    CHECK(ModeOf(data_dir + "/config.json") == 0600);
    CHECK(ModeOf(data_dir + "/config.json.bak") == 0600);
    REQUIRE(!crash_path.empty());
    CHECK(ModeOf(crash_path) == 0600);

    std::filesystem::remove_all(base, ec);
}
