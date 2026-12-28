#include <doctest/doctest.h>
#include "test_env.h"

#include "core/InjectionException.h"
#include "os/ActiveWindow.h"
#include "os/LinuxNotifier.h"
#include "os/LinuxTextInjector.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

using lwf::process::Command;
using lwf::process::RunResult;

namespace {

// Scoped environment override helper.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name.c_str());
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name.c_str(), value.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// A PATH pointing at a temp dir where tests plant fake tools. The dir is
// pid-scoped (same pattern as test_datadir_permissions.cpp /
// test_singleinstance.cpp) so two concurrent lwf_tests runs (e.g. CI + a
// TSan job) cannot remove each other's fake tools mid-run.
class FakePath {
public:
    FakePath()
        : dir_(std::filesystem::temp_directory_path() /
              ("lwf-fake-bin-" + std::to_string(::getpid()))) {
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

}  // namespace

TEST_CASE("session detection honors the override and the desktop variables") {
    {
        EnvOverride mode("LWF_INJECT_MODE", "x11");
        EnvOverride wayland("WAYLAND_DISPLAY", "");
        lwf_test::UnsetEnv("WAYLAND_DISPLAY");
        CHECK(LinuxTextInjector::DetectSession() == LinuxTextInjector::Session::X11);
    }
    {
        EnvOverride mode("LWF_INJECT_MODE", "wayland");
        CHECK(LinuxTextInjector::DetectSession() == LinuxTextInjector::Session::Wayland);
    }
    {
        EnvOverride mode("LWF_INJECT_MODE", "invalid");
        EnvOverride wayland("WAYLAND_DISPLAY", "wayland-0");
        EnvOverride x11("DISPLAY", ":0");
        CHECK(LinuxTextInjector::DetectSession() == LinuxTextInjector::Session::Wayland);
    }
    {
        EnvOverride mode("LWF_INJECT_MODE", "");
        lwf_test::UnsetEnv("LWF_INJECT_MODE");
        EnvOverride wayland("WAYLAND_DISPLAY", "");
        lwf_test::UnsetEnv("WAYLAND_DISPLAY");
        EnvOverride x11("DISPLAY", ":0");
        CHECK(LinuxTextInjector::DetectSession() == LinuxTextInjector::Session::X11);
    }
    {
        EnvOverride mode("LWF_INJECT_MODE", "");
        lwf_test::UnsetEnv("LWF_INJECT_MODE");
        EnvOverride wayland("WAYLAND_DISPLAY", "");
        lwf_test::UnsetEnv("WAYLAND_DISPLAY");
        EnvOverride x11("DISPLAY", "");
        lwf_test::UnsetEnv("DISPLAY");
        CHECK(LinuxTextInjector::DetectSession() == LinuxTextInjector::Session::Headless);
    }
}

TEST_CASE("char to keysym maps control characters and unicode") {
    CHECK(LinuxTextInjector::CharToKeysym(U'\n') == 0xff0d);
    CHECK(LinuxTextInjector::CharToKeysym(U'\r') == 0xff0d);
    CHECK(LinuxTextInjector::CharToKeysym(U'\t') == 0xff09);
    CHECK(LinuxTextInjector::CharToKeysym(U'a') == 0x61);
    CHECK(LinuxTextInjector::CharToKeysym(U'Z') == 0x5A);
    CHECK(LinuxTextInjector::CharToKeysym(U' ') == 0x20);
    CHECK(LinuxTextInjector::CharToKeysym(U'\x7F') == 0);  // DEL: untypable
    CHECK(LinuxTextInjector::CharToKeysym(U'\x01') == 0);  // control: untypable
    CHECK(LinuxTextInjector::CharToKeysym(U'\u00e9') == 0xe9);          // Latin-1
    CHECK(LinuxTextInjector::CharToKeysym(U'\u20ac') == 0x010020ac);    // euro sign
    CHECK(LinuxTextInjector::CharToKeysym(U'\U0001F600') == 0x0101F600); // emoji
}

TEST_CASE("direct typing waits for depressed shortcut modifiers to clear") {
    const std::uint32_t unsafe[] = {
        1u << 0,  // Shift
        1u << 2,  // Control
        1u << 3,  // Mod1 / common Alt
        1u << 5,  // Mod3 / alternate Alt mapping
        1u << 6,  // Mod4 / common Super
        1u << 7,  // Mod5 / common AltGr
    };
    for (const std::uint32_t modifier : unsafe) {
        CAPTURE(modifier);
        CHECK(LinuxTextInjector::HasUnsafeModifiersDown(modifier));
    }

    // CapsLock and NumLock are locked state, not held shortcut modifiers.
    CHECK_FALSE(LinuxTextInjector::HasUnsafeModifiersDown(1u << 1));
    CHECK_FALSE(LinuxTextInjector::HasUnsafeModifiersDown(1u << 4));
    CHECK_FALSE(LinuxTextInjector::HasUnsafeModifiersDown(0));
    CHECK(LinuxTextInjector::kModifierReleaseTimeoutMs == 500);
}

TEST_CASE("clipboard tool choice follows session preference order") {
    FakePath path;
    {
        // Nothing planted: no tool.
        CHECK(LinuxTextInjector::ChooseClipboardTool(LinuxTextInjector::Session::Wayland)
                  .empty());
        CHECK(LinuxTextInjector::ChooseClipboardTool(LinuxTextInjector::Session::X11).empty());
    }
    path.Plant("xclip");
    {
        // Wayland prefers wl-copy but falls back to xclip; X11 picks xclip.
        CHECK(LinuxTextInjector::ChooseClipboardTool(LinuxTextInjector::Session::Wayland) ==
              "xclip");
        CHECK(LinuxTextInjector::ChooseClipboardTool(LinuxTextInjector::Session::X11) ==
              "xclip");
    }
    path.Plant("wl-copy");
    {
        CHECK(LinuxTextInjector::ChooseClipboardTool(LinuxTextInjector::Session::Wayland) ==
              "wl-copy");
        CHECK(LinuxTextInjector::ChooseClipboardTool(LinuxTextInjector::Session::X11) ==
              "xclip");
    }
}

TEST_CASE("inject throws on headless and falls back to clipboard on wayland") {
    LinuxTextInjector injector;

    // Record every command the fake runner sees, with its stdin payload.
    struct Call {
        Command command;
        std::string stdin_data;
    };
    std::vector<Call> calls;
    injector.SetRunner([&calls](const Command& command, const std::string& stdin_data,
                                int) {
        calls.push_back(Call{command, stdin_data});
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        return result;
    });

    {
        EnvOverride mode("LWF_INJECT_MODE", "");
        lwf_test::UnsetEnv("LWF_INJECT_MODE");
        EnvOverride wayland("WAYLAND_DISPLAY", "");
        lwf_test::UnsetEnv("WAYLAND_DISPLAY");
        EnvOverride x11("DISPLAY", "");
        lwf_test::UnsetEnv("DISPLAY");
        CHECK_THROWS_AS(injector.InjectText("hi"), InjectionException);
        CHECK(calls.empty());  // headless fails before any subprocess runs
    }
    {
        EnvOverride mode("LWF_INJECT_MODE", "wayland");
        FakePath path;
        path.Plant("wl-copy");  // chosen tool; the fake runner intercepts exec
        injector.InjectText("hello wayland");
        // wl-paste is not on PATH, so the readback is skipped: exactly one
        // copy call carrying the payload through stdin, never through argv.
        REQUIRE(calls.size() == 1);
        CHECK(calls[0].stdin_data == "hello wayland");
        CHECK(calls[0].command.executable == "wl-copy");
        bool payload_in_argv = false;
        for (const std::string& arg : calls[0].command.args) {
            if (arg == "hello wayland") {
                payload_in_argv = true;
            }
        }
        CHECK_FALSE(payload_in_argv);
    }
}

// --- P1-6 (audit H10, FR-11): the clipboard restore ---------------------
//
// Shared harness: a simulated clipboard behind the injectable runner.
// Readback-shaped commands (xclip -o / wl-paste) return the simulated
// content; copy-shaped commands overwrite it (or model the user racing a
// fresh copy in right after our injection via user_copy_during_window).
// The mutex guards state shared with the restore thread.

namespace {

struct ClipboardHarness {
    std::mutex mutex;
    std::vector<std::string> copy_stdins;  // stdin payload of every copy call
    std::string content = "user's old text";
    std::string user_copy_during_window;  // non-empty: user copies after us

