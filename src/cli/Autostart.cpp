#include "cli/Autostart.h"

#include "core/Log.h"
#include "os/LinuxProcess.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace lwf::cli::autostart {
namespace {

// RV-FA N2 (post-fix review): systemctl output can be multi-line; a detail
// string is printed on one line - fold embedded newlines so the Ok/Error
// messages never wrap mid-blob.
std::string OneLine(std::string text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        out.push_back(c == '\n' || c == '\r' ? ';' : c);
    }
    return out;
}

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

// R14-8: quotes an ExecStart argument per systemd's word-splitting rules so
// a path with spaces stays one word: the argument is wrapped in double
// quotes, `"` and `\` are backslash-escaped inside them, and `%` (the
// specifier escape character) is doubled.
std::string QuoteUnitArg(const std::string& arg) {
    std::string quoted = "\"";
    for (const char c : arg) {
        if (c == '"' || c == '\\') {
            quoted += '\\';
        } else if (c == '%') {
            quoted += '%';
        }
        quoted += c;
    }
    quoted += '"';
    return quoted;
}

}  // namespace

std::string UnitContent(const std::string& abs_exe_path) {
    // Kept in sync with packaging/localwisperflow.service (R13-1 ordering,
    // R14-8 quoting, R30-3 sandboxing) - the packaging copy carries the
    // installed path instead of the resolved executable.
    std::string unit;
    unit += "[Unit]\n";
    unit += "Description=Local WisperFlow dictation daemon\n";
    unit += "Documentation=https://github.com/devansh1012007/Local-Wisper-Flow\n";
    unit += "# Order after - and be torn down with - the graphical session:\n";
    unit += "# DISPLAY/WAYLAND_DISPLAY only exist in the user manager once the\n";
    unit += "# session has imported them; autostarting earlier leaves the\n";
    unit += "# daemon headless (hotkey creation fails, injection dead).\n";
    unit += "After=graphical-session.target\n";
    unit += "PartOf=graphical-session.target\n";
    unit += "\n";
    unit += "[Service]\n";
    unit += "Type=simple\n";
    unit += "# Quoted so a path with spaces stays one ExecStart word.\n";
    unit += "ExecStart=" + QuoteUnitArg(abs_exe_path) + " --daemon\n";
    unit += "# The daemon spawns helper binaries (wl-copy, xclip, notify-send)\n";
    unit += "# found through $PATH, so give it the system default PATH rather\n";
    unit += "# than whatever shell exported it.\n";
    unit += "Environment=PATH=/usr/bin:/bin\n";
    unit += "# The daemon and its helpers never need setuid or privilege\n";
    unit += "# elevation.\n";
    unit += "NoNewPrivileges=yes\n";
    unit += "# /usr, /boot, /efi and /etc stay read-only; the daemon's own\n";
    unit += "# state lives under the home directory. No ProtectHome: it\n";
    unit += "# legitimately writes ~/.config and ~/.local/share.\n";
    unit += "ProtectSystem=full\n";
    unit += "# Only the socket families in use: local IPC (X11, Wayland, dbus)\n";
    unit += "# and, at most, IPv4/IPv6.\n";
    unit += "RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6\n";
    unit += "# Deliberately NO private /tmp: the hotkey listener is X11\n";
    unit += "# (XOpenDisplay) and libX11 connects through /tmp/.X11-unix,\n";
    unit += "# which a private /tmp would hide - that would recreate the\n";
    unit += "# headless-hotkey failure in every session.\n";
    unit += "PrivateTmp=no\n";
    unit += "# A crashed daemon comes back within the session (FR-15 crash\n";
    unit += "# visibility is separate: the marker + one-time notice).\n";
    unit += "Restart=on-failure\n";
    unit += "RestartSec=2\n";
    unit += "# Dictation never blocks logout: TERM is the documented stop path.\n";
    unit += "TimeoutStopSec=5\n";
    unit += "\n";
    unit += "[Install]\n";
    unit += "# graphical-session.target instead of default.target so the unit\n";
    unit += "# is pulled in only once a session exists (it needs a display).\n";
    unit += "# `systemctl --user enable` only creates the\n";
    unit += "# graphical-session.target.wants symlink and does not require the\n";
    unit += "# target to exist (verified on systemd 257: exit 0 plus an inert\n";
    unit += "# symlink), so enabling keeps working on systems without it; the\n";
    unit += "# unit then starts whenever a graphical session appears.\n";
    unit += "WantedBy=graphical-session.target\n";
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

// N-4 (2026-12-21 review): mirrors SingleInstance's ResolveLockDir check
// (R12-2) - stat() (not lstat: SingleInstance follows a symlinked runtime
// dir and so does this), directory mode, effective-user owner, absolute
// path. Keep in sync with lwf::cli::trigger::RuntimeDirUsable; the two cli
// modules share no header, so the twin is intentional.
bool RuntimeDirUsable(const std::string& path, const struct stat& st, uid_t uid_self) {
    return !path.empty() && path.front() == '/' && S_ISDIR(st.st_mode) &&
           st.st_uid == uid_self;
}

bool SystemdUserReachable() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime == nullptr || *runtime == '\0') {
        return false;
    }
    const std::string runtime_dir(runtime);
    struct stat st {};
    // N-4 (2026-12-21 review): the manager socket dir below is derived
    // under $XDG_RUNTIME_DIR, which is trusted only after SingleInstance's
    // ownership check (R12-2 - a root run under `sudo -E` must not target a
    // runtime dir the effective user does not own). An untrusted dir is
    // "unreachable", the same contract an unset variable gets; silent by
    // design - this is a bool probe, its callers surface the state
    // themselves.
    // absolute path first, exactly like SingleInstance's ResolveLockDir.
    if (runtime_dir.front() != '/' || ::stat(runtime_dir.c_str(), &st) != 0 ||
        !RuntimeDirUsable(runtime_dir, st, ::geteuid())) {
        return false;
    }
    if (!std::filesystem::exists(runtime_dir + "/systemd")) {
        return false;
    }
    // `systemctl --user is-system-running` prints the manager state. A live
    // manager answers "running" (exit 0) or "degraded" (exit 1) - degraded
    // user managers are common and autostart still works through them, so
    // both count as reachable (R14-4). Anything else with a non-zero exit
    // ("offline" and bus errors, which systemd 257 also answers with exit 1)
    // means unreachable.
    const lwf::process::RunResult result =
        RunUserCtl("systemctl", {"--user", "is-system-running"});
    if (!result.launched) {
        return false;
    }
    std::string state = result.output;
    const auto not_space = [](unsigned char c) { return std::isspace(c) == 0; };
    state.erase(state.begin(),
                std::find_if(state.begin(), state.end(), not_space));
    state.erase(std::find_if(state.rbegin(), state.rend(), not_space).base(),
                state.end());
    return state == "running" || state == "degraded";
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
                            "found; it activates with the next graphical "
                            "session, or run: systemctl --user enable --now " +
                            std::string(kUnitName);
            return result;
        }
        const lwf::process::RunResult enable =
            RunUserCtl(systemctl, {"--user", "enable", "--now", kUnitName});
        if (!enable.launched || enable.exit_code != 0) {
            // U5 (2026-12-21 review): `enable --now` can half-succeed - the
            // enable half creates the symlink while the --now start fails
            // (no systemd user manager in this session). Before declaring
            // failure, re-check the enable state itself so a real enable is
            // reported as one.
            const lwf::process::RunResult state =
                RunUserCtl(systemctl, {"--user", "is-enabled", kUnitName});
            if (state.launched && state.exit_code == 0) {
                result.kind = Kind::Ok;
                result.detail = "autostart enabled; could not start now (" +
                                OneLine(enable.error.empty() ? enable.output
                                                             : enable.error) +
                                ") - it starts with your next graphical session";
                return result;
            }
            result.detail = "enabling failed (systemctl --user enable --now " +
                            std::string(kUnitName) + "): " +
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
                        ", but systemctl was not found; it will activate "
                        "with the next graphical session, or run: "
                        "systemctl --user enable --now " +
                        std::string(kUnitName);
        return result;
    }
    const lwf::process::RunResult reload = RunUserCtl(systemctl, {"--user", "daemon-reload"});
    if (!reload.launched) {
        result.kind = Kind::NotSupported;
        result.detail = "unit file written to " + UnitPath() +
                        ", but the user systemd manager is not reachable "
                        "(no session bus); it will activate with the next "
                        "graphical session";
        return result;
    }
    const lwf::process::RunResult enable =
        RunUserCtl(systemctl, {"--user", "enable", "--now", kUnitName});
    if (!enable.launched || enable.exit_code != 0) {
        // U5 (2026-12-21 review): same half-success disambiguation as the
        // installed-unit branch above - the observed failure mode was
        // "Created symlink ..." (enable SUCCEEDING) mixed with "--now
        // cannot be used when systemd is not running" under a single
        // "enabling failed" prefix, while `autostart status` said enabled.
        const lwf::process::RunResult state =
            RunUserCtl(systemctl, {"--user", "is-enabled", kUnitName});
        if (state.launched && state.exit_code == 0) {
            result.kind = Kind::Ok;
            result.detail = "autostart enabled; could not start now (" +
                            (enable.error.empty() ? enable.output : enable.error) +
                            ") - it starts with your next graphical session";
            return result;
        }
        result.detail = "unit file written, but enabling failed (systemctl --user "
                        "enable --now " +
                        std::string(kUnitName) + "): " +
                        (enable.error.empty() ? enable.output : enable.error);
        return result;
    }
    result.kind = Kind::Ok;
    result.detail = "autostart enabled (unit " + std::string(kUnitName) + ", started now)";
    return result;
}

