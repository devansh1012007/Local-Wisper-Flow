// Autostart tests (P2-5, FR-04): the unit contract (no root anywhere, the
// quoted ExecStart line, graphical-session ordering, the sandboxing
// directives, XDG_CONFIG_HOME-aware paths) plus the enable / disable /
// status state machine exercised against a temp HOME with a fake systemctl
// on PATH - real systemd behavior stays a manual VM row. Disable/Status are
// driven through their two-argument seam (the "system unit installed" fact):
// probing the real /usr/lib/systemd/user tree needs root, so the .deb flows
// are pinned hermetically instead.

#include "cli/Autostart.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace {

class TempHome {
public:
    TempHome() {
        // W09-3: the counter alone is process-local, so two concurrent
        // lwf_tests runs both created /tmp/lwf_autostart_0... and appended to
        // the same fake-systemctl ctl.log (asserted on below). Pid-scope the
        // dir like tests/test_linux_notifier.cpp's FakePath so concurrent
        // runs stay isolated.
        home_ = (std::filesystem::temp_directory_path() /
                ("lwf_autostart_" + lwf_test::PidToken() + "_" +
                 std::to_string(counter_++)))
                   .string();
        std::filesystem::create_directories(home_ + "/bin");
        old_xdg_ = std::getenv("XDG_CONFIG_HOME");
        lwf_test::SetEnv("XDG_CONFIG_HOME", (home_ + "/.config").c_str());
    }
    ~TempHome() {
        if (old_xdg_ == nullptr) {
            lwf_test::UnsetEnv("XDG_CONFIG_HOME");
        } else {
            lwf_test::SetEnv("XDG_CONFIG_HOME", old_xdg_);
        }
        std::error_code ec;
        std::filesystem::remove_all(home_, ec);
    }
    const std::string& home() const { return home_; }

private:
    static int counter_;
    std::string home_;
    const char* old_xdg_ = nullptr;
};

int TempHome::counter_ = 0;

