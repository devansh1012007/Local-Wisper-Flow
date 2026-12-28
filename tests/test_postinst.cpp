#include <doctest/doctest.h>

#include "cli/Autostart.h"
#include "os/LinuxProcess.h"
#include "os/SingleInstance.h"
#include "test_env.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

// Issue #78, restart half: packaging/debian/postinst must ask the user
// manager of every user that runs a daemon to try-restart the unit on
// upgrade - and never fail the install. dpkg needs root, so the script is
// exercised here through its test seams (LWF_POSTINST_*): a fake /run/user
// tree, a fake systemctl on PATH that records its argv, and `sh`. PATH holds
// ONLY the fake bin dir, so the script gets pinned to shell builtins plus
// systemctl - any other external command fails the test loudly.

namespace {

using lwf::process::Command;
using lwf::process::RunResult;

const std::string kScript = std::string(LWF_SOURCE_DIR) + "/packaging/debian/postinst";
// Everything before the uid: pinned field by field, so a dropped or reordered
// option (e.g. --no-block, which keeps the install from waiting for the
// restart job) fails every expectation built on it.
const std::string kTryRestartPrefix = "--user --no-ask-password --no-block --machine=";

std::string ReadFile(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
    REQUIRE(out.good());
}

// Scoped environment override (restored in the destructor), following the
// EnvOverride pattern in tests/test_singleinstance.cpp.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name);
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name, value.c_str());
    }
    ~ScopedEnv() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

std::atomic<int> g_harness_serial{0};

