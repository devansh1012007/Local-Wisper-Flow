#include <doctest/doctest.h>
#include "test_env.h"

#include "core/InjectionException.h"
#include "os/ActiveWindow.h"
#include "os/LinuxNotifier.h"
#include "os/LinuxTextInjector.h"
#include "os/X11SelectionPolicy.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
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

TEST_CASE("multiline transcripts use clipboard paste rather than Return key typing") {
    CHECK(LinuxTextInjector::RequiresClipboardPaste("first line\nsecond line"));
    CHECK(LinuxTextInjector::RequiresClipboardPaste("first line\r\nsecond line"));
    CHECK(LinuxTextInjector::RequiresClipboardPaste("one line\r"));
    CHECK_FALSE(LinuxTextInjector::RequiresClipboardPaste("one line"));
}

TEST_CASE("terminal WM_CLASS detection covers common Linux terminals") {
    // Iterate the const char* initializer list by pointer, not by
    // std::string reference: binding a reference to a temporary per
    // element trips -Wrange-loop-construct under the zero-warning gate.
    for (const char* const name : {
             "XTerm", "org.gnome.Terminal", "konsole", "Alacritty",
             "kitty", "org.wezfurlong.wezterm", "xfce4-terminal", "foot"}) {
        CAPTURE(std::string(name));
        CHECK(LinuxTextInjector::IsTerminalWindowClass(name));
    }
    CHECK_FALSE(LinuxTextInjector::IsTerminalWindowClass("firefox"));
    CHECK_FALSE(LinuxTextInjector::IsTerminalWindowClass("Code"));
}

