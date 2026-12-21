#include <doctest/doctest.h>
#include "test_env.h"

#include "os/AppPaths.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace {

// V0ConfigFixture (test_config_compat / test_settings / test_transform)
// seeds a CWD `config.json` when missing, and this binary's cases share one
// process - on a rerun (e.g. ctest --rerun-failed) that file makes
// ResolveConfigPath's CWD fallback win over LWF_HOME and this case fails.
// A stray config.json in the EXE DIR (build/) defeats the case the same way
// (ResolveConfigPath checks the exe dir before the LWF_HOME fallback).
// Stash both for the case's duration and restore them after (R22-1
// hardening; the stash names are only visible mid-case).
class ConfigStash {
public:
    explicit ConfigStash(std::string path)
        : path_(std::move(path)), stash_(path_ + ".apppaths-stash") {
        std::error_code ec;
        std::filesystem::rename(path_, stash_, ec);
        stashed_ = !ec;
    }
    ~ConfigStash() {
        if (stashed_) {
            std::error_code ec;
            std::filesystem::rename(stash_, path_, ec);
        }
    }
    ConfigStash(const ConfigStash&) = delete;
    ConfigStash& operator=(const ConfigStash&) = delete;

private:
    std::string path_;
    std::string stash_;
    bool stashed_ = false;
};

class EnvGuard {
public:
    explicit EnvGuard(const char* name) : name_(name) {
        const char* existing = std::getenv(name);
        had_value_ = existing != nullptr;
        if (had_value_) {
            value_ = existing;
        }
    }

    ~EnvGuard() {
        if (had_value_) {
#ifdef _WIN32
            _putenv_s(name_.c_str(), value_.c_str());
#else
            lwf_test::SetEnv(name_.c_str(), value_.c_str());
#endif
        } else {
#ifdef _WIN32
            _putenv_s(name_.c_str(), "");
#else
            lwf_test::UnsetEnv(name_.c_str());
#endif
        }
    }

    void Set(const std::string& value) {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value.c_str());
#else
        lwf_test::SetEnv(name_.c_str(), value.c_str());
#endif
    }

    void Clear() {
#ifdef _WIN32
        _putenv_s(name_.c_str(), "");
#else
        lwf_test::UnsetEnv(name_.c_str());
#endif
    }

private:
    std::string name_;
    std::string value_;
    bool had_value_ = false;
};

void WriteFile(const std::string& path, const std::string& body) {
    std::ofstream file(path);
    file << body;
}

// R22-1: this case used to hardcode the binary name ("lwf-tests") and
// silently drifted when the lwf_tests target got renamed. Derive the
// running binary's name from the OS instead so the assertion survives
// future renames: argv[0] (first NUL-terminated field of /proc/self/cmdline)
// on Linux, the module path on Windows.
std::string SelfExeName() {
#if defined(_WIN32)
    char buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(std::string(buffer, length)).filename().string();
#elif defined(__linux__)
    std::ifstream file("/proc/self/cmdline", std::ios::binary);
    std::string argv0;
    if (!file || !std::getline(file, argv0, '\0') || argv0.empty()) {
        return {};
    }
    return std::filesystem::path(argv0).filename().string();
#else
    // No portable way to reach argv[0]/the module path here; the exe-dir
    // case degrades to an explicit no-op instead of guessing a name.
    return {};
#endif
}

}  // namespace

TEST_CASE("exe dir points at the running binary") {
    const std::string exe_name = SelfExeName();
    if (exe_name.empty()) {
        // doctest has no SKIP; a MESSAGE no-op is the honest degradation on
        // platforms without an argv[0]/module-path source (R23-4 pattern).
        MESSAGE("no argv[0]/module path available on this platform - nothing to probe");
        return;
    }
    const std::string exe_dir = AppPaths::ExeDir();
    INFO("exe_dir=", exe_dir, " exe_name=", exe_name);
    CHECK(AppPaths::FileExists(AppPaths::JoinPath(exe_dir, exe_name)));
}

TEST_CASE("data dir honors LWF_HOME") {
    EnvGuard guard("LWF_HOME");
    // W09-3: pid-scoped so a concurrent lwf_tests run cannot remove_all
    // this process's fixture mid-case.
    const std::string temp =
        (std::filesystem::temp_directory_path() /
         ("lwf-data-test-" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(temp);
    std::filesystem::create_directories(temp);
    guard.Set(temp);
    CHECK(AppPaths::DataDir() == temp);
}

TEST_CASE("resolve config prefers LWF_HOME then data dir") {
    // Hide any stray CWD config.json AND build-dir (exe dir) config.json from
    // the fallback chain for the duration of this case.
    ConfigStash cwd_stash("config.json");
    ConfigStash exe_stash(AppPaths::JoinPath(AppPaths::ExeDir(), "config.json"));
    EnvGuard guard("LWF_HOME");
    // W09-3: pid-scoped (same reason as the LWF_HOME data-dir case above).
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf-cfg-test-" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);

    guard.Set(base);
    const std::string resolved = AppPaths::ResolveConfigPath();
    // ResolveConfigPath can also fall back to a config.json in the process
    // CWD (the repo root when lwf_tests runs under ctest). A stray
    // untracked root config.json must never make this case write outside
    // its temp home, so the write leg only runs once the resolution is
    // proven to sit inside the temp home (R22-1).
    const std::string expected = AppPaths::JoinPath(base, "config.json");
    INFO("resolved=", resolved, " expected=", expected);
    REQUIRE(resolved == expected);

    WriteFile(resolved, "{}");
    CHECK(AppPaths::ResolveConfigPath() == resolved);
}

TEST_CASE("resolve asset finds files next to the exe") {
    const std::string exe_dir = AppPaths::ExeDir();
    const std::string name = "apppaths_probe.txt";
    const std::string probe = AppPaths::JoinPath(exe_dir, name);
    WriteFile(probe, "x");
    const std::string resolved = AppPaths::ResolveAsset(name);
    CHECK(AppPaths::FileExists(resolved));
    CHECK(resolved.find(name) != std::string::npos);
    std::filesystem::remove(probe);
    CHECK(AppPaths::ResolveAsset("definitely_missing_asset.bin") ==
          "definitely_missing_asset.bin");
}

TEST_CASE("resolve asset keeps absolute paths untouched") {
#ifdef _WIN32
    CHECK(AppPaths::ResolveAsset("C:\\models\\model.bin") == "C:\\models\\model.bin");
#else
    CHECK(AppPaths::ResolveAsset("/opt/models/model.bin") == "/opt/models/model.bin");
#endif
}

TEST_CASE("resolve asset honors LWF_HOME for relative paths") {
    EnvGuard guard("LWF_HOME");
    // W09-3: pid-scoped (same reason as the LWF_HOME data-dir case above).
    const std::string base =
        (std::filesystem::temp_directory_path() /
         ("lwf-asset-test-" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    guard.Set(base);
    WriteFile(AppPaths::JoinPath(base, "model.bin"), "x");
    CHECK(AppPaths::ResolveAsset("model.bin") == AppPaths::JoinPath(base, "model.bin"));
}