class Harness {
public:
    Harness()
        : base_(std::filesystem::temp_directory_path() /
                ("lwf-" + lwf_test::PidToken() + "-postinst-" +
                 std::to_string(g_harness_serial.fetch_add(1) + 1))) {
        std::error_code ec;
        std::filesystem::remove_all(base_, ec);
        std::filesystem::create_directories(RunUser(), ec);
        std::filesystem::create_directories(Bin(), ec);
        WriteFile((Bin() / "systemctl").string(), FakeSystemctl());
        REQUIRE(::chmod((Bin() / "systemctl").c_str(), 0755) == 0);
    }
    ~Harness() {
        std::error_code ec;
        std::filesystem::remove_all(base_, ec);
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;

    std::filesystem::path RunUser() const { return base_ / "run" / "user"; }
    std::filesystem::path Bin() const { return base_ / "bin"; }
    std::string LogPath() const { return (base_ / "systemctl.log").string(); }

    // The exact path the daemon locks, resolved by the production code
    // (SingleInstance::LockFilePath with this user's runtime dir) and then
    // created: the postinst's hard-coded lock name can never drift from the
    // daemon's real lock file without failing here.
    void AddDaemonLock(const std::string& uid) const {
        const std::filesystem::path runtime = RunUser() / uid;
        std::filesystem::create_directories(runtime);
        std::string lock_path;
        {
            ScopedEnv runtime_dir("XDG_RUNTIME_DIR", runtime.string());
            lock_path = SingleInstance::LockFilePath("localwisperflow-daemon");
        }
        REQUIRE(std::filesystem::path(lock_path).parent_path() == runtime);
        WriteFile(lock_path, "4242\n");
    }

    // A running login session's runtime dir: the user manager's private
    // listening socket AND the session bus, both real AF_UNIX sockets as in
    // production (the postinst tests for the socket file type).
    void AddRunningManager(const std::string& uid) const {
        AddManagerSocket(uid);
        AddSessionBus(uid);
    }

    // $XDG_RUNTIME_DIR/systemd/private - the user manager's own socket.
    void AddManagerSocket(const std::string& uid) const {
        const std::filesystem::path socket_dir = RunUser() / uid / "systemd";
        std::filesystem::create_directories(socket_dir);
        BindUnixSocket((socket_dir / "private").string());
    }

    // $XDG_RUNTIME_DIR/bus - the session bus the --machine transport goes
    // through (systemd-stdio-bridge -punix:path=${XDG_RUNTIME_DIR}/bus).
    void AddSessionBus(const std::string& uid) const {
        std::filesystem::create_directories(RunUser() / uid);
        BindUnixSocket((RunUser() / uid / "bus").string());
    }

    // `postinst configure <old-version>` - the upgrade call.
    RunResult RunUpgrade(const std::vector<std::string>& extra_env = {}) const {
        return Run({"configure", "0.9.9"}, extra_env);
    }

    RunResult Run(const std::vector<std::string>& script_args,
                  const std::vector<std::string>& extra_env = {}) const {
        Command command;
        command.executable = "env";
        // Environment assignments first: everything after the program name
        // would become a positional parameter of the script instead.
        command.args = {"LWF_POSTINST_RUNUSER_DIR=" + RunUser().string(),
                        "PATH=" + Bin().string(),
                        "LWF_TEST_SYSTEMCTL_LOG=" + LogPath(),
                        // The other seams and the debug switches are pinned
                        // to values that cannot change what a case proves,
                        // even when the developer's or CI's environment
                        // carries them (DPKG_DEBUG=1, a stray
                        // LWF_POSTINST_UNIT). `env` applies its assignments
                        // in order, so extra_env below still overrides them.
                        // The systemctl seam is pinned to the BARE name: the
                        // script then resolves systemctl through PATH - here
                        // the harness PATH, which holds only the fake. (Left
                        // empty, the script would apply its production
                        // default, the absolute /usr/bin/systemctl.)
                        "LWF_POSTINST_SYSTEMCTL=systemctl",
                        "LWF_POSTINST_UNIT=",
                        "LWF_POSTINST_DEBUG=",
                        // dpkg exports DPKG_MAINTSCRIPT_DEBUG on every run
                        // ("0" unless maintainer-script debugging was asked
                        // for); the harness keeps dpkg's default.
                        "DPKG_MAINTSCRIPT_DEBUG=0",
                        "DPKG_DEBUG=",
        };
        command.args.insert(command.args.end(), extra_env.begin(), extra_env.end());
        command.args.push_back("/bin/sh");
        command.args.push_back(kScript);
        command.args.insert(command.args.end(), script_args.begin(), script_args.end());
        return lwf::process::Run(command, "", 15000);
    }

    // Every systemctl invocation, one "$*" line each; empty when none ran.
    std::string Invocations() const { return ReadFile(LogPath()); }

    static std::string ExpectedTryRestart(const std::string& uid, const std::string& unit) {
        return kTryRestartPrefix + uid + "@.host try-restart " + unit + "\n";
    }

private:
    // Leaves a socket inode at path: a bound AF_UNIX socket survives the
    // descriptor being closed, which is exactly what `-S` tests for.
    static void BindUnixSocket(const std::string& path) {
        REQUIRE(path.size() < sizeof(sockaddr_un::sun_path));
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        REQUIRE(fd >= 0);
        sockaddr_un address {};
        address.sun_family = AF_UNIX;
        std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
        const int bound = ::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
        const int saved_errno = errno;
        ::close(fd);
        if (bound != 0) {
            FAIL("bind(" << path << ") failed: " << std::strerror(saved_errno));
        }
    }

    static std::string FakeSystemctl() {
        return "#!/bin/sh\n"
               "# Fake systemctl for tests/test_postinst.cpp: records $* and exits as asked.\n"
               "printf '%s\\n' \"$*\" >> \"${LWF_TEST_SYSTEMCTL_LOG:?}\"\n"
               "echo 'fake systemctl wrote to stdout'\n"
               "echo 'fake systemctl wrote to stderr' 1>&2\n"
               "exit \"${LWF_TEST_SYSTEMCTL_EXIT:-0}\"\n";
    }

    std::filesystem::path base_;
};

}  // namespace

TEST_CASE("postinst upgrade asks the user manager of each daemon-running user to try-restart") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");

    SUBCASE("exactly one try-restart, for the right uid and the autostart unit") {
        const RunResult result = h.RunUpgrade();
        REQUIRE(result.launched);
        CHECK_FALSE(result.timed_out);
        CHECK(result.exit_code == 0);
        CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", lwf::cli::autostart::kUnitName));
    }

    SUBCASE("several users get one call each, in /run/user order") {
        h.AddDaemonLock("1001");
        h.AddRunningManager("1001");
        h.AddDaemonLock("1234");
        h.AddRunningManager("1234");
        const RunResult result = h.RunUpgrade();
        REQUIRE(result.exit_code == 0);
        CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", "localwisperflow.service") +
                                    Harness::ExpectedTryRestart("1001", "localwisperflow.service") +
                                    Harness::ExpectedTryRestart("1234", "localwisperflow.service"));
    }
}