TEST_CASE("clipboard restore delay is configurable and bounded") {
    LinuxTextInjector injector;
    CHECK(injector.ClipboardRestoreDelayMs() == 1500);
    injector.SetClipboardRestoreDelayMs(250);
    CHECK(injector.ClipboardRestoreDelayMs() == 250);
    injector.SetClipboardRestoreDelayMs(4000);
    CHECK(injector.ClipboardRestoreDelayMs() == 4000);
    injector.SetClipboardRestoreDelayMs(1);
    CHECK(injector.ClipboardRestoreDelayMs() == 250);
    injector.SetClipboardRestoreDelayMs(20000);
    CHECK(injector.ClipboardRestoreDelayMs() == 10000);
}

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
        path.Plant("wl-copy");   // chosen tool; the fake runner intercepts exec
        path.Plant("wl-paste");  // the format inspection runs before any copy
        injector.InjectText("hello wayland");
        // The inspection runs, then wl-copy --clear empties any prior clipboard,
        // then wl-copy places the payload through stdin (never argv).
        REQUIRE(calls.size() == 3);
        CHECK(calls[0].command.executable == "wl-paste");
        CHECK(calls[0].stdin_data.empty());
        CHECK(calls[1].command.executable == "wl-copy");
        REQUIRE(calls[1].command.args.size() == 1);
        CHECK(calls[1].command.args[0] == "--clear");
        CHECK(calls[2].stdin_data == "hello wayland");
        CHECK(calls[2].command.executable == "wl-copy");
        bool payload_in_argv = false;
        for (const std::string& arg : calls[2].command.args) {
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
    int clear_calls = 0;
    std::string content = "user's old text";
    std::string targets = "TARGETS\nTIMESTAMP\nMULTIPLE\nUTF8_STRING\ntext/plain;charset=utf-8";
    bool empty_clipboard = false;
    std::string empty_diagnostic = "No selection";
    std::string user_copy_during_window;  // non-empty: user copies after us

    bool saw_copy_of(const std::string& payload) {
        std::lock_guard<std::mutex> lock(mutex);
        return std::find(copy_stdins.begin(), copy_stdins.end(), payload) !=
               copy_stdins.end();
    }

    void set_content(const std::string& value) {
        std::lock_guard<std::mutex> lock(mutex);
        content = value;
    }

    lwf::process::Runner runner() {
        return [this](const Command& command, const std::string& stdin_data, int) {
            std::lock_guard<std::mutex> lock(mutex);
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            bool is_target_list = false;
            bool is_readback = false;
            bool is_clear = false;
            for (const std::string& arg : command.args) {
                is_target_list |= arg == "--list-types" || arg == "TARGETS";
                is_readback |= arg == "-o" || arg == "--output" || arg == "--no-newline";
                is_clear |= arg == "--clear" || (arg == "-i" && stdin_data.empty());
            }
            if (is_target_list) {
                if (empty_clipboard) {
                    result.exit_code = 1;
                    result.output = empty_diagnostic;
                } else {
                    result.output = targets;
                }
            } else if (is_readback) {
                result.output = content;
            } else if (is_clear) {
                ++clear_calls;
                content.clear();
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

    // Waits up to deadline_ms for at least <count> recorded calls. A toast
    // posted from the restore thread arrives only after the restore delay,
    // and WaitUntilIdleFor alone returns as soon as the worker happens to be
    // idle - possibly before that toast exists.
    bool WaitForCalls(std::size_t count, int deadline_ms) {
        for (int waited = 0; waited < deadline_ms; waited += 25) {
            if (calls().size() >= count) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return calls().size() >= count;
    }

private:
    mutable std::mutex mutex_;
    std::vector<Command> calls_;
};

}  // namespace

TEST_CASE("empty X11 and Wayland clipboards still accept a dictation") {
    {
        ClipboardHarness clip;
        clip.empty_clipboard = true;
        clip.empty_diagnostic = "Error: target TARGETS not available";
        LinuxTextInjector injector;
        injector.SetRunner(clip.runner());

        EnvOverride mode("LWF_INJECT_MODE", "x11");
        FakePath path;
        path.Plant("xclip");

        injector.InjectText("dictated text");
        CHECK(clip.saw_copy_of("dictated text"));
    }
    {
        ClipboardHarness clip;
        clip.empty_clipboard = true;
        clip.empty_diagnostic = "Nothing is copied";
        LinuxTextInjector injector;
        injector.SetRunner(clip.runner());

        EnvOverride mode("LWF_INJECT_MODE", "wayland");
        FakePath path;
        path.Plant("wl-copy");
        path.Plant("wl-paste");

        injector.InjectText("dictated text");
        CHECK(clip.saw_copy_of("dictated text"));
    }
}

TEST_CASE("xsel-only systems fail closed when auto-clear is disabled") {
    ClipboardHarness clip;
    LinuxTextInjector injector;
    injector.SetAutoClearClipboard(false);
    injector.SetRunner(clip.runner());

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xsel");

    bool threw = false;
    try {
        injector.InjectText("dictated text");
    } catch (const InjectionException& error) {
        threw = true;
        CHECK(error.Code() == ErrorCode::ClipboardBusy);
    }
    CHECK(threw);
    CHECK(clip.copy_stdins.empty());
}

TEST_CASE("clipboard target classification permits plain text and rejects rich content") {
    const std::string plain =
        "TARGETS\nTIMESTAMP\nMULTIPLE\nUTF8_STRING\ntext/plain;charset=utf-8";
    CHECK_FALSE(LinuxTextInjector::HasNonTextClipboardTargets(plain));
    CHECK(LinuxTextInjector::HasPlainTextClipboardTarget(plain));
    CHECK_FALSE(LinuxTextInjector::HasNonTextClipboardTargets(""));

    CHECK(LinuxTextInjector::HasNonTextClipboardTargets(
        "TARGETS\nTIMESTAMP\nimage/png\nUTF8_STRING"));
    CHECK(LinuxTextInjector::HasNonTextClipboardTargets("text/html"));
    CHECK(LinuxTextInjector::HasNonTextClipboardTargets("text/uri-list"));

    // Browser / editor text copies include plain text plus rich-text/vendor
    // companions and should not block dictation.
    CHECK_FALSE(LinuxTextInjector::HasNonTextClipboardTargets(
        "text/plain\ntext/plain;charset=utf-8\ntext/html\n"
        "chromium/x-web-custom-data\nchromium/x-internal-source-rfh-token"));
    CHECK_FALSE(LinuxTextInjector::HasNonTextClipboardTargets(
        "text/plain;charset=utf-8\ntext/html\ntext/_moz_htmlcontext\ntext/_moz_htmlinfo"));
    CHECK_FALSE(LinuxTextInjector::HasNonTextClipboardTargets(
        "UTF8_STRING\ntext/html\nvscode-editor-data\nchromium/x-web-custom-data"));

    // Genuine binary/file payloads alongside plain text must still be protected.
    CHECK(LinuxTextInjector::HasNonTextClipboardTargets(
        "text/plain\ntext/html\nimage/png"));
    CHECK(LinuxTextInjector::HasNonTextClipboardTargets(
        "text/plain\ntext/uri-list\nx-special/gnome-copied-files"));
}

TEST_CASE("non-text clipboard is preserved when auto-clear is disabled") {
    ClipboardHarness clip;
    clip.targets = "TARGETS\nTIMESTAMP\nimage/png\n";

    LinuxTextInjector injector;
    injector.SetAutoClearClipboard(false);
    injector.SetRunner(clip.runner());

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    bool threw = false;
    try {
        injector.InjectText("dictated text");
    } catch (const InjectionException& error) {
        threw = true;
        CHECK(error.Code() == ErrorCode::ClipboardBusy);
    }
    CHECK(threw);
    CHECK(clip.copy_stdins.empty());
    CHECK(clip.content == "user's old text");
}

TEST_CASE("clipboard restore leaves a fresh user copy alone (P1-6)") {
    // FR-11: "when the daemon restores a previous clipboard, it does so only
    // if the clipboard still holds the injected text." Restore is deferred for the configured settling window and only runs when
    // the clipboard still contains our dictation. A fresh user copy made in that
    // window must survive.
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
    clip.wait_for_copy("user's old text", 2200);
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
    injector.SetClipboardRestoreDelayMs(250);  // keep the async test bounded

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
    // notice (FR-11 wording). The notice is posted by the restore thread once
    // the restore delay has passed, so it is waited for explicitly; the worker
    // being idle earlier says nothing about it (the copy wait above ends at
    // the same moment the delay does - a race, not a synchronisation).
    REQUIRE(recorder.WaitForCalls(2, 3000));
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

// --- Issue #63: the in-process CLIPBOARD owner path ------------------------
//
// The real owner (os/X11SelectionOwner) is Xlib glue and is not compiled into
// lwf_tests; the injector drives it through the LinuxSelectionOwner seam
// with this fake. A test plays the pasting application (SimulatePasteRequest)
// or a copy made elsewhere (SimulateCopyElsewhere) from any thread, and the
// simulated clipboard below hands the selection over when the restore copy
// runs, as xclip's takeover does through a SelectionClear.

namespace {

// Deterministic time for the paste-observed restore (the RestoreClock
// seam): every sleep advances the clock by exactly its length and fires the
// events scripted for the moments it passes. Single-threaded by
// construction - the tests run the restore inline (SetRestoreAsync(false)).
class FakeClock {
public:
    using Time = std::chrono::steady_clock::time_point;

    LinuxTextInjector::RestoreClock Seam() {
        return {[this] { return start_ + offset_; },
                [this](std::chrono::milliseconds duration) {
                    offset_ += duration;
                    for (Event& event : events_) {
                        if (!event.fired && event.at_ms <= offset_.count()) {
                            event.fired = true;
                            event.action();
                        }
                    }
                }};
    }

    // Runs <action> when the clock passes <elapsed_ms> since the seam was
    // first read (the paste).
    void At(int elapsed_ms, std::function<void()> action) {
        events_.push_back(Event{elapsed_ms, false, std::move(action)});
    }

    int elapsed_ms() const { return static_cast<int>(offset_.count()); }

private:
    struct Event {
        int at_ms;
        bool fired;
        std::function<void()> action;
    };
    const Time start_ = std::chrono::steady_clock::now();
    std::chrono::milliseconds offset_{0};
    std::vector<Event> events_;
};

class FakeSelectionOwner : public LinuxSelectionOwner {
public:
    bool own_result = true;      // Own() fails when false
    bool own_throws = false;     // Own() throws (thread exhaustion)
    bool copy_elsewhere_on_own = false;  // the selection is lost right after Own()
    // What the clipboard holds once Own() returned true: a clipboard manager
    // that took the selection over serves the dictation it fetched.
    std::function<void(const std::string&)> on_own;
    bool released = false;
    std::string owned_text;
    // Time source for the stamps; tests install the FakeClock's so the
    // request and the restore loop share one timeline.
    std::function<std::chrono::steady_clock::time_point()> now;

    bool Own(const std::string& text) override {
        owned_text = text;
        if (own_throws) {
            throw std::runtime_error("resource unavailable try again");
        }
        if (!own_result) {
            return false;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        held_ = true;
        lost_ = false;
        if (copy_elsewhere_on_own) {
            held_ = false;
            lost_ = true;
        }
        if (on_own) {
            on_own(text);
        }
        return true;
    }

    void Release() override {
        released = true;
        const std::lock_guard<std::mutex> lock(mutex_);
        held_ = false;
    }

    RequestStats RequestsServed() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

    bool OwnershipHeld() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return held_;
    }

    bool LostToAnotherClient() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return lost_;
    }

    void SimulatePasteRequest() {
        const std::lock_guard<std::mutex> lock(mutex_);
        stats_.last = now ? now() : std::chrono::steady_clock::now();
        ++stats_.served;
    }

    void SimulateCopyElsewhere() {
        const std::lock_guard<std::mutex> lock(mutex_);
        held_ = false;
        lost_ = true;
    }

private:
    mutable std::mutex mutex_;
    bool held_ = false;
    bool lost_ = false;
    RequestStats stats_;
};

// The P1-6 clipboard harness, extended so that the copy which puts the
// previous text back hands the selection over to the "tool".
lwf::process::Runner HarnessWithTakeover(ClipboardHarness& clip,
                                         const std::shared_ptr<FakeSelectionOwner>& owner) {
    const lwf::process::Runner inner = clip.runner();
    return [inner, owner](const Command& command, const std::string& stdin_data,
                         int timeout_ms) {
        const RunResult result = inner(command, stdin_data, timeout_ms);
        if (stdin_data == "user's old text") {
            owner->SimulateCopyElsewhere();
        }
        return result;
    };
}

}  // namespace

TEST_CASE("in-process clipboard restore follows the paste request instead of the delay (issue #63)") {
    ClipboardHarness clip;
    FakeClock clock;
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    owner->now = clock.Seam().now;
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);
    injector.SetRestoreClock(clock.Seam());
    // A timer-based restore would take the full 10 s; the request is what
    // triggers the restore here.
    injector.SetClipboardRestoreDelayMs(10000);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    // The application asks for the selection 20 ms after the paste went out
    // (the test build has no XTest, so no keystroke is synthesised).
    clock.At(20, [owner] { owner->SimulatePasteRequest(); });
    injector.InjectText("dictated text");

    // The dictation was placed in-process, not through the tool...
    CHECK(owner->owned_text == "dictated text");
    CHECK_FALSE(clip.saw_copy_of("dictated text"));
    // ... and the previous text went back long before the configured delay
    // would have fired - but not right behind the request: the policy's
    // minimum elapsed time pins the moment exactly. (An ignored request runs
    // the clock to the 10 s delay instead.)
    CHECK(clip.saw_copy_of("user's old text"));
    CHECK(clock.elapsed_ms() == lwf::x11sel::kMinElapsedBeforePasteRestoreMs);
    CHECK(clock.elapsed_ms() < 10000);
    CHECK(owner->released);
}

TEST_CASE("in-process clipboard restore waits for the configured delay when nothing requested the selection (issue #63)") {
    ClipboardHarness clip;
    FakeClock clock;
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    owner->now = clock.Seam().now;
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);
    injector.SetRestoreClock(clock.Seam());
    injector.SetClipboardRestoreDelayMs(1000);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    // No request ever comes. Nothing is restored while the delay is still
    // running, up to its very last moment...
    clock.At(999, [&] { CHECK_FALSE(clip.saw_copy_of("user's old text")); });
    injector.InjectText("dictated text");
    // ... and the restore happens exactly at the delay, the moment the timer
    // it replaces fired (the application may have pasted through another
    // clipboard, or the user never pasted).
    CHECK(clock.elapsed_ms() == 1000);
    CHECK(clip.saw_copy_of("user's old text"));
    CHECK(owner->released);
}
namespace {
// Counts the "Clipboard changed; your copy was kept" toast in the recorded
// notifier calls.
int CopyWasKeptToasts(const std::vector<Command>& calls) {
    int hits = 0;
    for (const Command& call : calls) {
        for (const std::string& arg : call.args) {
            hits += arg.find("copy was kept") != std::string::npos ? 1 : 0;
        }
    }
    return hits;
}
}  // namespace

TEST_CASE("in-process clipboard restore keeps a copy made elsewhere (issue #63)") {
    // The selection is lost right after Own() returned and the clipboard
    // holds the user's new text: the timed fallback's readback sees the
    // mismatch, the user's copy wins (FR-11) and the toast says so.
    ClipboardHarness clip;
    FakeClock clock;
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    owner->copy_elsewhere_on_own = true;  // the user copies right after the dictation landed
    owner->on_own = [&clip](const std::string&) { clip.set_content("user's fresh copy"); };
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);
    injector.SetRestoreClock(clock.Seam());
    injector.SetNotifier(&notifier);
    injector.SetClipboardRestoreDelayMs(1000);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");
    path.Plant("notify-send");

    injector.InjectText("dictated text");

    CHECK(owner->owned_text == "dictated text");
    CHECK_FALSE(clip.saw_copy_of("user's old text"));  // the user's copy wins (FR-11)
    CHECK(owner->released);
    // Two toasts: the Ctrl+V hint (no XTest in the test build) and the
    // notice that the user's copy was kept, posted from the notifier worker.
    REQUIRE(recorder.WaitForCalls(2, 3000));
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(CopyWasKeptToasts(recorder.calls()) == 1);
    // Nothing is restored before the configured delay has passed.
    CHECK(clock.elapsed_ms() == 1000);
}