    bool saw_copy_of(const std::string& payload) {
        std::lock_guard<std::mutex> lock(mutex);
        return std::find(copy_stdins.begin(), copy_stdins.end(), payload) !=
               copy_stdins.end();
    }

    lwf::process::Runner runner() {
        return [this](const Command& command, const std::string& stdin_data, int) {
            std::lock_guard<std::mutex> lock(mutex);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            bool is_readback = false;
            for (const std::string& arg : command.args) {
                is_readback |= arg == "-o" || arg == "--output" || arg == "--no-newline";
            }
            if (is_readback) {
                result.output = content;
            } else {
                copy_stdins.push_back(stdin_data);
                content = user_copy_during_window.empty() ? stdin_data
                                                          : user_copy_during_window;
            }
            return result;
        };
    }

    // Waits up to deadline_ms for a copy carrying <payload> to appear.
    bool wait_for_copy(const std::string& payload, int deadline_ms) {
        for (int waited = 0; waited < deadline_ms; waited += 25) {
            if (saw_copy_of(payload)) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return saw_copy_of(payload);
    }
};

// Records every command the fake notify-send runner sees. The P1-6 clipboard
// restore thread reaches LinuxNotifier::Notify (and with it this runner) while
// the test thread reads the recordings, so the vector is guarded by a mutex
// and readers take a snapshot copy (TSan, P1-5).
class NotifierRecorder {
public:
    lwf::process::Runner runner() {
        return [this](const Command& command, const std::string&, int) {
            std::lock_guard<std::mutex> lock(mutex_);
            calls_.push_back(command);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        };
    }