// Scoped environment override (same pattern as tests/test_singleinstance.cpp):
// the two-argument form sets the variable, the one-argument form unsets it;
// both restore the previous state in the destructor.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        SavePrevious();
        lwf_test::SetEnv(name_.c_str(), value.c_str());
    }
    explicit EnvOverride(const std::string& name) : name_(name) {
        SavePrevious();
        lwf_test::UnsetEnv(name_.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    EnvOverride(const EnvOverride&) = delete;
    EnvOverride& operator=(const EnvOverride&) = delete;

private:
    void SavePrevious() {
        const char* previous = std::getenv(name_.c_str());
        if (previous != nullptr) {
            previous_ = previous;
            had_previous_ = true;
        }
    }

    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// A fake systemctl that records its argv and answers per the env contract.
void WriteFakeSystemctl(const std::string& dir, int exit_code) {
    const std::string path = dir + "/bin/systemctl";
    std::ofstream out(path, std::ios::trunc);
    out << "#!/bin/sh\n"
        << "echo \"$@\" >> " << dir << "/ctl.log\n"
        << "exit " << exit_code << "\n";
    out.close();
    ::chmod(path.c_str(), 0755);
}

// Reachability variant: `is-system-running` answers with the manager state
// on stdout, so the fake prints `state` instead of its argv.
void WriteFakeSystemctlState(const std::string& dir, const std::string& state,
                             int exit_code) {
    const std::string path = dir + "/bin/systemctl";
    std::ofstream out(path, std::ios::trunc);
    out << "#!/bin/sh\n"
        << "echo \"$@\" >> " << dir << "/ctl.log\n"
        << "echo \"" << state << "\"\n"
        << "exit " << exit_code << "\n";
    out.close();
    ::chmod(path.c_str(), 0755);
}

std::vector<std::string> CtlLog(const std::string& dir) {
    std::vector<std::string> lines;
    std::ifstream file(dir + "/ctl.log");
    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

// Scoped PATH swap (the fake systemctl lives in a temp dir).
class ScopedPath {
public:
    explicit ScopedPath(const std::string& dir) {
        old_ = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
        lwf_test::SetEnv("PATH", dir.c_str());
    }
    ~ScopedPath() { lwf_test::SetEnv("PATH", old_.c_str()); }

private:
    std::string old_;
};

}  // namespace

TEST_CASE("unit content pins the per-user contract") {
    const std::string unit = lwf::cli::autostart::UnitContent("/opt/lwf/local-wisper-flow");
    // R14-8: the executable is a quoted single ExecStart word.
    CHECK(unit.find("ExecStart=\"/opt/lwf/local-wisper-flow\" --daemon") != std::string::npos);
    CHECK(unit.find("ExecStart=/opt/lwf/local-wisper-flow") == std::string::npos);
    // R13-1: ordered after - and torn down with - the graphical session, and
    // pulled in by it instead of default.target.
    CHECK(unit.find("After=graphical-session.target") != std::string::npos);
    CHECK(unit.find("PartOf=graphical-session.target") != std::string::npos);
    CHECK(unit.find("WantedBy=graphical-session.target") != std::string::npos);
    CHECK(unit.find("WantedBy=default.target") == std::string::npos);
    CHECK(unit.find("Restart=on-failure") != std::string::npos);
    // R30-3: sandboxing directives.
    CHECK(unit.find("Environment=PATH=/usr/bin:/bin") != std::string::npos);
    CHECK(unit.find("NoNewPrivileges=yes") != std::string::npos);
    CHECK(unit.find("ProtectSystem=full") != std::string::npos);
    CHECK(unit.find("PrivateTmp=no") != std::string::npos);
    CHECK(unit.find("RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6") != std::string::npos);
    // FR-04: nothing here may need root - the unit has no User=/Group=
    // directives and no install-time hooks.
    CHECK(unit.find("User=") == std::string::npos);
    CHECK(unit.find("Group=") == std::string::npos);
}

TEST_CASE("ExecStart quoting survives spaces and percent escapes") {
    // R14-8: a path with spaces stays one ExecStart word inside quotes ...
    const std::string spaces =
        lwf::cli::autostart::UnitContent("/opt/my tools/lwf app");
    CHECK(spaces.find("ExecStart=\"/opt/my tools/lwf app\" --daemon") != std::string::npos);
    // ... and a literal % is doubled so systemd does not read it as a
    // specifier.
    const std::string percent = lwf::cli::autostart::UnitContent("/opt/100%/lwf");
    CHECK(percent.find("ExecStart=\"/opt/100%%/lwf\" --daemon") != std::string::npos);
}

TEST_CASE("unit path resolves XDG_CONFIG_HOME, then HOME/.config") {
    TempHome home;
    CHECK(lwf::cli::autostart::UnitPath().rfind(home.home() + "/.config/systemd/user", 0) ==
          0);
    // XDG unset -> HOME/.config
    lwf_test::UnsetEnv("XDG_CONFIG_HOME");
    const std::string old_home_env = std::getenv("HOME") != nullptr ? std::getenv("HOME") : "";
    lwf_test::SetEnv("HOME", home.home().c_str());
    CHECK(lwf::cli::autostart::UnitPath().rfind(home.home() + "/.config/systemd/user", 0) == 0);
    lwf_test::SetEnv("HOME", old_home_env.c_str());
    lwf_test::SetEnv("XDG_CONFIG_HOME", (home.home() + "/.config").c_str());
    // the unit file itself is the standard name
    CHECK(lwf::cli::autostart::UnitPath().find(lwf::cli::autostart::kUnitName) !=
          std::string::npos);
}

TEST_CASE("enable writes the unit and runs user systemctl enable --now") {
    TempHome home;
    WriteFakeSystemctl(home.home(), 0);
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Enable("/usr/bin/local-wisper-flow");
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    REQUIRE(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK(std::filesystem::is_regular_file(lwf::cli::autostart::UnitPath()));
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 2);
    CHECK(log[0] == "--user daemon-reload");
    CHECK(log[1] == "--user enable --now localwisperflow.service");
    // the unit body carries the requested exe (quoted per R14-8)
    std::ifstream unit(lwf::cli::autostart::UnitPath());
    std::string body((std::istreambuf_iterator<char>(unit)), std::istreambuf_iterator<char>());
    CHECK(body.find("ExecStart=\"/usr/bin/local-wisper-flow\" --daemon") != std::string::npos);
}

TEST_CASE("enable without systemctl degrades to NotSupported with the unit written") {
    TempHome home;
    // no fake systemctl installed: PATH still points at the temp dir
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin-missing").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Enable("/usr/bin/local-wisper-flow");
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    CHECK(result.kind == lwf::cli::autostart::Kind::NotSupported);
    CHECK(std::filesystem::is_regular_file(lwf::cli::autostart::UnitPath()));
    CHECK(result.detail.find("systemctl") != std::string::npos);
}

TEST_CASE("disable removes the unit and stops it first when systemctl works") {
    TempHome home;
    WriteFakeSystemctl(home.home(), 0);
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    (void)lwf::cli::autostart::Enable("/usr/bin/local-wisper-flow");
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Disable("systemctl", /*system_unit_installed=*/false);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    REQUIRE(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK_FALSE(std::filesystem::exists(lwf::cli::autostart::UnitPath()));
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 3);
    CHECK(log[2] == "--user disable --now localwisperflow.service");
}

TEST_CASE("disable without a unit is an OK no-op") {
    TempHome home;
    // The seam pins "no system unit either" so machines with the .deb
    // installed (a real /usr/lib/systemd/user unit) stay hermetic here.
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Disable("systemctl", /*system_unit_installed=*/false);
    CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK(result.detail.find("not configured") != std::string::npos);
}

TEST_CASE("disable disables the packaged unit when only the system unit exists") {
    TempHome home;
    WriteFakeSystemctl(home.home(), 0);
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    // R14-1: .deb install - no user-level file, so the old code silently
    // no-opped while the packaged unit kept autostarting.
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Disable("systemctl", /*system_unit_installed=*/true);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    REQUIRE(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK(result.detail.find("disabled") != std::string::npos);
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 1);
    CHECK(log[0] == "--user disable --now localwisperflow.service");
    CHECK_FALSE(std::filesystem::exists(lwf::cli::autostart::UnitPath()));
}

TEST_CASE("disable surfaces a manager failure for the packaged unit") {
    TempHome home;
    WriteFakeSystemctl(home.home(), 1);
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Disable("systemctl", /*system_unit_installed=*/true);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    CHECK(result.kind == lwf::cli::autostart::Kind::NotSupported);
    CHECK(result.detail.find("could not disable") != std::string::npos);
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 1);
    CHECK(log[0] == "--user disable --now localwisperflow.service");
}

TEST_CASE("disable without systemctl degrades for the packaged unit") {
    TempHome home;
    // no fake systemctl installed: PATH still points at the temp dir
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin-missing").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Disable("systemctl", /*system_unit_installed=*/true);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    CHECK(result.kind == lwf::cli::autostart::Kind::NotSupported);
    CHECK(result.detail.find("systemctl") != std::string::npos);
}

TEST_CASE("status distinguishes missing unit, enabled unit and manager state") {
    TempHome home;
    // no unit anywhere -> disabled (the seam pins "no system unit" so
    // machines with the .deb installed stay hermetic here)
    {
        const lwf::cli::autostart::Result result =
            lwf::cli::autostart::Status("systemctl", /*system_unit_installed=*/false);
        CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
        CHECK(result.detail.find("no unit file") != std::string::npos);
    }
    // unit file + working systemctl (is-enabled exits 0)
    WriteFakeSystemctl(home.home(), 0);
    std::filesystem::create_directories(lwf::cli::autostart::UnitDir());
    std::ofstream(lwf::cli::autostart::UnitPath()) << "[Unit]\n";
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    {
        const lwf::cli::autostart::Result result =
            lwf::cli::autostart::Status("systemctl", /*system_unit_installed=*/false);
        CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
        CHECK(result.detail.find("enabled") != std::string::npos);
    }
    lwf_test::SetEnv("PATH", old_path_env.c_str());
}

TEST_CASE("status reports the enabled packaged unit when only the system unit exists") {
    TempHome home;
    // R14-2: a .deb install has no user-level file; status must still tell
    // the truth about the enabled state.
    WriteFakeSystemctl(home.home(), 0);  // is-enabled exits 0 -> enabled
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Status("systemctl", /*system_unit_installed=*/true);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK(result.detail.find("enabled") != std::string::npos);
    CHECK(result.detail.find("installed unit") != std::string::npos);
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 1);
    CHECK(log[0] == "--user is-enabled localwisperflow.service");
}