TEST_CASE("in-process clipboard restore falls back to the timed restore when a clipboard manager takes the selection (issue #63)") {
    // Klipper / CopyQ fetch the dictation from the new owner and set
    // themselves as owner; the owner sees a SelectionClear just like the
    // one a user copy causes. The clipboard still holds the dictation, so
    // the previous text must go back after the configured delay and no
    // "your copy was kept" toast may appear.
    ClipboardHarness clip;
    FakeClock clock;
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    owner->copy_elsewhere_on_own = true;  // lost right after Own() returned
    owner->on_own = [&clip](const std::string& text) { clip.set_content(text); };
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);
    injector.SetRestoreClock(clock.Seam());
    injector.SetNotifier(&notifier);
    injector.SetClipboardRestoreDelayMs(1000);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");
    path.Plant("notify-send");

    clock.At(999, [&] { CHECK_FALSE(clip.saw_copy_of("user's old text")); });
    injector.InjectText("dictated text");

    CHECK(owner->owned_text == "dictated text");
    CHECK(clip.saw_copy_of("user's old text"));  // restored through the timed readback
    CHECK(clock.elapsed_ms() == 1000);           // at the configured delay, not before
    CHECK(owner->released);
    // The only toast is the Ctrl+V hint (no XTest in the test build).
    REQUIRE(recorder.WaitForCalls(1, 3000));
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    CHECK(CopyWasKeptToasts(recorder.calls()) == 0);
    CHECK(recorder.calls().size() == 1);
}