    std::vector<Command> calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<Command> calls_;
};

}  // namespace

TEST_CASE("clipboard restore leaves a fresh user copy alone (P1-6)") {
    // FR-11: "when the daemon restores a previous clipboard, it does so only
    // if the clipboard still holds the injected text." At HEAD the restore
    // fires unconditionally ~150ms after the injection, so a fresh user copy
    // made in that window is clobbered with the stale previous content.
    ClipboardHarness clip;
    clip.user_copy_during_window = "user's fresh copy";

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    injector.InjectText("dictated text");

    // The unconditional restore (if it exists) fires ~150ms in; give it a
    // 10x window to show up, then require that the user's copy survived.
    clip.wait_for_copy("user's old text", 1500);
    CHECK_FALSE(clip.saw_copy_of("user's old text"));
    // ... and the injection copy itself did happen.
    CHECK(clip.saw_copy_of("dictated text"));
}

TEST_CASE("clipboard restore puts the previous content back when the clipboard still holds the dictation (P1-6)") {
    // The other half of FR-11: when nothing else touched the clipboard, the
    // previous content is restored so the dictation does not linger.
    ClipboardHarness clip;

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    injector.InjectText("dictated text");

    CHECK(clip.wait_for_copy("user's old text", 1500));
}

TEST_CASE("wayland keeps the dictation on the clipboard instead of restoring (P1-6)") {
    // FR-11 on Wayland: the paste happens whenever the user presses Ctrl+V
    // (the toast told them to); there is no observable "paste settled"
    // moment, so an early restore would make the user's paste read the OLD
    // clipboard. The restore must be skipped and the user told.
    ClipboardHarness clip;
    // P1-13: toasts are delivered by the notifier worker; the recorder is
    // mutex-guarded (TSan, P1-5) and settled via WaitUntilIdleFor before read.
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);

    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("dictated text");
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);

