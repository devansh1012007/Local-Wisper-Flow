#include "os/LinuxSelectionCapture.h"

#include "os/LinuxPlatform.h"

#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

namespace {

struct Candidate {
    const char* executable;
    std::vector<std::string> args;
};

std::string Trim(std::string value) {
    const auto not_space = [](unsigned char c) { return std::isspace(c) == 0; };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

std::vector<Candidate> Candidates(lwf::linuxplatform::Session session) {
    if (session == lwf::linuxplatform::Session::Wayland) {
        return {
            {"wl-paste", {"--no-newline", "--primary"}},
            {"xclip", {"-o", "-selection", "primary"}},
            {"xsel", {"--output", "--primary"}},
        };
    }
    return {
        {"xclip", {"-o", "-selection", "primary"}},
        {"xsel", {"--output", "--primary"}},
        {"wl-paste", {"--no-newline", "--primary"}},
    };
}

}  // namespace

LinuxSelectionCapture::LinuxSelectionCapture(lwf::linuxplatform::Session session,
                                             lwf::process::Runner runner)
    : session_(session), runner_(std::move(runner)) {}

std::optional<std::string> LinuxSelectionCapture::CaptureSelection() {
    const auto candidates = Candidates(session_);
    for (const Candidate& candidate : candidates) {
        lwf::process::Command command;
        command.executable = candidate.executable;
        command.args = candidate.args;
        const lwf::process::RunResult result =
            runner_(command, std::string(), 1200);
        if (!result.launched || result.timed_out || result.exit_code != 0) {
            continue;
        }
        std::string selected = Trim(result.output);
        if (!selected.empty()) {
            return selected;
        }
    }
    return std::nullopt;
}