TEST_CASE("in-process clipboard path falls back to the tool when the selection cannot be owned (issue #63)") {
    ClipboardHarness clip;
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    owner->own_result = false;
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    injector.InjectText("dictated text");

    CHECK_FALSE(owner->OwnershipHeld());
    // The xclip path ran unchanged: the dictation copy through the tool and
    // the timed readback-and-compare restore.
    CHECK(clip.saw_copy_of("dictated text"));
    CHECK(clip.saw_copy_of("user's old text"));
}

TEST_CASE("in-process clipboard path falls back to the tool when the owner throws (issue #63)") {
    // Own() starting its event thread can throw under thread exhaustion; the
    // injection must degrade to xclip rather than escape as a foreign
    // exception, and the half-created owner must be released.
    ClipboardHarness clip;
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    owner->own_throws = true;
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    injector.InjectText("dictated text");

    CHECK(owner->released);
    CHECK_FALSE(owner->OwnershipHeld());
    CHECK(clip.saw_copy_of("dictated text"));
    CHECK(clip.saw_copy_of("user's old text"));
}

TEST_CASE("an injection with no previous clipboard keeps serving the dictation in-process (issue #63)") {
    ClipboardHarness clip;
    clip.empty_clipboard = true;
    clip.empty_diagnostic = "Error: target TARGETS not available";
    const std::shared_ptr<FakeSelectionOwner> owner = std::make_shared<FakeSelectionOwner>();
    LinuxTextInjector injector;
    injector.SetRunner(HarnessWithTakeover(clip, owner));
    injector.SetSelectionOwnerFactory([owner] { return owner; });
    injector.SetRestoreAsync(false);

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xclip");

    injector.InjectText("dictated text");

    // Nothing to restore: the owner keeps the dictation available for the
    // user's own paste and is not torn down.
    CHECK(owner->owned_text == "dictated text");
    CHECK(owner->OwnershipHeld());
    CHECK_FALSE(owner->released);
    CHECK(clip.copy_stdins.empty());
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
    path.Plant("wl-paste");  // the format inspection runs before any copy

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

    // Same-user focused window: the clipboard path proceeds (format
    // inspection + copy). This also models a terminal window displaying
    // sudo's password prompt; the current UID probe cannot distinguish that
    // state from ordinary use.
    injector.SetFocusedWindowProbe([] { return FocusedWindowOwner::SameUser; });
    injector.InjectText("dictated");
    CHECK(runner_calls == 3);  // wl-paste + wl-copy --clear + wl-copy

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
    CHECK(fresh_calls == 3);  // wl-paste + wl-copy --clear + wl-copy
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

namespace {

class FakePortalBackend final : public LinuxTextInjector::IRemoteDesktopPortalBackend {
public:
    struct KeyCall {
        std::string session_handle;
        int keycode = 0;
        bool pressed = false;
    };

    bool available = true;
    int create_calls = 0;
    int select_calls = 0;
    int start_calls = 0;
    std::vector<KeyCall> key_calls;
    std::vector<std::string> close_calls;

    LinuxTextInjector::PortalResponse create_response{
        true, 0, "/org/freedesktop/portal/desktop/session/1_77/lwf_1", ""};
    LinuxTextInjector::PortalResponse select_response{true, 0, "", ""};
    LinuxTextInjector::PortalResponse start_response{true, 0, "", ""};
    bool fail_v_down = false;

    bool Available() const override { return available; }

    LinuxTextInjector::PortalResponse CreateSession(const std::string&,
                                                    const std::string&) override {
        ++create_calls;
        return create_response;
    }

    LinuxTextInjector::PortalResponse SelectDevices(const std::string&,
                                                    const std::string&) override {
        ++select_calls;
        return select_response;
    }

    LinuxTextInjector::PortalResponse Start(const std::string&,
                                            const std::string&) override {
        ++start_calls;
        return start_response;
    }

    LinuxTextInjector::PortalResponse NotifyKeyboardKeycode(
        const std::string& session_handle, int keycode, bool pressed) override {
        key_calls.push_back(KeyCall{session_handle, keycode, pressed});
        if (fail_v_down && keycode == LinuxTextInjector::kEvdevKeyV && pressed) {
            return LinuxTextInjector::PortalResponse{false, 2, "", "broken pipe"};
        }
        return LinuxTextInjector::PortalResponse{true, 0, "", ""};
    }

    void CloseSession(const std::string& session_handle) override {
        close_calls.push_back(session_handle);
    }
};

// Non-owning wrapper so tests can inspect FakePortalBackend after injector dtor.
class PortalBackendProxy final : public LinuxTextInjector::IRemoteDesktopPortalBackend {
public:
    explicit PortalBackendProxy(FakePortalBackend* target) : target_(target) {}
    bool Available() const override { return target_->Available(); }
    LinuxTextInjector::PortalResponse CreateSession(const std::string& h,
                                                    const std::string& s) override {
        return target_->CreateSession(h, s);
    }
    LinuxTextInjector::PortalResponse SelectDevices(const std::string& sh,
                                                    const std::string& h) override {
        return target_->SelectDevices(sh, h);
    }
    LinuxTextInjector::PortalResponse Start(const std::string& sh,
                                            const std::string& h) override {
        return target_->Start(sh, h);
    }
    LinuxTextInjector::PortalResponse NotifyKeyboardKeycode(
        const std::string& sh, int keycode, bool pressed) override {
        return target_->NotifyKeyboardKeycode(sh, keycode, pressed);
    }
    void CloseSession(const std::string& sh) override { target_->CloseSession(sh); }

private:
    FakePortalBackend* target_;
};

}  // namespace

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

TEST_CASE("wayland portal session handle validation enforces safe paths (IB-82)") {
    CHECK(LinuxTextInjector::IsValidPortalSessionHandle(
        "/org/freedesktop/portal/desktop/session/1_42/lwf_session_1"));

    // Request path (not a session path) must be rejected.
    CHECK_FALSE(LinuxTextInjector::IsValidPortalSessionHandle(
        "/org/freedesktop/portal/desktop/request/1_42/lwf_create_1"));

    // Hostile/malformed characters inside session path must be rejected.
    CHECK_FALSE(LinuxTextInjector::IsValidPortalSessionHandle(
        "/org/freedesktop/portal/desktop/session/1_42/bad;rm"));
    CHECK_FALSE(LinuxTextInjector::IsValidPortalSessionHandle(
        "/org/freedesktop/portal/desktop/session/1_42//double"));
    CHECK_FALSE(LinuxTextInjector::IsValidPortalSessionHandle(
        "/org/freedesktop/portal/desktop/session/"));
    CHECK_FALSE(LinuxTextInjector::IsValidPortalSessionHandle(""));
}

TEST_CASE("portal response denial detection and ydotool command builder (IB-82)") {
    CHECK_FALSE(LinuxTextInjector::IsPortalResponseDenied(0));
    CHECK(LinuxTextInjector::IsPortalResponseDenied(1));  // user cancelled
    CHECK(LinuxTextInjector::IsPortalResponseDenied(2));  // ended/denied

    LinuxTextInjector::PortalResponse ok{true, 0, "", "AccessDenied"};
    CHECK_FALSE(LinuxTextInjector::IsPortalPermissionDenied(ok));

    LinuxTextInjector::PortalResponse cancelled{false, 1, "", ""};
    CHECK(LinuxTextInjector::IsPortalPermissionDenied(cancelled));

    LinuxTextInjector::PortalResponse denied{false, 2, "", ""};
    CHECK(LinuxTextInjector::IsPortalPermissionDenied(denied));

    LinuxTextInjector::PortalResponse error_denied{
        false, 2, "", "org.freedesktop.portal.Error.AccessDenied"};
    CHECK(LinuxTextInjector::IsPortalPermissionDenied(error_denied));

    LinuxTextInjector::PortalResponse transport_fail{
        false, 2, "", "service unavailable"};
    CHECK_FALSE(LinuxTextInjector::IsPortalPermissionDenied(transport_fail));

    const Command ydotool = LinuxTextInjector::BuildYdotoolPasteCommand();
    CHECK(ydotool.executable == "ydotool");
    REQUIRE(ydotool.args.size() == 5);
    CHECK(ydotool.args[0] == "key");
    CHECK(ydotool.args[1] == "29:1");
    CHECK(ydotool.args[2] == "47:1");
    CHECK(ydotool.args[3] == "47:0");
    CHECK(ydotool.args[4] == "29:0");
}

TEST_CASE("wayland portal reuses persistent session across dictations and closes on dtor (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    EnvOverride auto_env("LWF_WAYLAND_AUTO_PASTE", "1");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("ydotool");

    FakePortalBackend portal;
    std::vector<std::string> copy_stdins;
    int ydotool_calls = 0;

    {
        LinuxTextInjector injector;
        injector.SetPortalBackend(std::make_unique<PortalBackendProxy>(&portal));
        injector.SetRunner([&copy_stdins, &ydotool_calls](const Command& command,
                                                          const std::string& stdin_data, int) {
            const bool is_clear = !command.args.empty() && command.args[0] == "--clear";
            if (command.executable == "wl-copy" && !is_clear) {
                copy_stdins.push_back(stdin_data);
            } else if (command.executable == "ydotool") {
                ++ydotool_calls;
            }
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        });

        const std::string multiline = "line one\nline two; $(not-a-shell)\n";
        injector.InjectText(multiline);
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);

        injector.InjectText("second dictation");
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);

        CHECK(portal.close_calls.empty());  // still alive across dictations
    }

    // Session closed cleanly when injector is destroyed.
    REQUIRE(portal.close_calls.size() == 1);
    CHECK(portal.close_calls[0] == "/org/freedesktop/portal/desktop/session/1_77/lwf_1");

    // Session created/selected/started exactly once; 4 key events per dictation.
    CHECK(portal.create_calls == 1);
    CHECK(portal.select_calls == 1);
    CHECK(portal.start_calls == 1);
    CHECK(portal.key_calls.size() == 8);
    CHECK(ydotool_calls == 0);
    REQUIRE(copy_stdins.size() == 2);
    CHECK(copy_stdins[0] == "line one\nline two; $(not-a-shell)\n");
    CHECK(copy_stdins[1] == "second dictation");
}