    clip.wait_for_copy("user's old text", 1500);
    CHECK_FALSE(clip.saw_copy_of("user's old text"));  // no restore on Wayland
    CHECK(clip.saw_copy_of("dictated text"));         // the dictation stays
    // Two toasts: the Ctrl+V hint and the "previous clipboard left in place"
    // notice (FR-11 wording).
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    std::vector<Command> notifier_calls = recorder.calls();
    int body_hits = 0;
    for (const Command& call : notifier_calls) {
        for (const std::string& arg : call.args) {
            body_hits += arg.find("left in place") != std::string::npos ? 1 : 0;
        }
    }
    CHECK(body_hits == 1);
}

TEST_CASE("synchronous restore decision checks the clipboard first (P1-6)") {
    // Deterministic mirror of the async cases through the SetRestoreAsync
    // test seam: InjectText returns only after the restore decision ran.
    ClipboardHarness clip;

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetRestoreAsync(false);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    // The user copies something else during the paste window: their copy
    // survives and no restore copy runs.
    clip.user_copy_during_window = "user's fresh copy";
    injector.InjectText("dictated text");
    REQUIRE(clip.copy_stdins.size() == 1);  // only the injection copy
    CHECK(clip.copy_stdins[0] == "dictated text");

    // Nothing else touched the clipboard: the previous content is restored.
    clip.user_copy_during_window.clear();
    clip.copy_stdins.clear();
    injector.InjectText("dictated text");
    REQUIRE(clip.copy_stdins.size() == 2);  // injection copy + restore copy
    CHECK(clip.copy_stdins[1] == "user's fresh copy");  // the saved previous
}

TEST_CASE("synchronous wayland restore is skipped with a notice (P1-6)") {
    ClipboardHarness clip;
    // P1-13: notifier calls are delivered by the worker thread; the recorder
    // is mutex-guarded (TSan, P1-5) and settled before reading.
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);
    injector.SetRestoreAsync(false);

    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("dictated text");
    // Only the injection copy: no restore on Wayland, and the dictation
    // stays on the clipboard for the user's Ctrl+V.
    REQUIRE(clip.copy_stdins.size() == 1);
    CHECK(clip.copy_stdins[0] == "dictated text");
    CHECK(clip.content == "dictated text");
    // Both toasts: the Ctrl+V hint and the "previous clipboard left in
    // place" notice (FR-11).
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    std::vector<Command> notifier_calls = recorder.calls();
    int left_in_place = 0;
    int press_ctrl_v = 0;
    for (const Command& call : notifier_calls) {
        for (const std::string& arg : call.args) {
            left_in_place += arg.find("left in place") != std::string::npos ? 1 : 0;
            press_ctrl_v += arg.find("Ctrl+V") != std::string::npos ? 1 : 0;
        }
    }
    CHECK(left_in_place == 1);
    CHECK(press_ctrl_v == 1);
}

TEST_CASE("notifier builds the notify-send argv without shell characters") {
    // P1-13: the argv check rides the async worker; WaitUntilIdleFor
    // settles the call before the argv is inspected.
    std::mutex calls_mutex;
    std::vector<Command> calls;
    LinuxNotifier notifier([&calls_mutex, &calls](const Command& command, const std::string&,
                                                  int) -> RunResult {
        std::lock_guard<std::mutex> lock(calls_mutex);
        calls.push_back(command);
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        return result;
    });
    // Force "available" by planting a fake notify-send on a controlled PATH.
    FakePath path;
    path.Plant("notify-send");
    notifier.Notify("title with; rm -rf", "body $(whoami)", 3000,
                    LinuxNotifier::Urgency::Critical);
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    REQUIRE(calls.size() == 1);
    bool saw_title = false;
    bool saw_body = false;
    bool saw_critical = false;
    for (const std::string& arg : calls[0].args) {
        if (arg == "title with; rm -rf") {
            saw_title = true;
        }
        if (arg == "body $(whoami)") {
            saw_body = true;
        }
        if (arg == "critical") {
            saw_critical = true;
        }
    }
    CHECK(saw_title);
    CHECK(saw_body);
    CHECK(saw_critical);
    CHECK(calls[0].executable == "notify-send");
}

