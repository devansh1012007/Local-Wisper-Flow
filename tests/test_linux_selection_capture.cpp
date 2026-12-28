#include "os/LinuxSelectionCapture.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace {

lwf::process::RunResult Success(std::string output) {
    lwf::process::RunResult result;
    result.launched = true;
    result.exit_code = 0;
    result.output = std::move(output);
    return result;
}

lwf::process::RunResult Failure() {
    lwf::process::RunResult result;
    result.launched = true;
    result.exit_code = 1;
    return result;
}

}  // namespace

TEST_CASE("Linux selection capture returns selected PRIMARY text without changing the clipboard") {
    std::vector<lwf::process::Command> commands;
    LinuxSelectionCapture capture(
        lwf::linuxplatform::Session::X11,
        [&](const lwf::process::Command& command, const std::string& input, int timeout_ms) {
            commands.push_back(command);
            CHECK(input.empty());
            CHECK(timeout_ms == 1200);
            return Success("  selected sentence  \n");
        });

    const auto selected = capture.CaptureSelection();
    REQUIRE(selected.has_value());
    CHECK(*selected == "selected sentence");
    REQUIRE(commands.size() == 1);
    CHECK(commands.front().args.size() >= 2);
    // The helper always reads the PRIMARY selection, never CLIPBOARD.
    bool primary = false;
    for (const std::string& arg : commands.front().args) {
        if (arg == "primary" || arg == "--primary") {
            primary = true;
        }
    }
    CHECK(primary);

    // Capturing selection does not change either clipboard, so restoration is
    // deliberately a no-op and cannot overwrite something the user copied.
    capture.RestoreClipboard();
}

TEST_CASE("Linux selection capture falls back when the preferred helper fails") {
    std::vector<lwf::process::Command> commands;
    LinuxSelectionCapture capture(
        lwf::linuxplatform::Session::X11,
        [&](const lwf::process::Command& command, const std::string&, int) {
            commands.push_back(command);
            if (commands.size() == 1) {
                return Failure();
            }
            return Success("fallback selection");
        });

    const auto selected = capture.CaptureSelection();
    REQUIRE(selected.has_value());
    CHECK(*selected == "fallback selection");
    CHECK(commands.size() == 2);
}

TEST_CASE("Linux selection capture returns no selection when all clipboard helpers fail or are empty") {
    int attempts = 0;
    LinuxSelectionCapture capture(
        lwf::linuxplatform::Session::X11,
        [&](const lwf::process::Command&, const std::string&, int) {
            ++attempts;
            return Success("");
        });

    CHECK_FALSE(capture.CaptureSelection().has_value());
    CHECK(attempts == 3);
}

TEST_CASE("Linux selection capture ignores timeout and failed process results") {
    int attempts = 0;
    LinuxSelectionCapture capture(
        lwf::linuxplatform::Session::X11,
        [&](const lwf::process::Command&, const std::string&, int) {
            ++attempts;
            lwf::process::RunResult result;
            result.launched = true;
            result.timed_out = true;
            result.exit_code = 0;
            result.output = "stale partial selection";
            return result;
        });

    CHECK_FALSE(capture.CaptureSelection().has_value());
    CHECK(attempts == 3);
}