TEST_CASE("status reports the packaged unit as not enabled when disabled") {
    TempHome home;
    WriteFakeSystemctl(home.home(), 1);  // is-enabled exits 1 -> not enabled
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Status("systemctl", /*system_unit_installed=*/true);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK(result.detail.find("not enabled") != std::string::npos);
}

TEST_CASE("status without systemctl degrades for the packaged unit") {
    TempHome home;
    // no fake systemctl installed: PATH still points at the temp dir
    const std::string old_path_env = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    lwf_test::SetEnv("PATH", (home.home() + "/bin-missing").c_str());
    const lwf::cli::autostart::Result result =
        lwf::cli::autostart::Status("systemctl", /*system_unit_installed=*/true);
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    CHECK(result.kind == lwf::cli::autostart::Kind::NotSupported);
    CHECK(result.detail.find("systemctl") != std::string::npos);
}

TEST_CASE("systemd reachability treats a degraded manager as reachable") {
    TempHome home;
    std::error_code ec;
    std::filesystem::create_directories(home.home() + "/run/systemd", ec);
    const char* old_xdg_runtime = std::getenv("XDG_RUNTIME_DIR");
    lwf_test::SetEnv("XDG_RUNTIME_DIR", (home.home() + "/run").c_str());
    {
        ScopedPath path_scope(home.home() + "/bin");
        // running (exit 0): reachable
        WriteFakeSystemctlState(home.home(), "running", 0);
        // without a runtime dir the manager is unreachable by definition
        lwf_test::UnsetEnv("XDG_RUNTIME_DIR");
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
        lwf_test::SetEnv("XDG_RUNTIME_DIR", (home.home() + "/run").c_str());
        CHECK(lwf::cli::autostart::SystemdUserReachable());
        // degraded (exit 1) is a live manager too (R14-4): autostart still
        // works through one.
        WriteFakeSystemctlState(home.home(), "degraded", 1);
        CHECK(lwf::cli::autostart::SystemdUserReachable());
        // "offline" also answers exit 1 with non-empty output (verified on
        // systemd 257) but is NOT a reachable manager - the fix must read
        // the state, not just the exit code.
        WriteFakeSystemctlState(home.home(), "offline", 1);
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
    }
    {
        // no systemctl on PATH at all: unreachable
        ScopedPath path_scope(home.home() + "/bin-missing");
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
    }
    if (old_xdg_runtime == nullptr) {
        lwf_test::UnsetEnv("XDG_RUNTIME_DIR");
    } else {
        lwf_test::SetEnv("XDG_RUNTIME_DIR", old_xdg_runtime);
    }
}

