#include <doctest/doctest.h>
#include "test_env.h"

#include "core/ErrorCode.h"
#include "os/LinuxNotifier.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using lwf::process::Command;
using lwf::process::RunResult;

namespace {

// A PATH pointing at a temp dir where tests plant a fake notify-send so the
// availability probe (process::Exists) passes; the runner seam intercepts
// the actual exec. The dir is pid-scoped (same pattern as
// test_datadir_permissions.cpp / test_singleinstance.cpp) so two concurrent
// lwf_tests runs (e.g. CI + a TSan job) cannot remove each other's fake
// binaries mid-run.
class FakePath {
public:
    FakePath()
        : dir_(std::filesystem::temp_directory_path() /
              ("lwf-fake-bin-notifier-" + std::to_string(::getpid()))) {
        std::filesystem::create_directories(dir_);
        old_path_ = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
        lwf_test::SetEnv("PATH", dir_.c_str());
    }
    ~FakePath() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        lwf_test::SetEnv("PATH", old_path_.c_str());
    }

    void Plant(const std::string& name) {
        const std::filesystem::path script = dir_ / name;
        std::ofstream(script) << "#!/bin/sh\nexit 0\n";
        std::filesystem::permissions(script,
                                     std::filesystem::perms::owner_exec |
                                         std::filesystem::perms::group_exec |
                                         std::filesystem::perms::others_exec |
                                         std::filesystem::perms::owner_read |
                                         std::filesystem::perms::group_read |
                                         std::filesystem::perms::others_read);
    }

private:
    std::filesystem::path dir_;
    std::string old_path_;
};

// Captures every command the notifier hands to the runner. Calls happen on
// the worker thread, so state is mutex-guarded; the first call can sleep to
// model a stuck notify-send.
struct RecordingRunner {
    mutable std::mutex mutex;
    std::vector<Command> calls;
    int first_call_sleep_ms = 0;

    lwf::process::Runner runner() {
        return [this](const Command& command, const std::string&, int) {
            bool sleep_first = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                sleep_first = calls.empty() && first_call_sleep_ms > 0;
                calls.push_back(command);
            }
            if (sleep_first) {
                std::this_thread::sleep_for(std::chrono::milliseconds(first_call_sleep_ms));
            }
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        };
    }

    std::vector<Command> snapshot() const {
        std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }
};

