#pragma once

// Restart primitives for the Linux daemon (Workstream C).
//
// Provides pure, headless-testable helpers for resolving the on-disk
// executable path after an upgrade, detecting systemd supervision, building
// daemon restart argv, and requesting a daemon restart (preferring systemd
// user unit restart when active, else sending Command::Restart over the
// trigger socket).

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace lwf::linuxplatform {

// EX_TEMPFAIL: exit code used when a systemd-managed daemon restarts itself
// via `Restart=on-failure` (or `Restart=always`) without looking like a crash.
inline constexpr int kSystemdRestartExitCode = 75;

// Strips a trailing kernel " (deleted)" suffix (consistent with
// HasDeletedSuffix) so an upgraded daemon re-execs or restarts into the new
// on-disk binary path. Returns an empty string for empty input.
std::string ResolveRestartExecutable(const std::string& readlink_target);

// Returns true iff the INVOCATION_ID environment variable is set and non-empty
// (standard systemd unit marker).
bool IsSystemdManaged(const char* invocation_id_env);

// Builds the argv vector to re-launch the daemon: {exe_path, "--daemon"}.
// Returns an empty vector if exe_path is empty.
std::vector<std::string> BuildDaemonRestartArgv(const std::string& exe_path);

struct RestartResult {
    bool ok = false;
    bool via_systemd = false;
    std::string detail;
};

// Pure restart orchestration seam:
// - If systemd_unit_active_fn() returns true, invokes systemd_restart_fn() and
//   returns {ok, true, detail}.
// - Otherwise invokes trigger_restart_fn() (expected to send Command::Restart
//   over TriggerSocket) and returns {ok, false, detail} with actionable
//   guidance when no daemon is reachable.
RestartResult RequestDaemonRestart(
    const std::function<bool()>& systemd_unit_active_fn,
    const std::function<std::pair<bool, std::string>()>& systemd_restart_fn,
    const std::function<std::pair<bool, std::string>()>& trigger_restart_fn);

// Live implementation wired to:
// - `systemctl --user is-active --quiet localwisperflow.service`
// - `systemctl --user restart localwisperflow.service`
// - `lwf::cli::trigger::Send(Command::Restart, timeout_ms)`
RestartResult RequestDaemonRestartLive(int timeout_ms = 5000);

}  // namespace lwf::linuxplatform