TEST_CASE("explicit portal denial blocks ydotool fallback and guides user (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("ydotool");
    path.Plant("notify-send");

    for (const std::uint32_t code : {1u, 2u}) {
        CAPTURE(code);
        FakePortalBackend portal;
        portal.start_response = LinuxTextInjector::PortalResponse{false, code, "", ""};

        NotifierRecorder recorder;
        LinuxNotifier notifier(recorder.runner());

        int ydotool_calls = 0;
        {
            LinuxTextInjector injector;
            injector.SetWaylandAutoPaste(true);
            injector.SetNotifier(&notifier);
            injector.SetPortalBackend(std::make_unique<PortalBackendProxy>(&portal));
            injector.SetRunner([&ydotool_calls](const Command& command, const std::string&, int) {
                if (command.executable == "ydotool") {
                    ++ydotool_calls;
                }
                RunResult result;
                result.launched = true;
                result.exit_code = 0;
                return result;
            });

            injector.InjectText("denied paste");
            CHECK(injector.LastOutcome() == InjectionOutcome::ClipboardOnly);
        }

        // SECURITY: explicit denial MUST NOT invoke ydotool (/dev/uinput).
        CHECK(ydotool_calls == 0);
        // Session handle returned by CreateSession is closed on denied Start.
        REQUIRE(portal.close_calls.size() == 1);

        REQUIRE(notifier.WaitUntilIdleFor(3000));
        bool saw_denied = false;
        for (const Command& call : recorder.calls()) {
            for (const std::string& arg : call.args) {
                if (arg.find("portal permission denied") != std::string::npos) {
                    saw_denied = true;
                }
            }
        }
        CHECK(saw_denied);
    }
}