TEST_CASE("disabled notifier skips subprocesses entirely") {
    // P1-13: even with the async worker, a silenced notifier must not run a
    // single subprocess (the queue is gated before enqueue).
    std::mutex calls_mutex;
    std::vector<Command> calls;
    LinuxNotifier notifier([&calls_mutex, &calls](const Command& command, const std::string&, int) -> RunResult {
        std::lock_guard<std::mutex> lock(calls_mutex);
        calls.push_back(command);
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        return result;
    });
    notifier.SetEnabled(false);
    CHECK_FALSE(notifier.Enabled());
    CHECK(notifier.Notify("t", "b", 100));  // silenced is success, not error
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    {
        std::lock_guard<std::mutex> lock(calls_mutex);
        CHECK(calls.empty());
    }
    notifier.SetEnabled(true);
    notifier.SetEnabled(false);
    notifier.NotifyError(ErrorCode::ModelMissing, "detail");
    {
        std::lock_guard<std::mutex> lock(calls_mutex);
        CHECK(calls.empty());
    }
}

TEST_CASE("focus guard refuses other-user windows but cannot identify same-user sudo prompts (P1-3)") {
    // FR-09 (audit H5): dictated text is blocked when the focused window
    // belongs to another uid (for example a root-owned editor). A terminal
    // running sudo is still owned by the logged-in user, so the UID-only
    // resolver cannot identify its password prompt; the same-user path
    // below deliberately demonstrates that documented limitation.
    LinuxTextInjector injector;
    int runner_calls = 0;
    injector.SetRunner([&runner_calls](const Command&, const std::string&, int) {
        ++runner_calls;
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        return result;
    });

    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");

    // Root-owned focused window: refuse before any subprocess runs.
    injector.SetFocusedWindowProbe([] { return FocusedWindowOwner::OtherUser; });
    bool refused = false;
    try {
        injector.InjectText("dictated secret");
    } catch (const InjectionException& e) {
        refused = e.Code() == ErrorCode::InjectBlockedElevated;
    }
    CHECK(refused);
    CHECK(runner_calls == 0);

    // Same-user focused window: the clipboard path proceeds. This also
    // models a terminal window displaying sudo's password prompt; the
    // current UID probe cannot distinguish that state from ordinary use.
    injector.SetFocusedWindowProbe([] { return FocusedWindowOwner::SameUser; });
    injector.InjectText("dictated");
    CHECK(runner_calls == 1);

    // Default (never-set) probe: best-effort proceed. The test build has no
    // X11, so the real resolver answers Unknown.
    LinuxTextInjector fresh;
    int fresh_calls = 0;
    fresh.SetRunner([&fresh_calls](const Command&, const std::string&, int) {
        ++fresh_calls;
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        return result;
    });
    fresh.InjectText("dictated");
    CHECK(fresh_calls == 1);
}

TEST_CASE("proc status uid parsing takes the real uid (P1-3)") {
    const std::string root_status =
        "Name:\tsudo\n"
        "Umask:\t0022\n"
        "State:\tS (sleeping)\n"
        "Tgid:\t4321\n"
        "Pid:\t4321\n"
        "PPid:\t1234\n"
        "Uid:\t0\t0\t0\t0\n"
        "Gid:\t0\t0\t0\t0\n";
    CHECK(ParseRealUidFromProcStatus(root_status) == 0);
    const std::string user_status =
        "Name:\tgnome-terminal-\n"
        "State:\tS (sleeping)\n"
        "Pid:\t777\n"
        "Uid:\t1000\t1000\t1000\t1000\n"
        "Gid:\t1000\t1000\t1000\t1000\n";
    CHECK(ParseRealUidFromProcStatus(user_status) == 1000);
    // No Uid line at all: honestly unknown.
    CHECK(ParseRealUidFromProcStatus("Name:\tx\nGid:\t0\t0\t0\t0\n") == -1);
    CHECK(ParseRealUidFromProcStatus("") == -1);
}