Result Disable(const std::string& systemctl, bool system_unit_installed) {
    Result result;
    std::error_code ec;
    const bool user_unit = std::filesystem::is_regular_file(UnitPath(), ec) && !ec;
    ec.clear();
    if (!user_unit && !system_unit_installed) {
        result.kind = Kind::Ok;
        result.detail = "autostart is not configured";
        return result;
    }
    // R14-1: on .deb installs the enabled unit is the packaged one under
    // /usr/lib/systemd/user - there is no user-level file to remove, but the
    // user-level enable link still has to go. One disable command covers
    // both (the units share the name); only the user-owned file is deleted.
    if (!lwf::process::Exists(systemctl)) {
        if (!user_unit) {
            result.kind = Kind::NotSupported;
            result.detail = "the installed unit exists but systemctl was not "
                            "found; run: systemctl --user disable --now " +
                            std::string(kUnitName);
            return result;
        }
        result.kind = Kind::NotSupported;
        result.detail = "removed the unit file at " + UnitPath() +
                        "; systemctl was not found, nothing else to do";
        std::filesystem::remove(UnitPath(), ec);
        return result;
    }
    const lwf::process::RunResult disable =
        RunUserCtl(systemctl, {"--user", "disable", "--now", kUnitName});
    if (!disable.launched || disable.exit_code != 0) {
        if (!user_unit) {
            result.kind = Kind::NotSupported;
            result.detail = "the user systemd manager could not disable the "
                            "installed unit: " +
                            (disable.error.empty() ? disable.output : disable.error);
            return result;
        }
        // Still remove the file so the state is deterministic.
        std::filesystem::remove(UnitPath(), ec);
        result.kind = Kind::NotSupported;
        result.detail = "disabled and removed the unit file; the user "
                        "manager could not be reached, so a running daemon "
                        "may need a manual stop";
        return result;
    }
    if (user_unit) {
        std::filesystem::remove(UnitPath(), ec);
        result.kind = Kind::Ok;
        result.detail =
            system_unit_installed
                ? "autostart disabled (unit stopped, user unit file removed; "
                  "the installed unit file stays but is disabled)"
                : "autostart disabled (unit stopped and removed)";
        return result;
    }
    result.kind = Kind::Ok;
    result.detail = "autostart disabled (installed unit " + std::string(kUnitName) +
                    " stopped and disabled)";
    return result;
}