TEST_CASE("invalid session handle and mid-chord failure fall back to ydotool (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("ydotool");

    // Case 1: missing/invalid session_handle -> falls back to ydotool
    {
        FakePortalBackend portal;
        portal.create_response = LinuxTextInjector::PortalResponse{
            true, 0, "/org/freedesktop/portal/desktop/request/1_77/not_a_session", ""};

        int ydotool_calls = 0;
        LinuxTextInjector injector;
        injector.SetWaylandAutoPaste(true);
        injector.SetPortalBackend(std::make_unique<PortalBackendProxy>(&portal));
        injector.SetRunner([&ydotool_calls](const Command& command, const std::string&, int) {
            if (command.executable == "ydotool") {
                ++ydotool_calls;
            }
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        });

        injector.InjectText("invalid handle");
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
        CHECK(ydotool_calls == 1);
        CHECK(portal.select_calls == 0);
        CHECK(portal.start_calls == 0);
    }

    // Case 2: V key-down fails mid-chord -> releases Ctrl, closes session, falls back
    {
        FakePortalBackend portal;
        portal.fail_v_down = true;

        int ydotool_calls = 0;
        LinuxTextInjector injector;
        injector.SetWaylandAutoPaste(true);
        injector.SetPortalBackend(std::make_unique<PortalBackendProxy>(&portal));
        injector.SetRunner([&ydotool_calls](const Command& command, const std::string&, int) {
            if (command.executable == "ydotool") {
                ++ydotool_calls;
            }
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        });

        injector.InjectText("mid-chord drop");
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
        CHECK(ydotool_calls == 1);
        REQUIRE(portal.close_calls.size() == 1);

        bool saw_ctrl_release = false;
        for (const auto& k : portal.key_calls) {
            if (k.keycode == LinuxTextInjector::kEvdevLeftCtrl && !k.pressed) {
                saw_ctrl_release = true;
            }
        }
        CHECK(saw_ctrl_release);
    }
}

