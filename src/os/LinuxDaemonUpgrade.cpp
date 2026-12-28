#include "os/LinuxDaemonUpgrade.h"

#include <unistd.h>

#include <array>
#include <cstddef>
#include <string>

namespace lwf::linuxplatform {

namespace {

// fs/d_path.c appends exactly this text to a path whose dentry was
// unlinked; anything else ("(deleted)" without the space, other casing) is
// an ordinary file name and must not match.
constexpr char kDeletedSuffix[] = " (deleted)";
constexpr std::size_t kDeletedSuffixLength = sizeof(kDeletedSuffix) - 1;

// PATH_MAX-sized buffer: a longer target cannot exist, and a result that
// fills it is treated as truncated (see ExecutableReplacedOnDisk).
constexpr std::size_t kPathBufferSize = 4096;

}  // namespace

bool HasDeletedSuffix(const std::string& exe_target) {
    if (exe_target.size() < kDeletedSuffixLength) {
        return false;
    }
    return exe_target.compare(exe_target.size() - kDeletedSuffixLength, kDeletedSuffixLength,
                              kDeletedSuffix) == 0;
}

bool ExecutableReplacedOnDisk() {
    std::array<char, kPathBufferSize> buffer{};
    const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length < 0) {
        return false;
    }
    const std::size_t size = static_cast<std::size_t>(length);
    // A full buffer means the target may have been truncated: the marker
    // could have been cut off, so the state is unknown rather than intact.
    if (size >= buffer.size() - 1) {
        return false;
    }
    return HasDeletedSuffix(std::string(buffer.data(), size));
}

const char* UpgradeRestartNotice() {
    return "daemon binary replaced on disk (package upgrade); restart the daemon to run the "
           "new version (under systemd: systemctl --user restart localwisperflow.service; "
           "started by hand: stop it and start it again)";
}

}  // namespace lwf::linuxplatform
