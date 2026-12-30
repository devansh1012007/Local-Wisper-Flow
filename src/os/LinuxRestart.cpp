#include "os/LinuxRestart.h"

#include "cli/Autostart.h"
#include "cli/TriggerSocket.h"
#include "os/LinuxDaemonUpgrade.h"
#include "os/LinuxProcess.h"

#include <string>

namespace lwf::linuxplatform {
namespace {

constexpr const char* kDeletedSuffix = " (deleted)";
constexpr std::size_t kDeletedSuffixLen = 10;

std::string TrimTrailingWhitespace(std::string s) {
    while (!s.empty() &&
           (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    return s;
}

}  // namespace

std::string ResolveRestartExecutable(const std::string& readlink_target) {
    if (readlink_target.empty()) {
        return std::string();
    }
    if (HasDeletedSuffix(readlink_target)) {
        return readlink_target.substr(0, readlink_target.size() - kDeletedSuffixLen);
    }
    return readlink_target;
}

bool IsSystemdManaged(const char* invocation_id_env) {
    return invocation_id_env != nullptr && invocation_id_env[0] != '\0';
}

std::vector<std::string> BuildDaemonRestartArgv(const std::string& exe_path) {
    if (exe_path.empty()) {
        return {};
    }
    return {exe_path, "--daemon"};
}

RestartResult RequestDaemonRestart(
    const std::function<bool()>& systemd_unit_active_fn,
    const std::function<std::pair<bool, std::string>()>& systemd_restart_fn,
    const std::function<std::pair<bool, std::string>()>& trigger_restart_fn) {
    RestartResult result;
    const bool unit_active = systemd_unit_active_fn && systemd_unit_active_fn();
    if (unit_active) {
        result.via_systemd = true;
        if (!systemd_restart_fn) {
            result.ok = false;
            result.detail = std::string("failed to restart systemd service ") +
                            lwf::cli::autostart::kUnitName + ": no restart handler configured";
            return result;
        }
        auto [ok, detail] = systemd_restart_fn();
        result.ok = ok;
        if (!detail.empty()) {
            result.detail = std::move(detail);
        } else if (ok) {
            result.detail = std::string("restarted systemd service ") +
                            lwf::cli::autostart::kUnitName;
        } else {
            result.detail = std::string("failed to restart systemd service ") +
                            lwf::cli::autostart::kUnitName;
        }
        return result;
    }

    result.via_systemd = false;
    if (!trigger_restart_fn) {
        result.ok = false;
        result.detail = "no running daemon found - start it with `local-wisper-flow --daemon` "
                        "or enable the user service with `local-wisper-flow autostart enable`";
        return result;
    }
    auto [ok, detail] = trigger_restart_fn();
    result.ok = ok;
    if (ok) {
        result.detail = detail.empty() ? "restart queued via trigger socket" : std::move(detail);
    } else if (detail.empty()) {
        result.detail = "no running daemon found - start it with `local-wisper-flow --daemon` "
                        "or enable the user service with `local-wisper-flow autostart enable`";
    } else {
        result.detail = detail + " - if no daemon is running, start it with "
                        "`local-wisper-flow --daemon` or `local-wisper-flow autostart enable`";
    }
    return result;
}

RestartResult RequestDaemonRestartLive(int timeout_ms) {
    const std::string unit = lwf::cli::autostart::kUnitName;
    const auto unit_active = [&unit, timeout_ms]() -> bool {
        const lwf::process::Command cmd{
            "systemctl", {"--user", "is-active", "--quiet", unit}};
        const auto res = lwf::process::Run(cmd, timeout_ms);
        return res.launched && !res.timed_out && res.exit_code == 0;
    };
    const auto systemd_restart = [&unit, timeout_ms]() -> std::pair<bool, std::string> {
        const lwf::process::Command cmd{"systemctl", {"--user", "restart", unit}};
        const auto res = lwf::process::Run(cmd, timeout_ms);
        if (res.launched && !res.timed_out && res.exit_code == 0) {
            return {true, "restarted systemd service " + unit};
        }
        std::string reason;
        if (!res.launched) {
            reason = res.error.empty() ? "failed to launch systemctl" : res.error;
        } else if (res.timed_out) {
            reason = "systemctl restart timed out";
        } else {
            reason = TrimTrailingWhitespace(res.output);
            if (reason.empty()) {
                reason = "exit code " + std::to_string(res.exit_code);
            }
        }
        return {false, "failed to restart systemd service " + unit + ": " + reason};
    };
    const auto trigger_restart = [timeout_ms]() -> std::pair<bool, std::string> {
        const auto res = lwf::cli::trigger::Send(lwf::cli::trigger::Command::Restart, timeout_ms);
        return {res.ok, res.response};
    };
    return RequestDaemonRestart(unit_active, systemd_restart, trigger_restart);
}

}  // namespace lwf::linuxplatform