TEST_CASE("wayland auto-paste uses ydotool when portal unavailable and clipboard-only when neither exists (IB-82)") {
    EnvOverride mode("LWF_INJECT_MODE", "wayland");

    // Portal absent, ydotool present -> Delivered via ydotool
    {
        FakePath path;
        path.Plant("wl-copy");
    path.Plant("wl-paste");
        path.Plant("ydotool");

        int ydotool_calls = 0;
        LinuxTextInjector injector;
        injector.SetWaylandAutoPaste(true);
        injector.SetPortalBackend(nullptr);
        injector.SetRunner([&ydotool_calls](const Command& command, const std::string&, int) {
            if (command.executable == "ydotool") {
                ++ydotool_calls;
            }
            RunResult result;
            result.launched = true;
            result.exit_code = 0;
            return result;
        });

        injector.InjectText("ydotool only");
        CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
        CHECK(ydotool_calls == 1);
    }

    // Neither portal nor ydotool present -> ClipboardOnly with guidance
    {
        FakePath path;
        path.Plant("wl-copy");
    path.Plant("wl-paste");
        path.Plant("notify-send");

        NotifierRecorder recorder;
        LinuxNotifier notifier(recorder.runner());

        LinuxTextInjector injector;
        injector.SetWaylandAutoPaste(true);
        injector.SetNotifier(&notifier);
        int copy_calls = 0;
        injector.SetRunner([&copy_calls](const Command& command, const std::string&, int) {
            const bool is_clear = !command.args.empty() && command.args[0] == "--clear";
            if (command.executable == "wl-copy" && !is_clear) {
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
}

// --- issue #87: per-application delivery options -------------------------

// The Windows vocabulary minus "insert": the dictation is placed in the
// CLIPBOARD selection only, and Shift+Insert pastes the PRIMARY selection in
// xterm-like terminals and older toolkits, so the chord would paste the
// user's last mouse selection instead of the dictation (review round 1).
TEST_CASE("paste chord parsing accepts ctrl, shift, alt and v and refuses every other token (issue #87)") {
    using Injector = LinuxTextInjector;
    Injector::ParsedPasteChord parsed = Injector::ParsePasteChord("ctrl+shift+v");
    CHECK(parsed.ctrl);
    CHECK(parsed.shift);
    CHECK_FALSE(parsed.alt);
    CHECK_FALSE(parsed.unknown_token);
    CHECK_FALSE(parsed.empty);
    parsed = Injector::ParsePasteChord("Shift+Insert");
    CHECK(parsed.shift);
    CHECK(parsed.unknown_token);
    parsed = Injector::ParsePasteChord("ctrl+alt+v");
    CHECK(parsed.ctrl);
    CHECK(parsed.alt);
    CHECK_FALSE(parsed.unknown_token);
    parsed = Injector::ParsePasteChord("v");
    CHECK_FALSE(parsed.unknown_token);
    parsed = Injector::ParsePasteChord("super+v");
    CHECK(parsed.unknown_token);
    parsed = Injector::ParsePasteChord("ctrl+");
    CHECK(parsed.unknown_token);
    parsed = Injector::ParsePasteChord("");
    CHECK(parsed.empty);
}

TEST_CASE("the paste chord falls back to the terminal-aware default without a usable profile chord (issue #87)") {
    using Injector = LinuxTextInjector;
    CHECK(Injector::ResolvePasteChord("", false) == "ctrl+v");
    CHECK(Injector::ResolvePasteChord("", true) == "ctrl+shift+v");
    CHECK(Injector::ResolvePasteChord("bogus+v", true) == "ctrl+shift+v");
    // Not pressable on Linux: the dictation is never placed in PRIMARY.
    CHECK(Injector::ResolvePasteChord("shift+insert", true) == "ctrl+shift+v");
    CHECK(Injector::ResolvePasteChord("shift+insert", false) == "ctrl+v");
    CHECK(Injector::ResolvePasteChord("ctrl+v", true) == "ctrl+v");
}

TEST_CASE("a profile's newline policy joins lines before delivery and the paste hint names the chord (issue #87)") {
    ClipboardHarness clip;
    clip.empty_clipboard = true;
    NotifierRecorder recorder;
    LinuxNotifier notifier(recorder.runner());

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    injector.SetNotifier(&notifier);
    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.join_lines = true;
        options.paste_chord = "ctrl+shift+v";
        return options;
    });

    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    path.Plant("notify-send");

    injector.InjectText("first line\nsecond line");
    CHECK(clip.saw_copy_of("first line second line"));
    CHECK_FALSE(clip.saw_copy_of("first line\nsecond line"));
    REQUIRE(recorder.WaitForCalls(1, 3000));
    REQUIRE(notifier.WaitUntilIdleFor(3000));
    bool hint = false;
    for (const Command& call : recorder.calls()) {
        for (const std::string& arg : call.args) {
            hint |= arg.find("Press Ctrl+Shift+V to paste") != std::string::npos;
        }
    }
    CHECK(hint);
}

TEST_CASE("without a newline policy line breaks are delivered as text (issue #87)") {
    ClipboardHarness clip;
    clip.empty_clipboard = true;
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());
    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");
    injector.InjectText("first line\nsecond line");
    CHECK(clip.saw_copy_of("first line\nsecond line"));
}

TEST_CASE("default auto-clear clears non-text clipboard and injects dictated text") {
    ClipboardHarness clip;
    clip.targets = "image/png\n";
    clip.content = "<binary png>";

    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());

    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");

    CHECK_NOTHROW(injector.InjectText("hello after screenshot"));
    CHECK(clip.clear_calls == 1);
    CHECK(clip.saw_copy_of("hello after screenshot"));
    CHECK(clip.content == "hello after screenshot");
}

