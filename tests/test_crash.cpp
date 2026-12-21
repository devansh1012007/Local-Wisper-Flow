#include "core/AppVersion.h"
#include "core/CrashReporter.h"
#include "core/Log.h"
#include "test_env.h"

#ifndef _WIN32
#include "os/CrashHandler.h"

#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <system_error>
#endif

#include <doctest/doctest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string ReadFile(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream out;
    out << file.rdbuf();
    return out.str();
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::trunc);
    file << content;
}

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::size_t CountCrashFiles(const std::string& logs_dir) {
    std::size_t count = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(logs_dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("crash-", 0) == 0 && name.size() > 10 &&
            name.compare(name.size() - 4, 4, ".txt") == 0) {
            ++count;
        }
    }
    return count;
}

TEST_CASE("crash report contains version exception code fsm state and log tail") {
    // W09-3: pid-scoped so a concurrent lwf_tests run cannot remove_all
    // this process's crash-log fixture mid-case.
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf_crash_test_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    const std::string logs = base + "/logs";

    lwf::Log::Init(logs);
    lwf::Log::Info("line one before crash");
    lwf::Log::Warning("line two before crash");

    const std::string path = lwf::CrashReporter::WriteCrashReport(logs, "0xC0000005", "3",
                                                                  "access violation while injecting");
    REQUIRE_FALSE(path.empty());
    const std::string content = ReadFile(path);
    // R22-3: assert on the AppVersion value, not a hard-coded literal, so
    // the check survives a version bump.
    CHECK(content.find(std::string("app: Local WisperFlow ") + lwf::AppVersion()) !=
          std::string::npos);
    CHECK(content.find("0xC0000005") != std::string::npos);
    CHECK(content.find("fsm_state: 3") != std::string::npos);
    CHECK(content.find("access violation while injecting") != std::string::npos);
    CHECK(content.find("line one before crash") != std::string::npos);
    CHECK(content.find("line two before crash") != std::string::npos);

    CHECK(lwf::CrashReporter::HasCrashReports(logs));
    const std::string found = lwf::CrashReporter::FindUnseenCrash(logs);
    CHECK(found == path);
    CHECK(lwf::CrashReporter::MarkSeen(found));
    CHECK_FALSE(lwf::CrashReporter::HasCrashReports(logs));
    std::filesystem::remove_all(base);
}

TEST_CASE("recent log lines returns the tail in order up to the cap") {
    // W09-3: pid-scoped (same reason as the crash-report case above).
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf_ring_test_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    lwf::Log::Init(base + "/logs");
    for (int i = 0; i < 20; ++i) {
        lwf::Log::Info("ring line " + std::to_string(i));
    }
    const std::vector<std::string> lines = lwf::Log::RecentLines(5);
    REQUIRE(lines.size() == 5);
    CHECK(lines[0].find("ring line 15") != std::string::npos);
    CHECK(lines[4].find("ring line 19") != std::string::npos);
    const std::vector<std::string> all = lwf::Log::RecentLines(1000);
    REQUIRE(all.size() >= 20);
    std::filesystem::remove_all(base);
}

TEST_CASE("app version constant is populated by the build") {
    const std::string version = lwf::AppVersion();
    CHECK_FALSE(version.empty());
    CHECK(version.find("0.0.0-dev") == std::string::npos);
}

TEST_CASE("old crash reports and seen markers are pruned by the startup scan") {
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf_crash_prune_test_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    const std::string logs = base + "/logs";
    std::filesystem::create_directories(logs);

    const std::int64_t now = NowMs();
    const std::int64_t stale = now - 40LL * 24 * 3600 * 1000;  // past 30 days
    WriteFile(logs + "/crash-" + std::to_string(stale) + ".txt", "ancient crash");
    WriteFile(logs + "/crash-" + std::to_string(stale) + ".seen.txt", "ancient seen");
    // kink 9: build the expected path natively so the comparison does not
    // depend on the platform separator.
    const std::string fresh =
        (std::filesystem::path(logs) / ("crash-" + std::to_string(now) + ".txt")).string();
    WriteFile(fresh, "fresh crash");

    // R12-7: FindUnseenCrash is the daemon-start scan, so it prunes.
    const std::string found = lwf::CrashReporter::FindUnseenCrash(logs);
    CHECK(found == fresh);
    CHECK_FALSE(std::filesystem::exists(logs + "/crash-" + std::to_string(stale) + ".txt"));
    CHECK_FALSE(std::filesystem::exists(logs + "/crash-" + std::to_string(stale) + ".seen.txt"));
    CHECK(std::filesystem::exists(fresh));
    std::filesystem::remove_all(base);
}

TEST_CASE("crash report files are capped when too many accumulate") {
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf_crash_cap_test_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    const std::string logs = base + "/logs";
    std::filesystem::create_directories(logs);

    const std::int64_t now = NowMs();
    for (int i = 0; i < 25; ++i) {
        WriteFile(logs + "/crash-" + std::to_string(now - i * 1000) + ".txt", "crash");
    }

    // R12-7: only the newest 20 crash files may remain.
    const std::string found = lwf::CrashReporter::FindUnseenCrash(logs);
    CHECK_FALSE(found.empty());
    CHECK(CountCrashFiles(logs) == 20);
    CHECK(std::filesystem::exists(logs + "/crash-" + std::to_string(now) + ".txt"));
    CHECK_FALSE(std::filesystem::exists(logs + "/crash-" + std::to_string(now - 24000) + ".txt"));
    std::filesystem::remove_all(base);
}

TEST_CASE("crash report write failure returns an empty path") {
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf_crash_openfail_test_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    const std::string blocker = base + "/blocker.txt";
    WriteFile(blocker, "a file where the logs directory should be");

    // R12-8: when the report file cannot be opened, no path is returned.
    CHECK(lwf::CrashReporter::WriteCrashReport(blocker, "x", "y", "").empty());
    std::filesystem::remove_all(base);
}

#ifndef _WIN32
TEST_CASE("linux crash handler writes a complete marker on a fatal signal (P0-4, audit H3)") {
    // The handler _exit()s, so it must run in a forked child; the parent
    // then verifies the crash-<ts>.txt marker and its body. At the audited
    // HEAD the marker was effectively never created: AppendText compared
    // its length against sizeof(char*) (7 usable bytes), AppendDigits was
    // unbounded, and the path was never NUL-terminated, so open() read
    // stack garbage.
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf_crash_marker_test_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    const std::string logs = base + "/logs";
    std::filesystem::create_directories(logs);

    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        lwf::CrashHandler::Install(logs, nullptr);
        ::raise(SIGSEGV);
        ::_exit(0);  // unreachable: the handler _exit()s 128 + signal
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 128 + SIGSEGV);

    bool found = false;
    std::string marker_content;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(logs, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("crash-", 0) == 0 && name.size() > 10 &&
            name.compare(name.size() - 4, 4, ".txt") == 0) {
            found = true;
            marker_content = ReadFile(entry.path().string());
            break;
        }
    }
    REQUIRE(found);
    CHECK_FALSE(marker_content.empty());
    CHECK(marker_content.find("app: Local WisperFlow") != std::string::npos);
    CHECK(marker_content.find("exception: signal 11") != std::string::npos);
    CHECK(marker_content.find("fsm_state: -1") != std::string::npos);
    std::filesystem::remove_all(base);
}
#endif

}
