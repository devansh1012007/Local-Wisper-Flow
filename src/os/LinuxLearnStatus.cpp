#include "os/LinuxLearnStatus.h"

#include "core/AtomicFile.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <time.h>
#include <unistd.h>

namespace lwf::linuxplatform {

namespace {

// DECISION: clock_gettime(CLOCK_MONOTONIC) rather than std::chrono::
// steady_clock - the cross-process comparison in the header relies on both
// the daemon and the TUI reading the SAME clock with the same epoch, and
// naming the POSIX clock says that outright instead of depending on the
// standard library's choice of clock for steady_clock.
std::int64_t MonotonicMs(const struct timespec& tp) {
    return static_cast<std::int64_t>(tp.tv_sec) * 1000 + tp.tv_nsec / 1'000'000;
}

bool IsControl(char c) {
    const auto value = static_cast<unsigned char>(c);
    return value < 0x20 || value == 0x7F;
}

// A detail is one run of printable text: non-empty, no control character
// (a newline would end the line early), no padding space (the parser takes
// the detail as "the rest of the line", so padding could not round-trip).
bool DetailIsRepresentable(const std::string& detail) {
    if (detail.empty() || detail.front() == ' ' || detail.back() == ' ') {
        return false;
    }
    return std::none_of(detail.begin(), detail.end(), IsControl);
}

bool ParseStamp(const std::string& text, std::int64_t& out) {
    const char* first = text.data();
    const char* last = first + text.size();
    std::int64_t value = 0;
    const auto result = std::from_chars(first, last, value);
    if (result.ec != std::errc() || result.ptr != last || value < 0) {
        return false;
    }
    out = value;
    return true;
}

}  // namespace

std::int64_t SteadyNowMs() {
    struct timespec tp {};
    if (::clock_gettime(CLOCK_MONOTONIC, &tp) != 0) {
        return 0;
    }
    return MonotonicMs(tp);
}

const char* LearnOutcomeName(LearnOutcome outcome) {
    switch (outcome) {
        case LearnOutcome::Captured:
            return "captured";
        case LearnOutcome::Cancelled:
            return "cancelled";
        case LearnOutcome::TimedOut:
            return "timeout";
        case LearnOutcome::Ended:
            return "ended";
        case LearnOutcome::Ignored:
            return "ignored";
        case LearnOutcome::Conflict:
            return "conflict";
    }
    return nullptr;
}

std::optional<LearnOutcome> ParseLearnOutcome(const std::string& token) {
    for (const LearnOutcome outcome : {LearnOutcome::Captured, LearnOutcome::Cancelled,
                                       LearnOutcome::TimedOut, LearnOutcome::Ended,
                                       LearnOutcome::Ignored, LearnOutcome::Conflict}) {
        if (token == LearnOutcomeName(outcome)) {
            return outcome;
        }
    }
    return std::nullopt;
}

namespace {

// Issue #85: `conflict` carries the chord's label like `captured` does.
bool OutcomeHasDetail(LearnOutcome outcome) {
    return outcome == LearnOutcome::Captured || outcome == LearnOutcome::Ignored ||
           outcome == LearnOutcome::Conflict;
}

}  // namespace

std::optional<std::string> FormatLearnStatus(const LearnStatus& status) {
    const char* name = LearnOutcomeName(status.outcome);
    if (name == nullptr || status.requested_at_ms < 0) {
        return std::nullopt;
    }
    const bool has_detail = OutcomeHasDetail(status.outcome);
    if (has_detail ? !DetailIsRepresentable(status.detail) : !status.detail.empty()) {
        return std::nullopt;
    }
    std::string line = std::to_string(status.requested_at_ms) + " " + name;
    if (has_detail) {
        line += " " + status.detail;
    }
    return line;
}

std::optional<LearnStatus> ParseLearnStatus(const std::string& line) {
    const std::size_t stamp_end = line.find(' ');
    if (stamp_end == std::string::npos) {
        return std::nullopt;
    }
    LearnStatus status;
    if (!ParseStamp(line.substr(0, stamp_end), status.requested_at_ms)) {
        return std::nullopt;
    }
    const std::size_t token_begin = stamp_end + 1;
    const std::size_t token_end = line.find(' ', token_begin);
    const std::string token = line.substr(token_begin, token_end == std::string::npos
                                                           ? std::string::npos
                                                           : token_end - token_begin);
    const std::optional<LearnOutcome> outcome = ParseLearnOutcome(token);
    if (!outcome.has_value()) {
        return std::nullopt;
    }
    status.outcome = *outcome;
    const bool has_detail = OutcomeHasDetail(status.outcome);
    // A no-detail outcome ends the line: "1 ended " is not "1 ended".
    if (token_end != std::string::npos) {
        if (!has_detail) {
            return std::nullopt;
        }
        status.detail = line.substr(token_end + 1);
    }
    if (has_detail && !DetailIsRepresentable(status.detail)) {
        return std::nullopt;
    }
    return status;
}

std::string LearnStatusPath(const std::string& data_dir) {
    return data_dir + "/learn.status";
}

bool WriteLearnStatus(const std::string& path, const LearnStatus& status) {
    const std::optional<std::string> line = FormatLearnStatus(status);
    if (!line.has_value()) {
        return false;
    }
    const std::string content = *line + "\n";
    // SECURITY: the tmp is created 0600 - a umask can only clear bits, and
    // the common masks (002, 022, 077) clear none of the owner bits - and
    // the rename carries that inode to the final path, so no reader ever
    // sees a wider mode (not even between the write and a chmod, which
    // this path does not need). UniqueTmpPath keeps two writers (daemon + a
    // second daemon during an upgrade) from interleaving through one tmp
    // file (R02-4).
    const std::string tmp_path = lwf::UniqueTmpPath(path);
    const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const char* data = content.data();
    std::size_t left = content.size();
    while (left > 0) {
        const ssize_t written = ::write(fd, data, left);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            std::error_code cleanup_ec;
            std::filesystem::remove(tmp_path, cleanup_ec);
            return false;
        }
        data += written;
        left -= static_cast<std::size_t>(written);
    }
    if (::close(fd) != 0) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, path, ec);
    if (ec) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    return true;
}