// --- Issue #82: opt-in automatic paste on Wayland ------------------------

TEST_CASE("wayland auto-paste env parsing and backend selection (IB-82)") {
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv(nullptr));
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv(""));
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv("0"));
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv("false"));
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv("no"));
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv("off"));
    CHECK_FALSE(LinuxTextInjector::ParseWaylandAutoPasteEnv("maybe"));

    CHECK(LinuxTextInjector::ParseWaylandAutoPasteEnv("1"));
    CHECK(LinuxTextInjector::ParseWaylandAutoPasteEnv("true"));
    CHECK(LinuxTextInjector::ParseWaylandAutoPasteEnv("TRUE"));
    CHECK(LinuxTextInjector::ParseWaylandAutoPasteEnv("Yes"));
    CHECK(LinuxTextInjector::ParseWaylandAutoPasteEnv("on"));

    CHECK(LinuxTextInjector::ChooseWaylandPasteBackend(true, true) ==
          LinuxTextInjector::WaylandPasteBackend::RemoteDesktopPortal);
    CHECK(LinuxTextInjector::ChooseWaylandPasteBackend(true, false) ==
          LinuxTextInjector::WaylandPasteBackend::RemoteDesktopPortal);
    CHECK(LinuxTextInjector::ChooseWaylandPasteBackend(false, true) ==
          LinuxTextInjector::WaylandPasteBackend::Ydotool);
    CHECK(LinuxTextInjector::ChooseWaylandPasteBackend(false, false) ==
          LinuxTextInjector::WaylandPasteBackend::ClipboardOnly);
}

TEST_CASE("wayland portal handle parsing validates object path safely (IB-82)") {
    const std::string valid_out =
        "(<objectpath '/org/freedesktop/portal/desktop/session/1_42/lwf_session_1'>,)\n";
    CHECK(LinuxTextInjector::ParsePortalSessionHandle(valid_out) ==
          "/org/freedesktop/portal/desktop/session/1_42/lwf_session_1");

    // Request path (not a session path) must be rejected.
    const std::string request_only =
        "(objectpath '/org/freedesktop/portal/desktop/request/1_42/lwf_create_1',)\n";
    CHECK(LinuxTextInjector::ParsePortalSessionHandle(request_only).empty());

    // Hostile/malformed characters inside session path must be rejected.
    CHECK(LinuxTextInjector::ParsePortalSessionHandle(
              "'/org/freedesktop/portal/desktop/session/1_42/bad;rm'")
              .empty());
    CHECK(LinuxTextInjector::ParsePortalSessionHandle(
              "'/org/freedesktop/portal/desktop/session/1_42//double'")
              .empty());
    CHECK(LinuxTextInjector::ParsePortalSessionHandle(
              "'/org/freedesktop/portal/desktop/session/'")
              .empty());
    CHECK(LinuxTextInjector::ParsePortalSessionHandle("").empty());
}

