#include "os/LinuxReloadScope.h"

#include "core/SettingsStore.h"

namespace {

std::string JoinKeys(const std::vector<std::string>& keys) {
    std::string joined;
    for (const std::string& key : keys) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += key;
    }
    return joined;
}

}  // namespace

namespace lwf::linuxplatform {

ReloadScope FormatReloadScope(const std::vector<std::string>& keys,
                              const SettingsStore& store) {
    std::vector<std::string> live;
    std::vector<std::string> restart_only;
    for (const std::string& key : keys) {
        if (store.IsHotApply(key)) {
            live.push_back(key);
        } else {
            restart_only.push_back(key);
        }
    }

    ReloadScope scope;
    scope.live_text = JoinKeys(live);
    scope.restart_only_text = JoinKeys(restart_only);
    scope.restart_only_count = restart_only.size();
    return scope;
}

std::string ReloadScope::InfoLine() const {
    std::string line = "config reloaded (live: ";
    line += live_text.empty() ? std::string("none") : live_text;
    line += ')';
    if (restart_only_count > 0) {
        line += "; ";
        line += std::to_string(restart_only_count);
        line += restart_only_count == 1
                    ? " restart-only key not applied on reload"
                    : " restart-only keys not applied on reload";
        line += " (restart required, or not read on this platform)";
    }
    return line;
}

std::string ReloadScope::DebugLine() const {
    std::string line = "config reload: restart-only keys not applied: ";
    line += restart_only_text.empty() ? std::string("none") : restart_only_text;
    return line;
}

}  // namespace lwf::linuxplatform