bool any_arg_contains(const std::vector<Command>& calls, const std::string& needle) {
    for (const Command& call : calls) {
        for (const std::string& arg : call.args) {
            if (arg.find(needle) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

TEST_CASE("a slow notify-send never blocks the caller (P1-13, audit M8)") {
    // Spec 3.6: notifications are sent from a worker thread and never block
    // the engine. The old Notify ran notify-send synchronously (5 s timeout)
    // on the caller's thread - the engine thread, the main loop and the
    // injection path all stalled behind every toast.
    RecordingRunner slow;
    slow.first_call_sleep_ms = 2000;
    LinuxNotifier notifier(slow.runner());
    FakePath path;
    path.Plant("notify-send");

    const auto started = std::chrono::steady_clock::now();
    CHECK(notifier.Notify("Dictation daemon", "ready", 1000));
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    CHECK(elapsed < 100);  // queue accepted; the worker owns the runner

    REQUIRE(notifier.WaitUntilIdleFor(6000));  // the 2 s call settles
    REQUIRE(slow.snapshot().size() == 1);
    CHECK(slow.snapshot()[0].executable == "notify-send");
}

TEST_CASE("identical errors within 60 s collapse into one counted toast (P1-13, spec 3.6)") {
    // Spec 3.6: notifications that repeat the same error within 60 s are
    // collapsed into a count. Five identical errors must surface as ONE
    // toast whose body carries the repeat count.
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    for (int i = 0; i < 5; ++i) {
        notifier.NotifyError(ErrorCode::ModelMissing, "speech model is missing");
    }
    REQUIRE(notifier.WaitUntilIdleFor(5000));
    const std::vector<Command> calls = recorder.snapshot();
    REQUIRE(calls.size() == 1);
    CHECK(any_arg_contains(calls, "(x5)"));
}

TEST_CASE("start cues are throttled to at most one per 2 s (P1-13, spec 3.6)") {
    // Spec 3.6: the start cue ("Listening") is one per dictation, no more
    // than one per 2 s. Extra cues inside the window are dropped.
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    CHECK(notifier.NotifyStartCue("Listening...", "release the hotkey", 2000));
    CHECK(notifier.NotifyStartCue("Listening...", "release the hotkey", 2000));
    CHECK(notifier.NotifyStartCue("Listening...", "release the hotkey", 2000));
    REQUIRE(notifier.WaitUntilIdleFor(5000));
    CHECK(recorder.snapshot().size() == 1);  // two dropped inside the window
}

TEST_CASE("different errors do not collapse into each other (P1-13)") {
    // Collapse is keyed on the identical error body: a different error must
    // still surface on its own, without a count.
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    notifier.NotifyError(ErrorCode::ModelMissing, "speech model is missing");
    notifier.NotifyError(ErrorCode::SttFailed, "provider exploded");
    REQUIRE(notifier.WaitUntilIdleFor(5000));
    const std::vector<Command> calls = recorder.snapshot();
    REQUIRE(calls.size() == 2);
    CHECK_FALSE(any_arg_contains(calls, "(x"));
}

TEST_CASE("silenced notifier still runs nothing (daemon_toasts=0)") {
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");
    notifier.SetEnabled(false);
    CHECK_FALSE(notifier.Enabled());
    CHECK(notifier.Notify("t", "b", 100));  // silenced is success, not error
    notifier.NotifyError(ErrorCode::ModelMissing, "detail");
    notifier.NotifyStartCue("Listening...", "cue", 1000);
    CHECK(notifier.WaitUntilIdleFor(1000));
    CHECK(recorder.snapshot().empty());
}

TEST_CASE("ClipboardBusy non-text detail omits misleading install-tool prefix") {
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    const std::string detail =
        "clipboard contains non-plain-text data (for example an image or copied file); "
        "clear it before dictating so its contents are preserved";
    notifier.NotifyError(ErrorCode::ClipboardBusy, detail);
    REQUIRE(notifier.WaitUntilIdleFor(5000));

    const std::vector<Command> calls = recorder.snapshot();
    REQUIRE(calls.size() == 1);
    CHECK(any_arg_contains(calls, "non-plain-text data"));
    CHECK_FALSE(any_arg_contains(calls, "Install wl-clipboard"));
    CHECK_FALSE(any_arg_contains(calls, "Command shown"));
}

TEST_CASE("ClipboardBusy missing-tool detail still includes E-09 install guidance") {
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    notifier.NotifyError(
        ErrorCode::ClipboardBusy,
        "cannot inspect clipboard formats safely (install xclip or wl-clipboard); "
        "refusing to overwrite existing clipboard contents");
    REQUIRE(notifier.WaitUntilIdleFor(5000));

    const std::vector<Command> calls = recorder.snapshot();
    REQUIRE(calls.size() == 1);
    CHECK(any_arg_contains(calls, "Install wl-clipboard"));
    CHECK(any_arg_contains(calls, "cannot inspect clipboard formats safely"));
}

TEST_CASE("TUI-13: error toasts use dialog-error icon and status cues use synchronous replace hint") {
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    CHECK(notifier.NotifyStartCue("Listening...", "release the hotkey", 1500));
    notifier.NotifyError(ErrorCode::ModelMissing, "speech model is missing");
    REQUIRE(notifier.WaitUntilIdleFor(5000));

    const std::vector<Command> calls = recorder.snapshot();
    REQUIRE(calls.size() == 2);

    // Status cue carries synchronous replace hint and default app icon.
    bool saw_sync_hint = false;
    for (const auto& arg : calls[0].args) {
        if (arg.find("x-canonical-private-synchronous:lwf-status") != std::string::npos) {
            saw_sync_hint = true;
        }
    }
    CHECK(saw_sync_hint);

    // Error toast carries dialog-error icon and no synchronous status-cue replace hint.
    bool saw_error_icon = false;
    bool saw_sync_on_error = false;
    for (const auto& arg : calls[1].args) {
        if (arg == "dialog-error") {
            saw_error_icon = true;
        }
        if (arg.find("x-canonical-private-synchronous:lwf-status") != std::string::npos) {
            saw_sync_on_error = true;
        }
    }
    CHECK(saw_error_icon);
    CHECK_FALSE(saw_sync_on_error);
}

TEST_CASE("TUI-14: interleaved alternating errors collapse independently without resetting each other") {
    RecordingRunner recorder;
    LinuxNotifier notifier(recorder.runner());
    FakePath path;
    path.Plant("notify-send");

    // Alternating A, B, A, B, A within the 60 s window should collapse into 2 toasts
    // (A x3 and B x2) rather than 5 separate toasts.
    notifier.NotifyError(ErrorCode::ModelMissing, "model missing");
    notifier.NotifyError(ErrorCode::SttFailed, "stt failed");
    notifier.NotifyError(ErrorCode::ModelMissing, "model missing");
    notifier.NotifyError(ErrorCode::SttFailed, "stt failed");
    notifier.NotifyError(ErrorCode::ModelMissing, "model missing");
    REQUIRE(notifier.WaitUntilIdleFor(5000));

    const std::vector<Command> calls = recorder.snapshot();
    REQUIRE(calls.size() == 2);
    CHECK(any_arg_contains(calls, "(x3)"));
    CHECK(any_arg_contains(calls, "(x2)"));
}