TEST_CASE("wayland portal and ydotool command builders construct clean argv (IB-82)") {
    const std::string handle = "/org/freedesktop/portal/desktop/session/1_42/lwf_session_1";

    const Command create = LinuxTextInjector::BuildPortalCreateSessionCommand("t1", "s1");
    CHECK(create.executable == "gdbus");
    CHECK(std::find(create.args.begin(), create.args.end(),
                    "org.freedesktop.portal.RemoteDesktop.CreateSession") != create.args.end());

    const Command select = LinuxTextInjector::BuildPortalSelectDevicesCommand(handle, "t2");
    CHECK(select.executable == "gdbus");
    CHECK(std::find(select.args.begin(), select.args.end(),
                    "org.freedesktop.portal.RemoteDesktop.SelectDevices") != select.args.end());
    CHECK(std::find(select.args.begin(), select.args.end(), handle) != select.args.end());

    const Command start = LinuxTextInjector::BuildPortalStartCommand(handle, "t3");
    CHECK(start.executable == "gdbus");
    CHECK(std::find(start.args.begin(), start.args.end(),
                    "org.freedesktop.portal.RemoteDesktop.Start") != start.args.end());

    const Command key_down = LinuxTextInjector::BuildPortalKeyCommand(
        handle, LinuxTextInjector::kEvdevLeftCtrl, true);
    CHECK(key_down.executable == "gdbus");
    CHECK(key_down.args.size() >= 4);
    CHECK(key_down.args[key_down.args.size() - 2] == "29");
    CHECK(key_down.args.back() == "1");

    const Command key_up = LinuxTextInjector::BuildPortalKeyCommand(
        handle, LinuxTextInjector::kEvdevKeyV, false);
    CHECK(key_up.args[key_up.args.size() - 2] == "47");
    CHECK(key_up.args.back() == "0");

    const Command ydotool = LinuxTextInjector::BuildYdotoolPasteCommand();
    CHECK(ydotool.executable == "ydotool");
    REQUIRE(ydotool.args.size() == 5);
    CHECK(ydotool.args[0] == "key");
    CHECK(ydotool.args[1] == "29:1");
    CHECK(ydotool.args[2] == "47:1");
    CHECK(ydotool.args[3] == "47:0");
    CHECK(ydotool.args[4] == "29:0");
}

TEST_CASE("portal permission denial detection classifies failures accurately (IB-82)") {
    RunResult ok;
    ok.launched = true;
    ok.exit_code = 0;
    ok.error = "AccessDenied";  // ignored when exit 0
    CHECK_FALSE(LinuxTextInjector::IsPortalPermissionDenied(ok));

    RunResult denied;
    denied.launched = true;
    denied.exit_code = 1;
    denied.error = "Error: GDBus.Error:org.freedesktop.portal.Error.NotAllowed: denied";
    CHECK(LinuxTextInjector::IsPortalPermissionDenied(denied));

    RunResult cancelled;
    cancelled.launched = true;
    cancelled.exit_code = 1;
    cancelled.output = "user cancelled request";
    CHECK(LinuxTextInjector::IsPortalPermissionDenied(cancelled));

    RunResult generic_fail;
    generic_fail.launched = true;
    generic_fail.exit_code = 1;
    generic_fail.error = "service unavailable";
    CHECK_FALSE(LinuxTextInjector::IsPortalPermissionDenied(generic_fail));
}

TEST_CASE("wayland auto-paste uses RemoteDesktop portal first and preserves multiline stdin (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    EnvOverride auto_env("LWF_WAYLAND_AUTO_PASTE", "1");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("gdbus");
    path.Plant("ydotool");

    struct Call {
        Command command;
        std::string stdin_data;
    };
    std::vector<Call> calls;
    LinuxTextInjector injector;
    injector.SetRunner([&calls](const Command& command, const std::string& stdin_data, int) {
        calls.push_back(Call{command, stdin_data});
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        if (command.executable == "gdbus" &&
            std::find(command.args.begin(), command.args.end(),
                      "org.freedesktop.portal.RemoteDesktop.CreateSession") !=
                command.args.end()) {
            result.output =
                "(<objectpath '/org/freedesktop/portal/desktop/session/1_77/lwf_1'>,)\n";
        }
        return result;
    });

    const std::string multiline = "line one\nline two; $(not-a-shell)\n";
    injector.InjectText(multiline);
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);

    // 1 wl-copy + CreateSession + SelectDevices + Start + 4 NotifyKeyboardKeycode
    REQUIRE(calls.size() == 8);
    CHECK(calls[0].command.executable == "wl-copy");
    CHECK(calls[0].stdin_data == multiline);
    for (std::size_t i = 1; i < calls.size(); ++i) {
        CHECK(calls[i].command.executable == "gdbus");
        CHECK(calls[i].stdin_data.empty());
    }
}

