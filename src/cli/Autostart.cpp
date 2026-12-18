#include "cli/Autostart.h"

#include "core/Log.h"
#include "os/LinuxProcess.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace lwf::cli::autostart {
namespace {

// Writes the unit with restrictive permissions (P1-9 discipline: 0600, umask
// already 077 in the CLI main) into dir, creating parents. False + errno text
// on failure (the command surfaces it verbatim).
bool WriteUnit(const std::string& dir, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return false;
    }
    const std::string path = dir + "/" + kUnitName;
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out << content;
        out.flush();
        if (!out) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    ::chmod(path.c_str(), 0600);
    return true;
}

lwf::process::RunResult RunUserCtl(const std::string& systemctl,
                                   const std::vector<std::string>& args) {
    lwf::process::Command cmd;
    cmd.executable = systemctl;
    cmd.args = args;
    return lwf::process::Run(cmd, /*stdin=*/"", /*timeout_ms=*/15000);
}

}  // namespace

std::string UnitContent(const std::string& abs_exe_path) {
    std::string unit;
    unit += "[Unit]\n";
    unit += "Description=Local Wisper Flow dictation daemon\n";
    unit += "Documentation=https://github.com/devansh1012007/Local-Wisper-Flow\n";
    unit += "\n";
    unit += "[Service]\n";
    unit += "Type=simple\n";
    unit += "ExecStart=" + abs_exe_path + " --daemon\n";
    // Restart policy: a crashed daemon comes back within the user session
    // (FR-15 crash visibility is separate: the marker + one-time notice).
    unit += "Restart=on-failure\n";
    unit += "RestartSec=2\n";
    // Dictation never blocks logout: TERM is the documented shutdown path.
    unit += "TimeoutStopSec=5\n";
    unit += "\n";
    unit += "[Install]\n";
    unit += "WantedBy=default.target\n";
    return unit;
}

std::string UnitDir() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string config_root;
    if (xdg != nullptr && *xdg != '\0') {
        config_root = xdg;
    } else {
        const char* home = std::getenv("HOME");
        config_root = home != nullptr ? home : ".";
        config_root += "/.config";
    }
    return config_root + "/systemd/user";
}

std::string UnitPath() {
    return UnitDir() + "/" + kUnitName;
}

bool SystemdUserReachable() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime == nullptr || *runtime == '\0') {
        return false;
    }
    if (!std::filesystem::exists(std::string(runtime) + "/systemd")) {
        return false;
    }
    // `systemctl --user is-system-running` answers even when degraded; only
    // a launch failure or a non-zero exit with no output means unreachable.
    const lwf::process::RunResult result =
        RunUserCtl("systemctl", {"--user", "is-system-running"});
    return result.launched && result.exit_code == 0;
}

bool UnitFileExists() {
    std::error_code ec;
    return std::filesystem::is_regular_file(UnitPath(), ec) && !ec;
}

bool SystemUnitInstalled() {
    // The .deb installs the user unit into the system user-unit dir (P2-8).
    // /usr/lib/systemd/user is the canonical location on Ubuntu 24.04.
    return std::filesystem::is_regular_file(std::string("/usr/lib/systemd/user/") +
                                            kUnitName) ||
           std::filesystem::is_regular_file(std::string("/etc/systemd/user/") + kUnitName);
}

