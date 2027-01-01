#include "os/LinuxRestart.h"

#include "cli/Autostart.h"

#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

using lwf::linuxplatform::BuildDaemonRestartArgv;
using lwf::linuxplatform::IsSystemdManaged;
using lwf::linuxplatform::kSystemdRestartExitCode;
using lwf::linuxplatform::RequestDaemonRestart;
using lwf::linuxplatform::ResolveRestartExecutable;

TEST_CASE("kSystemdRestartExitCode matches EX_TEMPFAIL") {
    CHECK(kSystemdRestartExitCode == 75);
}

TEST_CASE("ResolveRestartExecutable strips kernel deleted suffix and handles empty") {
    CHECK(ResolveRestartExecutable("").empty());
    CHECK(ResolveRestartExecutable("/usr/lib/local-wisper-flow/local-wisper-flow") ==
          "/usr/lib/local-wisper-flow/local-wisper-flow");
    CHECK(ResolveRestartExecutable("/usr/lib/local-wisper-flow/local-wisper-flow (deleted)") ==
          "/usr/lib/local-wisper-flow/local-wisper-flow");
    // Only the exact trailing kernel marker is stripped.
    CHECK(ResolveRestartExecutable("/tmp/foo (deleted)/bar") == "/tmp/foo (deleted)/bar");
}

TEST_CASE("IsSystemdManaged checks INVOCATION_ID presence and non-emptiness") {
    CHECK_FALSE(IsSystemdManaged(nullptr));
    CHECK_FALSE(IsSystemdManaged(""));
    CHECK(IsSystemdManaged("1234567890abcdef"));
}

TEST_CASE("BuildDaemonRestartArgv produces exe plus --daemon") {
    CHECK(BuildDaemonRestartArgv("").empty());
    const auto argv = BuildDaemonRestartArgv("/usr/bin/local-wisper-flow");
    REQUIRE(argv.size() == 2);
    CHECK(argv[0] == "/usr/bin/local-wisper-flow");
    CHECK(argv[1] == "--daemon");
}

TEST_CASE("RequestDaemonRestart prefers systemd when unit is active") {
    bool systemd_called = false;
    bool trigger_called = false;

    const auto res = RequestDaemonRestart(
        []() { return true; },
        [&]() -> std::pair<bool, std::string> {
            systemd_called = true;
            return {true, ""};
        },
        [&]() -> std::pair<bool, std::string> {
            trigger_called = true;
            return {true, "ok: restart queued"};
        });

    CHECK(res.ok);
    CHECK(res.via_systemd);
    CHECK(systemd_called);
    CHECK_FALSE(trigger_called);
    CHECK(res.detail.find(lwf::cli::autostart::kUnitName) != std::string::npos);
}

TEST_CASE("RequestDaemonRestart surfaces systemd restart failure without trigger fallback") {
    bool trigger_called = false;

    const auto res = RequestDaemonRestart(
        []() { return true; },
        []() -> std::pair<bool, std::string> {
            return {false, "failed to restart systemd service: access denied"};
        },
        [&]() -> std::pair<bool, std::string> {
            trigger_called = true;
            return {true, "ok: restart queued"};
        });

    CHECK_FALSE(res.ok);
    CHECK(res.via_systemd);
    CHECK_FALSE(trigger_called);
    CHECK(res.detail.find("access denied") != std::string::npos);
}

TEST_CASE("RequestDaemonRestart falls back to trigger socket when systemd unit is inactive") {
    bool systemd_called = false;
    bool trigger_called = false;

    const auto res = RequestDaemonRestart(
        []() { return false; },
        [&]() -> std::pair<bool, std::string> {
            systemd_called = true;
            return {true, "should not run"};
        },
        [&]() -> std::pair<bool, std::string> {
            trigger_called = true;
            return {true, "ok: restart queued"};
        });

    CHECK(res.ok);
    CHECK_FALSE(res.via_systemd);
    CHECK_FALSE(systemd_called);
    CHECK(trigger_called);
    CHECK(res.detail == "ok: restart queued");
}

TEST_CASE("RequestDaemonRestart gives start guidance when no daemon is reachable") {
    const auto res = RequestDaemonRestart(
        []() { return false; },
        []() -> std::pair<bool, std::string> { return {false, "unused"}; },
        []() -> std::pair<bool, std::string> { return {false, "daemon not running"}; });

    CHECK_FALSE(res.ok);
    CHECK_FALSE(res.via_systemd);
    CHECK(res.detail.find("local-wisper-flow --daemon") != std::string::npos);
    CHECK(res.detail.find("autostart enable") != std::string::npos);
}

using namespace lwf::linuxplatform;

TEST_CASE("ResolveRestartExecutable handles short, malformed, and exact deleted suffix inputs") {
    CHECK(ResolveRestartExecutable(" (deleted)").empty());
    CHECK(ResolveRestartExecutable("a") == "a");
    CHECK(ResolveRestartExecutable("(deleted)") == "(deleted)");
    CHECK(ResolveRestartExecutable("/tmp/foo(deleted)") == "/tmp/foo(deleted)");
    CHECK(ResolveRestartExecutable("/tmp/foo (DELETED)") == "/tmp/foo (DELETED)");
    CHECK(ResolveRestartExecutable("/tmp/foo (deleted) ") == "/tmp/foo (deleted) ");
}

TEST_CASE("RequestDaemonRestart handles null callbacks cleanly without throwing") {
    const RestartResult r1 = RequestDaemonRestart(nullptr, nullptr, nullptr);
    CHECK_FALSE(r1.ok);
    CHECK_FALSE(r1.detail.empty());

    const RestartResult r2 = RequestDaemonRestart([] { return true; }, nullptr, nullptr);
    CHECK_FALSE(r2.ok);
    CHECK(r2.via_systemd);
    CHECK_FALSE(r2.detail.empty());
}