TEST_CASE("default auto-clear recovers when clipboard format inspection times out or fails to launch") {
    LinuxTextInjector injector;
    std::vector<Command> commands;
    injector.SetRunner([&](const Command& cmd, const std::string& stdin_data, int) {
        commands.push_back(cmd);
        RunResult r;
        if (cmd.executable == "wl-paste") {
            r.launched = false;
            r.timed_out = true;
            r.error = "timed out";
            return r;
        }
        r.launched = true;
        r.exit_code = 0;
        (void)stdin_data;
        return r;
    });

    EnvOverride mode("LWF_INJECT_MODE", "wayland");
    FakePath path;
    path.Plant("wl-copy");
    path.Plant("wl-paste");

    CHECK_NOTHROW(injector.InjectText("hello after timeout"));
    REQUIRE(commands.size() == 3);
    CHECK(commands[0].executable == "wl-paste");
    CHECK(commands[1].executable == "wl-copy");
    REQUIRE(commands[1].args.size() == 1);
    CHECK(commands[1].args[0] == "--clear");
    CHECK(commands[2].executable == "wl-copy");
}

TEST_CASE("default auto-clear works on xsel-only systems without format inspection") {
    ClipboardHarness clip;
    LinuxTextInjector injector;
    injector.SetRunner(clip.runner());

    EnvOverride mode("LWF_INJECT_MODE", "x11");
    FakePath path;
    path.Plant("xsel");

    CHECK_NOTHROW(injector.InjectText("hello xsel"));
    CHECK(clip.clear_calls == 1);
    CHECK(clip.saw_copy_of("hello xsel"));
}