Result Enable(const std::string& exe_path, const std::string& systemctl) {
    Result result;
    if (SystemUnitInstalled()) {
        // The packaged unit exists system-wide; enabling it is a user-level
        // operation (no file writes, no root).
        if (!lwf::process::Exists(systemctl)) {
            result.kind = Kind::NotSupported;
            result.detail = "the installed unit exists but systemctl was not "
                            "found; it activates on the next systemd login, or "
                            "run: systemctl --user enable --now " +
                            std::string(kUnitName);
            return result;
        }
        const lwf::process::RunResult enable =
            RunUserCtl(systemctl, {"--user", "enable", "--now", kUnitName});
        if (!enable.launched || enable.exit_code != 0) {
            result.detail = "the user systemd manager could not enable the "
                            "installed unit: " +
                            (enable.error.empty() ? enable.output : enable.error);
            return result;
        }
        result.kind = Kind::Ok;
        result.detail = "autostart enabled (installed unit " + std::string(kUnitName) +
                        ", started now)";
        return result;
    }
    std::string exe = exe_path;
    if (exe.empty()) {
        char buffer[4096] = {};
        const ssize_t len = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
        if (len <= 0) {
            result.detail = "could not resolve the daemon executable path";
            return result;
        }
        buffer[len] = '\0';
        exe = buffer;
    }
    if (!WriteUnit(UnitDir(), UnitContent(exe))) {
        result.detail = "could not write the unit file at " + UnitPath();
        return result;
    }
    if (!lwf::process::Exists(systemctl)) {
        result.kind = Kind::NotSupported;
        result.detail = "unit file written to " + UnitPath() +
                        ", but systemctl was not found; it will activate on "
                        "the next systemd login, or run: systemctl --user "
                        "enable --now " +
                        std::string(kUnitName);
        return result;
    }
    const lwf::process::RunResult reload = RunUserCtl(systemctl, {"--user", "daemon-reload"});
    if (!reload.launched) {
        result.kind = Kind::NotSupported;
        result.detail = "unit file written to " + UnitPath() +
                        ", but the user systemd manager is not reachable "
                        "(no session bus); it will activate on the next "
                        "systemd login";
        return result;
    }
    const lwf::process::RunResult enable =
        RunUserCtl(systemctl, {"--user", "enable", "--now", kUnitName});
    if (!enable.launched || enable.exit_code != 0) {
        result.detail = "unit file written, but enabling failed: " +
                        (enable.error.empty() ? enable.output : enable.error);
        return result;
    }
    result.kind = Kind::Ok;
    result.detail = "autostart enabled (unit " + std::string(kUnitName) + ", started now)";
    return result;
}

Result Disable(const std::string& systemctl) {
    Result result;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(UnitPath(), ec) || ec) {
        result.kind = Kind::Ok;
        result.detail = "autostart is not configured";
        return result;
    }
    if (!lwf::process::Exists(systemctl)) {
        result.kind = Kind::NotSupported;
        result.detail = "removed the unit file at " + UnitPath() +
                        "; systemctl was not found, nothing else to do";
        std::filesystem::remove(UnitPath(), ec);
        return result;
    }
    const lwf::process::RunResult disable =
        RunUserCtl(systemctl, {"--user", "disable", "--now", kUnitName});
    if (!disable.launched || disable.exit_code != 0) {
        // Still remove the file so the state is deterministic.
        std::filesystem::remove(UnitPath(), ec);
        result.kind = Kind::NotSupported;
        result.detail = "disabled and removed the unit file; the user "
                        "manager could not be reached, so a running daemon "
                        "may need a manual stop";
        return result;
    }
    std::filesystem::remove(UnitPath(), ec);
    result.kind = Kind::Ok;
    result.detail = "autostart disabled (unit stopped and removed)";
    return result;
}

Result Status(const std::string& systemctl) {
    Result result;
    if (!UnitFileExists()) {
        result.kind = Kind::Ok;
        result.detail = "disabled (no unit file)";
        return result;
    }
    if (!lwf::process::Exists(systemctl)) {
        result.kind = Kind::NotSupported;
        result.detail = "unit file exists at " + UnitPath() +
                        ", but systemctl was not found to query it";
        return result;
    }
    const lwf::process::RunResult is_enabled =
        RunUserCtl(systemctl, {"--user", "is-enabled", kUnitName});
    if (!is_enabled.launched) {
        result.kind = Kind::NotSupported;
        result.detail = "unit file exists at " + UnitPath() +
                        ", but the user systemd manager is not reachable";
        return result;
    }
    result.kind = Kind::Ok;
    if (is_enabled.exit_code == 0) {
        result.detail = "enabled (unit " + std::string(kUnitName) + ")";
    } else {
        result.detail = "unit file exists but not enabled (systemctl said: " +
                        (is_enabled.output.empty() ? "unknown state" : is_enabled.output) + ")";
    }
    return result;
}

}  // namespace lwf::cli::autostart