TEST_CASE("postinst fresh install restarts nothing") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");
    // deb-postinst(5): `postinst configure` with no old version.
    const RunResult result = h.Run({"configure"});
    REQUIRE(result.launched);
    CHECK(result.exit_code == 0);
    CHECK(h.Invocations().empty());
    CHECK_FALSE(std::filesystem::exists(h.LogPath()));
}

TEST_CASE("postinst skips users without a daemon lock or without a running user manager") {
    Harness h;
    // A user that only has a user manager (no daemon) ...
    h.AddRunningManager("1001");
    // ... and a user whose lock file is there but whose manager is not
    // running (a stale runtime dir, or a crashed daemon).
    h.AddDaemonLock("1002");
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", "localwisperflow.service"));
}

// A running manager is recognised by its listening SOCKET. A plain file at
// the same path is not a manager and must not trigger a call; the same goes
// for the session bus socket.
TEST_CASE("postinst does not mistake a plain file for the user manager socket") {
    Harness h;
    h.AddDaemonLock("1000");
    std::filesystem::create_directories(h.RunUser() / "1000" / "systemd");
    WriteFile((h.RunUser() / "1000" / "systemd" / "private").string(), "not a socket\n");
    h.AddSessionBus("1000");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations().empty());
}

TEST_CASE("postinst does not mistake a plain file for the session bus socket") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddManagerSocket("1000");
    WriteFile((h.RunUser() / "1000" / "bus").string(), "not a socket\n");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations().empty());
}

// The --machine=<uid>@.host transport goes through the session bus
// (systemd-stdio-bridge -punix:path=${XDG_RUNTIME_DIR}/bus). A runtime dir
// without that socket - a host without dbus-user-session - cannot be
// reached, so the call is skipped instead of made in vain.
TEST_CASE("postinst skips a user without a session bus socket") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddManagerSocket("1000");
    // A user that has both is still restarted.
    h.AddDaemonLock("1001");
    h.AddRunningManager("1001");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("1001", "localwisperflow.service"));
}

TEST_CASE("postinst never passes a non-uid directory name to systemctl") {
    Harness h;
    // A name, a digit run with a letter, 11 digits (above the 32-bit range
    // by length), (uid_t)-1 (UID_INVALID), a value above the 32-bit
    // maximum and scientific notation: none is a uid the script may use.
    for (const char* name : {"nobody", "12x", "12345678901", "4294967295", "9999999999", "1e3"}) {
        h.AddDaemonLock(name);
        h.AddRunningManager(name);
    }
    h.AddDaemonLock("7");
    h.AddRunningManager("7");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("7", "localwisperflow.service"));
    // And quietly: the digit pattern rejects such names before the shell's
    // integer test could see them (it would print "Illegal number: nobody"
    // during the install - harmless, but noise the postinst must not make).
    CHECK(result.output.empty());
}

// uid_t is uint32_t: valid uids run up to 4294967294, so a ten-digit
// /run/user entry is a real user (large deployments allocate that high) and
// must be restarted like any other - the filter must not stop at nine
// digits.
TEST_CASE("postinst accepts ten-digit uids up to the 32-bit maximum") {
    Harness h;
    h.AddDaemonLock("1000000000");
    h.AddRunningManager("1000000000");
    h.AddDaemonLock("4294967294");
    h.AddRunningManager("4294967294");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000000000", "localwisperflow.service") +
                                Harness::ExpectedTryRestart("4294967294", "localwisperflow.service"));
}

TEST_CASE("postinst exits 0 even when systemctl fails") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");
    const RunResult result = h.RunUpgrade({"LWF_TEST_SYSTEMCTL_EXIT=1"});
    REQUIRE(result.launched);
    CHECK_FALSE(result.timed_out);
    // The attempt was made (and recorded) ...
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", "localwisperflow.service"));
    // ... and the package install still succeeds.
    CHECK(result.exit_code == 0);
}

