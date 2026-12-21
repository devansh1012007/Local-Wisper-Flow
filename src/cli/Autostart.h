#pragma once

// `local-wisper-flow autostart enable|disable|status` (P2-5, FR-04): a
// systemd --user unit that starts the daemon with the graphical session.
// No root anywhere: the unit file lives under ~/.config/systemd/user and
// `systemctl --user` talks to the user's own manager. When systemd is not
// reachable (containers, non-systemd sessions) every command degrades with
// an explicit message instead of pretending - the unit file is still
// written so it activates with the next graphical session.
//
// Exit-code contract (the dispatcher maps Kind to the process exit code:
// Ok -> 0, Error -> 1, NotSupported -> 0 as of the 2026-12-21 review):
// - enable succeeded (started now or not): Ok / exit 0. A failed --now is
//   reported inside the Ok detail ("could not start now - it starts with
//   your next graphical session"): enabling was the user's ask.
// - enabling failed: Error / exit 1, detail prefixed with the failing
//   command.
// - systemctl missing / user manager unreachable: NotSupported - the unit
//   file was written and will activate with the next graphical session;
//   see fixes/FA.md for the dispatcher-side change that maps this to a
//   distinct nonzero exit code.

#include <string>
#include <sys/stat.h>
#include <sys/types.h>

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
// running or degraded). N-4: the runtime dir is trusted only when it passes
// SingleInstance's ownership check (absolute path, a directory, owned by
// the effective user); anything else answers "unreachable" exactly like an
// unset variable. Used by doctor's informational row.
bool SystemdUserReachable();

// N-4 (2026-12-21 review): the trust contract SingleInstance applies to
// $XDG_RUNTIME_DIR (R12-2), factored pure so tests can pin the wrong-owner
// branch with a fabricated stat (a foreign-owned directory needs root to
// chown). `path` must be the exact string whose stat `st` carries: usable
// means an ABSOLUTE path to a DIRECTORY OWNED BY `uid_self`. A failed stat
// is not passed here - callers treat it as unusable directly. Twin of
// lwf::cli::trigger::RuntimeDirUsable (the two cli modules share no header).
bool RuntimeDirUsable(const std::string& path, const struct stat& st, uid_t uid_self);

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

// U10 (2026-12-21 review): tri-state `systemctl --user is-enabled` probe for
// doctor's drift rows (unit present but disabled / enabled but daemon
// dead). Unknown = no unit anywhere, systemctl missing or the probe could
// not run - callers keep their existing wording for that case.
enum class EnabledState { Enabled, Disabled, Unknown };
EnabledState ProbeEnabled(const std::string& systemctl = "systemctl");

// File-level state (no systemd needed): the doctor/status surfaces report
// the unit file's presence even when the manager is unreachable.
bool UnitFileExists();

}  // namespace lwf::cli::autostart
