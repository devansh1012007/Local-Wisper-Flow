#pragma once

// `local-wisper-flow autostart enable|disable|status` (P2-5, FR-04): a
// systemd --user unit that starts the daemon with the graphical session.
// No root anywhere: the unit file lives under ~/.config/systemd/user and
// `systemctl --user` talks to the user's own manager. When systemd is not
// reachable (containers, non-systemd sessions) every command degrades with
// an explicit message instead of pretending - the unit file is still
// written so it activates with the next graphical session.

#include <string>

namespace lwf::cli::autostart {

inline constexpr const char* kUnitName = "localwisperflow.service";

// The unit body for a daemon executable path (pure - test pins the contract:
// ExecStart is the quoted abs exe + --daemon, After=/PartOf=/WantedBy
// graphical-session.target, the sandboxing directives, no root, a
// per-user Restart policy and the documented stop semantics). Kept in sync
// with packaging/localwisperflow.service.
std::string UnitContent(const std::string& abs_exe_path);

// ~/.config/systemd/user/localwisperflow.service (XDG_CONFIG_HOME-aware;
// falls back to $HOME/.config when unset, "." never leaves the box).
std::string UnitPath();
std::string UnitDir();

enum class Kind { Ok, NotSupported, Error };

struct Result {
    Kind kind = Kind::Error;
    std::string detail;  // human-facing, printed verbatim by the command
};

// True when a user systemd manager is reachable (best effort: the runtime
// socket dir exists AND `systemctl --user` reports a live manager state -
// running or degraded). Used by doctor's informational row and the enable
// fallback message.
bool SystemdUserReachable();

// P2-8/FR-04: the .deb installs a user unit under /usr/lib/systemd/user.
// When it is present, `enable` activates THAT unit (user-level systemctl,
// no file writing) instead of installing a user-level copy - and disable/
// status must account for it too. Public per the cross-cluster contract
// (doctor/status rows call it).
bool SystemUnitInstalled();

// Command implementations. `exe_override`/`systemctl` are the seams tests
// use (a script on PATH via the same LinuxProcess runner the notifier
// uses); production passes the real /proc/self/exe and plain "systemctl".
Result Enable(const std::string& exe_path, const std::string& systemctl = "systemctl");
Result Disable(const std::string& systemctl = "systemctl");
Result Status(const std::string& systemctl = "systemctl");

// Test seam (R14-1/R14-2): the two-argument forms take the "system unit
// installed" fact explicitly - probing /usr/lib/systemd/user is not fakeable
// without root, so the system-unit disable/status flows are pinned through
// this override. Production callers use the one-argument forms above (they
// probe the real packaged-unit paths).
Result Disable(const std::string& systemctl, bool system_unit_installed);
Result Status(const std::string& systemctl, bool system_unit_installed);

// File-level state (no systemd needed): the doctor/status surfaces report
// the unit file's presence even when the manager is unreachable.
bool UnitFileExists();

}  // namespace lwf::cli::autostart
