// Autostart tests (P2-5, FR-04): the unit contract (no root anywhere, the
// ExecStart line, WantedBy, XDG_CONFIG_HOME-aware paths) plus the enable /
// disable / status state machine exercised against a temp HOME with a fake
// systemctl on PATH - real systemd behavior stays a manual VM row.

#include "cli/Autostart.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace {

class TempHome {
public:
    TempHome() {
        home_ = (std::filesystem::temp_directory_path() /
                ("lwf_autostart_" + std::to_string(counter_++)))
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

std::vector<std::string> CtlLog(const std::string& dir) {
    std::vector<std::string> lines;
    std::ifstream file(dir + "/ctl.log");
    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

}  // namespace

TEST_CASE("unit content pins the per-user contract") {
    const std::string unit = lwf::cli::autostart::UnitContent("/opt/lwf/local-wisper-flow");
    CHECK(unit.find("ExecStart=/opt/lwf/local-wisper-flow --daemon") != std::string::npos);
    CHECK(unit.find("WantedBy=default.target") != std::string::npos);
    CHECK(unit.find("Restart=on-failure") != std::string::npos);
    // FR-04: nothing here may need root - the unit has no User=/Group=
    // directives and no install-time hooks.
    CHECK(unit.find("User=") == std::string::npos);
    CHECK(unit.find("Group=") == std::string::npos);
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
    // the unit body carries the requested exe
    std::ifstream unit(lwf::cli::autostart::UnitPath());
    std::string body((std::istreambuf_iterator<char>(unit)), std::istreambuf_iterator<char>());
    CHECK(body.find("ExecStart=/usr/bin/local-wisper-flow --daemon") != std::string::npos);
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
    const lwf::cli::autostart::Result result = lwf::cli::autostart::Disable();
    lwf_test::SetEnv("PATH", old_path_env.c_str());

    REQUIRE(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK_FALSE(std::filesystem::exists(lwf::cli::autostart::UnitPath()));
    const auto log = CtlLog(home.home());
    REQUIRE(log.size() == 3);
    CHECK(log[2] == "--user disable --now localwisperflow.service");
}

TEST_CASE("disable without a unit is an OK no-op") {
    TempHome home;
    const lwf::cli::autostart::Result result = lwf::cli::autostart::Disable();
    CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
    CHECK(result.detail.find("not configured") != std::string::npos);
}

TEST_CASE("status distinguishes missing unit, enabled unit and manager state") {
    TempHome home;
    // no unit file -> disabled
    {
        const lwf::cli::autostart::Result result = lwf::cli::autostart::Status();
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
        const lwf::cli::autostart::Result result = lwf::cli::autostart::Status();
        CHECK(result.kind == lwf::cli::autostart::Kind::Ok);
        CHECK(result.detail.find("enabled") != std::string::npos);
    }
    lwf_test::SetEnv("PATH", old_path_env.c_str());
}