std::optional<LearnStatus> ReadLearnStatus(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return std::nullopt;
    }
    std::string line;
    if (!std::getline(file, line)) {
        return std::nullopt;
    }
    return ParseLearnStatus(line);
}

bool RemoveLearnStatus(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);  // a no-op when the file is absent
    return !ec;
}

bool IsLearnStatusForCapture(const LearnStatus& status, std::int64_t sent_at_ms,
                             std::int64_t window_ms) {
    return status.requested_at_ms >= sent_at_ms &&
           status.requested_at_ms <= sent_at_ms + window_ms;
}

std::optional<std::string> LearnRequestRefusal(bool x11_listener, bool worker_alive) {
    if (!x11_listener) {
        return "the X11 hotkey backend is not active (evdev session or Wayland)";
    }
    if (!worker_alive) {
        return "the X11 hotkey worker is not running";
    }
    return std::nullopt;
}

void LearnSession::NoteRequested(std::int64_t now_ms, const std::string& target_key) {
    pending_ = true;
    requested_at_ms_ = now_ms;
    target_key_ = target_key;
}

std::optional<LearnStatus> LearnSession::Poll(std::int64_t now_ms, bool took_binding,
                                              bool listener_busy) {
    if (took_binding) {
        // A chord taken outside any tracked session (nothing on Linux does
        // this) is stamped with this pass, so a TUI waiting since before
        // now still accepts it.
        const std::int64_t stamp = pending_ ? requested_at_ms_ : now_ms;
        pending_ = false;
        return LearnStatus{stamp, LearnOutcome::Captured, std::string()};
    }
    if (!pending_) {
        return std::nullopt;
    }
    // The listener's own exit (Escape, its budget, a refused grab) ends the
    // session on the first pass that sees it; the deadline is the fallback
    // for a listener that never reports (a worker that lost its connection).
    if (!listener_busy || now_ms >= requested_at_ms_ + kLearnModeTimeoutMs + kLearnSettleMs) {
        pending_ = false;
        return LearnStatus{requested_at_ms_, LearnOutcome::Ended, std::string()};
    }
    return std::nullopt;
}

}  // namespace lwf::linuxplatform
