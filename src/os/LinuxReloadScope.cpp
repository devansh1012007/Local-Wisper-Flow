#include "os/LinuxReloadScope.h"

namespace lwf::linuxplatform {

std::string FormatReloadScope(
    const std::vector<std::string>& keys,
    const std::function<bool(const std::string&)>& is_hot_apply) {
    std::string live;
    std::string restart_only;
    for (const std::string& key : keys) {
        std::string& segment = is_hot_apply(key) ? live : restart_only;
        if (!segment.empty()) {
            segment += ", ";
        }
        segment += key;
    }

    std::string line = "config reloaded (live: ";
    line += live.empty() ? std::string("none") : live;
    line += ')';
    if (!restart_only.empty()) {
        line += "; restart-only keys NOT applied: ";
        line += restart_only;
    }
    return line;
}

}  // namespace lwf::linuxplatform