TEST_CASE("postinst discards systemctl output unless debugging is requested") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");

    SUBCASE("default: silent") {
        const RunResult result = h.RunUpgrade();
        REQUIRE(result.exit_code == 0);
        CHECK(result.output.empty());
    }
    SUBCASE("LWF_POSTINST_DEBUG=1: output kept") {
        const RunResult result = h.RunUpgrade({"LWF_POSTINST_DEBUG=1"});
        REQUIRE(result.exit_code == 0);
        CHECK(result.output.find("fake systemctl wrote to stdout") != std::string::npos);
        CHECK(result.output.find("fake systemctl wrote to stderr") != std::string::npos);
    }
}

// dpkg exports DPKG_MAINTSCRIPT_DEBUG to every maintainer script, "1" only
// when maintainer-script debugging was requested (dpkg(1): `--debug=2`,
// i.e. DPKG_DEBUG=2) and "0" otherwise (since dpkg 1.18.4). The "0" is the
// normal install and must stay silent; the "1" is honoured like the test
// seam, and the seam still wins over it.
TEST_CASE("postinst keeps systemctl output only when dpkg reports maintainer-script debugging") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");

    SUBCASE("DPKG_MAINTSCRIPT_DEBUG=1 (dpkg --debug=2): output kept") {
        const RunResult result = h.RunUpgrade({"DPKG_MAINTSCRIPT_DEBUG=1"});
        REQUIRE(result.exit_code == 0);
        CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", lwf::cli::autostart::kUnitName));
        CHECK(result.output.find("fake systemctl wrote to stdout") != std::string::npos);
        CHECK(result.output.find("fake systemctl wrote to stderr") != std::string::npos);
    }

    SUBCASE("DPKG_MAINTSCRIPT_DEBUG=0 (every normal install): silent") {
        const RunResult result = h.RunUpgrade({"DPKG_MAINTSCRIPT_DEBUG=0"});
        REQUIRE(result.exit_code == 0);
        CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", lwf::cli::autostart::kUnitName));
        CHECK(result.output.empty());
    }

    SUBCASE("LWF_POSTINST_DEBUG=1 wins over DPKG_MAINTSCRIPT_DEBUG=0") {
        const RunResult result = h.RunUpgrade({"LWF_POSTINST_DEBUG=1", "DPKG_MAINTSCRIPT_DEBUG=0"});
        REQUIRE(result.exit_code == 0);
        CHECK(result.output.find("fake systemctl wrote to stdout") != std::string::npos);
    }
}

// DPKG_DEBUG is dpkg's own octal debug mask (dpkg(1), since 1.21.10; its
// flag 2 is the maintainer-script one), not an on/off switch: a zero mask
// is no debug request, and a non-zero mask is honoured for this script's
// output too.
TEST_CASE("postinst treats DPKG_DEBUG as a debug mask, not an on/off switch") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");

    SUBCASE("DPKG_DEBUG=0: silent") {
        const RunResult result = h.RunUpgrade({"DPKG_DEBUG=0"});
        REQUIRE(result.exit_code == 0);
        CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", "localwisperflow.service"));
        CHECK(result.output.empty());
    }

    SUBCASE("DPKG_DEBUG=2: output kept") {
        const RunResult result = h.RunUpgrade({"DPKG_DEBUG=2"});
        REQUIRE(result.exit_code == 0);
        CHECK(result.output.find("fake systemctl wrote to stdout") != std::string::npos);
        CHECK(result.output.find("fake systemctl wrote to stderr") != std::string::npos);
    }
}

TEST_CASE("postinst honours the systemctl and unit test seams") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");
    // A second fake under another name, reached through the absolute-path
    // seam: proves the script runs $LWF_POSTINST_SYSTEMCTL, not a hard-coded
    // "systemctl" lookup.
    const std::string alternate = (h.Bin() / "systemctl-alias").string();
    WriteFile(alternate, ReadFile((h.Bin() / "systemctl").string()));
    REQUIRE(::chmod(alternate.c_str(), 0755) == 0);
    std::filesystem::remove(h.Bin() / "systemctl");

    const RunResult result =
        h.RunUpgrade({"LWF_POSTINST_SYSTEMCTL=" + alternate, "LWF_POSTINST_UNIT=other.service"});
    REQUIRE(result.exit_code == 0);
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", "other.service"));
}

