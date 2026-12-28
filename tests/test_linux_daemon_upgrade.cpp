#include <doctest/doctest.h>

#include "cli/Autostart.h"
#include "os/LinuxDaemonUpgrade.h"

#include <string>

using lwf::linuxplatform::ExecutableReplacedOnDisk;
using lwf::linuxplatform::HasDeletedSuffix;
using lwf::linuxplatform::UpgradeRestartNotice;

// Issue #78: after a package upgrade the running daemon still maps the OLD
// binary; /proc/self/exe then carries the kernel's " (deleted)" marker.
// The predicate is pure so the exact-marker contract is pinned here without
// needing a process whose executable really was replaced.

TEST_CASE("deleted suffix is matched only as the exact kernel marker") {
    const std::string exe = "/usr/lib/local-wisper-flow/local-wisper-flow";
    CHECK(HasDeletedSuffix(exe + " (deleted)"));

    SUBCASE("an untouched executable does not match") {
        CHECK_FALSE(HasDeletedSuffix(exe));
    }
    SUBCASE("an empty readlink result does not match") {
        CHECK_FALSE(HasDeletedSuffix(""));
    }
    SUBCASE("the marker alone still ends with the marker") {
        CHECK(HasDeletedSuffix(" (deleted)"));
    }
    SUBCASE("near misses do not match") {
        CHECK_FALSE(HasDeletedSuffix(exe + " (Deleted)"));
        CHECK_FALSE(HasDeletedSuffix(exe + " (deleted) "));
        CHECK_FALSE(HasDeletedSuffix(exe + " (deleted"));
        CHECK_FALSE(HasDeletedSuffix(exe + " deleted)"));
        CHECK_FALSE(HasDeletedSuffix(exe + "(deleted)"));
        CHECK_FALSE(HasDeletedSuffix(exe + " (deleted),"));
        CHECK_FALSE(HasDeletedSuffix(exe + " (delete)"));
    }
    SUBCASE("a path that merely contains the words does not match") {
        CHECK_FALSE(HasDeletedSuffix("/opt/(deleted)/local-wisper-flow"));
    }
}

// The real /proc probe in the test process: the test binary is not replaced
// while it runs, so the probe must report false. This pins the readlink
// plumbing (no false positive on a healthy executable); a true result needs
// an actually unlinked executable and is covered by the daemon notice path
// on a real upgrade.
TEST_CASE("a running executable that was not replaced is reported as intact") {
    CHECK_FALSE(ExecutableReplacedOnDisk());
}

// The hint the daemon logs must name the real restart command and the unit
// the application itself installs (kUnitName), so it can never drift from
// packaging/localwisperflow.service. The command is scoped to unit-managed
// daemons: for one started by hand it would only start the unit, whose
// process exits on the lock conflict while the old daemon keeps running -
// so that case gets its own instruction.
TEST_CASE("upgrade restart notice names the systemctl verb and the autostart unit") {
    const std::string notice = UpgradeRestartNotice();
    CHECK_FALSE(notice.empty());
    CHECK(notice.find(std::string("under systemd: systemctl --user restart ") +
                      lwf::cli::autostart::kUnitName) != std::string::npos);
    CHECK(notice.find("started by hand") != std::string::npos);
    CHECK(notice.find("package upgrade") != std::string::npos);
    // One line only: no newlines inside the log message.
    CHECK(notice.find('\n') == std::string::npos);
}