Result Disable(const std::string& systemctl) {
    // Production entry point; the two-argument form is the test seam.
    return Disable(systemctl, SystemUnitInstalled());
}

Result Status(const std::string& systemctl, bool system_unit_installed) {
    Result result;
    if (!UnitFileExists()) {
        if (!system_unit_installed) {
            result.kind = Kind::Ok;
            result.detail = "disabled (no unit file)";
            return result;
        }
        // R14-2: only the packaged unit exists (a .deb install); the enabled
        // state lives in the user manager, so ask it.
        if (!lwf::process::Exists(systemctl)) {
            result.kind = Kind::NotSupported;
            result.detail = "the installed unit exists but systemctl was not "
                            "found to query it; run: systemctl --user "
                            "is-enabled " +
                            std::string(kUnitName);
            return result;
        }
        const lwf::process::RunResult is_enabled =
            RunUserCtl(systemctl, {"--user", "is-enabled", kUnitName});
        if (!is_enabled.launched) {
            result.kind = Kind::NotSupported;
            result.detail = "the installed unit exists but the user systemd "
                            "manager is not reachable";
            return result;
        }
        result.kind = Kind::Ok;
        if (is_enabled.exit_code == 0) {
            result.detail = "enabled (installed unit " + std::string(kUnitName) + ")";
        } else {
            result.detail = "installed unit present but not enabled (systemctl said: " +
                            (is_enabled.output.empty() ? "unknown state" : is_enabled.output) +
                            ")";
        }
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

Result Status(const std::string& systemctl) {
    // Production entry point; the two-argument form is the test seam.
    return Status(systemctl, SystemUnitInstalled());
}

EnabledState ProbeEnabled(const std::string& systemctl) {
    // U10 (2026-12-21 review): the tri-state behind doctor's drift rows -
    // `systemctl --user is-enabled`, the same probe `autostart status` runs.
    // No unit anywhere is Unknown (the caller already knows the
    // "not configured" fact from UnitFileExists/SystemUnitInstalled and
    // reports that instead).
    if (!UnitFileExists() && !SystemUnitInstalled()) {
        return EnabledState::Unknown;
    }
    if (!lwf::process::Exists(systemctl)) {
        return EnabledState::Unknown;
    }
    const lwf::process::RunResult is_enabled =
        RunUserCtl(systemctl, {"--user", "is-enabled", kUnitName});
    if (!is_enabled.launched) {
        return EnabledState::Unknown;
    }
    return is_enabled.exit_code == 0 ? EnabledState::Enabled : EnabledState::Disabled;
}

}  // namespace lwf::cli::autostart