// The harness pins every seam and debug switch, so values inherited from
// the environment it runs in (a developer shell with DPKG_DEBUG=1, a CI
// job that exports LWF_POSTINST_UNIT) cannot alter a case's outcome.
TEST_CASE("postinst harness is immune to inherited seams and debug switches") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");
    ScopedEnv debug("LWF_POSTINST_DEBUG", "1");
    ScopedEnv dpkg_debug("DPKG_DEBUG", "1");
    ScopedEnv dpkg_maintscript_debug("DPKG_MAINTSCRIPT_DEBUG", "1");
    ScopedEnv systemctl_seam("LWF_POSTINST_SYSTEMCTL", "/nonexistent/systemctl");
    ScopedEnv unit_seam("LWF_POSTINST_UNIT", "other.service");

    const RunResult result = h.RunUpgrade();
    REQUIRE(result.launched);
    REQUIRE(result.exit_code == 0);
    // The pinned values applied (bare-name systemctl seam -> the fake on the
    // harness PATH, default unit, all three debug switches off) and the
    // output was discarded.
    CHECK(h.Invocations() == Harness::ExpectedTryRestart("1000", "localwisperflow.service"));
    CHECK(result.output.empty());
}

TEST_CASE("postinst abort actions restart nothing") {
    Harness h;
    h.AddDaemonLock("1000");
    h.AddRunningManager("1000");
    for (const char* action : {"abort-upgrade", "abort-remove", "abort-deconfigure"}) {
        CAPTURE(action);
        const RunResult result = h.Run({action, "1.0"});
        REQUIRE(result.launched);
        CHECK(result.exit_code == 0);
    }
    CHECK(h.Invocations().empty());
}

TEST_CASE("postinst tolerates a missing /run/user") {
    Harness h;
    std::filesystem::remove_all(h.RunUser());
    const RunResult result = h.RunUpgrade();
    REQUIRE(result.launched);
    CHECK(result.exit_code == 0);
    CHECK(h.Invocations().empty());
}

// The script's default unit is the one the application itself enables.
TEST_CASE("postinst default unit is the autostart unit") {
    const std::string script = ReadFile(kScript);
    REQUIRE_FALSE(script.empty());
    CHECK(script.find(std::string("unit=\"${LWF_POSTINST_UNIT:-") + lwf::cli::autostart::kUnitName +
                     "}\"") != std::string::npos);
    CHECK(script.find("runuser_dir=\"${LWF_POSTINST_RUNUSER_DIR:-/run/user}\"") != std::string::npos);
}

// Without the seam the script must not depend on PATH for a root-level
// call: it prefers the absolute path the systemd package installs
// (dpkg -L systemd: /usr/bin/systemctl) and only falls back to a PATH
// lookup when that file is not executable. The harness cannot run this
// branch behaviourally on every host (where /usr/bin/systemctl exists the
// real one would be called), so the resolution order is pinned textually,
// like the defaults above; the PATH fallback itself is what every other
// case exercises through the bare-name seam.
TEST_CASE("postinst prefers the absolute systemctl path over PATH when the seam is unset") {
    const std::string script = ReadFile(kScript);
    REQUIRE_FALSE(script.empty());
    const std::size_t seam = script.find("if [ -n \"${LWF_POSTINST_SYSTEMCTL:-}\" ]; then");
    const std::size_t absolute = script.find("elif [ -x /usr/bin/systemctl ]; then");
    const std::size_t lookup = script.find("command -v systemctl");
    REQUIRE(seam != std::string::npos);
    REQUIRE(absolute != std::string::npos);
    REQUIRE(lookup != std::string::npos);
    // Seam first, then the absolute default, then the PATH lookup.
    CHECK(seam < absolute);
    CHECK(absolute < lookup);
    CHECK(script.find("systemctl=/usr/bin/systemctl") != std::string::npos);
}