TEST_CASE("wayland auto-paste falls back to ydotool when portal is denied or drops mid-chord (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("gdbus");
    path.Plant("ydotool");

    // Case 1: portal denies Start -> falls back to ydotool -> Delivered
    {
        std::vector<std::string> execs;
        LinuxTextInjector injector;
        injector.SetWaylandAutoPaste(true);
        injector.SetRunner([&execs](const Command& command, const std::string&, int) {
            execs.push_back(command.executable);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            if (command.executable == "gdbus") {
                if (std::find(command.args.begin(), command.args.end(),
                              "org.freedesktop.portal.RemoteDesktop.CreateSession") !=
                    command.args.end()) {
                    result.output =
                        "(<objectpath '/org/freedesktop/portal/desktop/session/1_77/lwf_2'>,)\n";
                } else if (std::find(command.args.begin(), command.args.end(),
                                     "org.freedesktop.portal.RemoteDesktop.Start") !=
                           command.args.end()) {
                    result.exit_code = 1;
                    result.error = "org.freedesktop.portal.Error.AccessDenied";
                }
            }
            return result;
        });

        injector.InjectText("hello fallback");
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
        REQUIRE_FALSE(execs.empty());
        CHECK(execs.back() == "ydotool");
    }

    // Case 2: V key-down fails after Ctrl down -> sends Ctrl key-up before ydotool
    {
        std::vector<Command> calls;
        LinuxTextInjector injector;
        injector.SetWaylandAutoPaste(true);
        injector.SetRunner([&calls](const Command& command, const std::string&, int) {
            calls.push_back(command);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            if (command.executable == "gdbus") {
                if (std::find(command.args.begin(), command.args.end(),
                              "org.freedesktop.portal.RemoteDesktop.CreateSession") !=
                    command.args.end()) {
                    result.output =
                        "(<objectpath '/org/freedesktop/portal/desktop/session/1_77/lwf_3'>,)\n";
                } else if (std::find(command.args.begin(), command.args.end(),
                                     "org.freedesktop.portal.RemoteDesktop.NotifyKeyboardKeycode") !=
                               command.args.end() &&
                           command.args.size() >= 2 &&
                           command.args[command.args.size() - 2] == "47" &&
                           command.args.back() == "1") {
                    result.exit_code = 1;
                    result.error = "broken pipe";
                }
            }
            return result;
        });

        injector.InjectText("hello release");
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
        bool saw_ctrl_release = false;
        for (const Command& c : calls) {
            if (c.executable == "gdbus" && c.args.size() >= 2 &&
                c.args[c.args.size() - 2] == "29" && c.args.back() == "0") {
                saw_ctrl_release = true;
            }
        }
        CHECK(saw_ctrl_release);
        REQUIRE_FALSE(calls.empty());
        CHECK(calls.back().executable == "ydotool");
    }
}

TEST_CASE("wayland auto-paste falls back to clipboard-only with guidance when unavailable (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("notify-send");

    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());

    LinuxTextInjector injector;
    injector.SetWaylandAutoPaste(true);
    injector.SetNotifier(&notifier);
    int copy_calls = 0;
    injector.SetRunner([&copy_calls](const Command& command, const std::string&, int) {
        if (command.executable == "wl-copy") {
            ++copy_calls;
        }
        RunResult result;
        result.launched = true;
        result.exit_code = 0;
        return result;
    });

    injector.InjectText("manual paste");
    CHECK(copy_calls == 1);
    CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    bool saw_guidance = false;
    for (const Command& call : recorder.calls()) {
        for (const std::string& arg : call.args) {
            if (arg.find("auto-paste unavailable") != std::string::npos) {
                saw_guidance = true;
            }
        }
    }
    CHECK(saw_guidance);

    // Empty text is a no-op with zero subprocess calls.
    copy_calls = 0;
    injector.InjectText("");
    CHECK(copy_calls == 0);
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
}