// N-4 (2026-12-21 review): $XDG_RUNTIME_DIR is a derive site - the manager
// socket dir (<runtime>/systemd) must not be trusted blind. SingleInstance
// honors the variable only as an absolute directory owned by the effective
// user (R12-2); SystemdUserReachable now refuses anything else before the
// probe, answering "unreachable" exactly like an unset variable.
TEST_CASE("SystemdUserReachable validates $XDG_RUNTIME_DIR before probing (N-4)") {
    TempHome home;
    // The fake records every invocation; an empty ctl.log after the
    // rejections proves the runtime dir was refused BEFORE any systemctl
    // probe ran.
    WriteFakeSystemctlState(home.home(), "running", 0);
    ScopedPath path_scope(home.home() + "/bin");
    std::error_code ec;
    std::filesystem::create_directories(home.home() + "/run/systemd", ec);
    {
        std::ofstream not_a_dir(home.home() + "/not-a-dir");
        not_a_dir << "x";
    }

    // A relative path is refused (probe placement must not depend on cwd).
    {
        EnvOverride relative_env("XDG_RUNTIME_DIR", "lwf-relative-runtime");
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
        CHECK(CtlLog(home.home()).empty());
    }
    // A missing directory is refused without probing.
    {
        EnvOverride missing_env("XDG_RUNTIME_DIR", home.home() + "/run-missing");
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
        CHECK(CtlLog(home.home()).empty());
    }
    // A regular FILE is not a runtime dir: refused, no probe.
    {
        EnvOverride file_env("XDG_RUNTIME_DIR", home.home() + "/not-a-dir");
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
        CHECK(CtlLog(home.home()).empty());
    }
    // A trusted dir WITHOUT the manager socket dir stays unreachable
    // (pre-existing contract, regression-guarded here next to the new
    // rejections).
    std::filesystem::create_directories(home.home() + "/run-empty", ec);
    {
        EnvOverride empty_env("XDG_RUNTIME_DIR", home.home() + "/run-empty");
        CHECK_FALSE(lwf::cli::autostart::SystemdUserReachable());
        CHECK(CtlLog(home.home()).empty());
    }
    // The positive control: a trusted dir WITH the manager socket dir and a
    // live-manager answer is reachable (same setup as the degraded/running
    // test above).
    {
        EnvOverride valid_env("XDG_RUNTIME_DIR", home.home() + "/run");
        CHECK(lwf::cli::autostart::SystemdUserReachable());
    }
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 1);
    CHECK(log[0] == "--user is-system-running");
}

// N-4: the trust contract itself, factored pure so the wrong-owner branch is
// testable with a fabricated stat (a foreign-owned directory needs root to
// chown).
TEST_CASE("autostart RuntimeDirUsable pins the SingleInstance contract (N-4)") {
    const uid_t self = ::geteuid();
    struct stat st {};
    // A directory owned by the effective user is trusted.
    st.st_mode = S_IFDIR | 0700;
    st.st_uid = self;
    CHECK(lwf::cli::autostart::RuntimeDirUsable("/run/user/1000", st, self));
    // A regular file (fabricated stat mode) is not.
    st.st_mode = S_IFREG | 0600;
    CHECK_FALSE(lwf::cli::autostart::RuntimeDirUsable("/run/user/1000", st, self));
    // A foreign owner (the `sudo -E` case) is not.
    st.st_mode = S_IFDIR | 0700;
    st.st_uid = self + 1;
    CHECK_FALSE(lwf::cli::autostart::RuntimeDirUsable("/run/user/1000", st, self));
    // A relative path is never trusted, whatever the stat says.
    st.st_uid = self;
    CHECK_FALSE(lwf::cli::autostart::RuntimeDirUsable("relative/runtime", st, self));
    CHECK_FALSE(lwf::cli::autostart::RuntimeDirUsable("", st, self));
}
