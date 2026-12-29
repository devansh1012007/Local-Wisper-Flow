// Issue #87: the X11 glue behind per-app profiles, exercised against a real X
// server (Xvfb is enough): the focused window's WM_CLASS read and the XTest
// paste chord. Without a display every case reports the skip and passes, so
// headless CI stays green; run with DISPLAY set to execute them.
#include <doctest/doctest.h>
#include "test_env.h"

#include "os/ActiveWindow.h"
#include "os/LinuxTextInjector.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace {

int g_x_errors = 0;

int RecordXError(Display*, XErrorEvent*) {
    ++g_x_errors;
    return 0;
}

class XServer {
public:
    XServer() : display(XOpenDisplay(nullptr)) {}
    ~XServer() {
        if (display != nullptr) {
            XCloseDisplay(display);
        }
    }
    XServer(const XServer&) = delete;
    XServer& operator=(const XServer&) = delete;
    Display* display;
};

// A mapped top-level window with a WM_CLASS that collects the key events
// the server delivers to it while it has focus.
class TestWindow {
public:
    TestWindow(Display* display, const char* instance, const char* window_class)
        : display_(display), window_(XCreateSimpleWindow(display, DefaultRootWindow(display), 0,
                                                         0, 200, 100, 0, 0, 0)) {
        XClassHint hint{};
        hint.res_name = const_cast<char*>(instance);
        hint.res_class = const_cast<char*>(window_class);
        XSetClassHint(display, window_, &hint);
        XSelectInput(display, window_, KeyPressMask | KeyReleaseMask);
        XMapWindow(display, window_);
    }
    ~TestWindow() { XDestroyWindow(display_, window_); }
    TestWindow(const TestWindow&) = delete;
    TestWindow& operator=(const TestWindow&) = delete;

    // Input focus needs a viewable window: the map request is synced first
    // (no window manager runs under Xvfb, so the window is viewable at once).
    void Focus() {
        XSync(display_, False);
        XSetInputFocus(display_, window_, RevertToParent, CurrentTime);
        XSync(display_, False);
        XEvent event;
        while (XCheckMaskEvent(display_, KeyPressMask | KeyReleaseMask, &event) != 0) {
            // Drop events from an earlier focus before this window's turn.
        }
    }

private:
    Display* display_;
    Window window_;
};

// The keysyms of every key press the focused window received, in order,
// once no further event arrives for a round.
std::vector<KeySym> PressedKeys(Display* display) {
    std::vector<KeySym> keys;
    for (int round = 0; round < 20; ++round) {
        ::usleep(20000);
        XSync(display, False);
        const std::size_t before = keys.size();
        while (XPending(display) > 0) {
            XEvent event;
            XNextEvent(display, &event);
            if (event.type == KeyPress) {
                keys.push_back(XLookupKeysym(&event.xkey, 0));
            }
        }
        if (!keys.empty() && keys.size() == before) {
            break;
        }
    }
    return keys;
}

// A fake xclip on PATH: the injector needs a clipboard tool to exist before
// it reaches the paste step; the runner below intercepts the calls.
class FakeXclip {
public:
    FakeXclip() : dir_(std::filesystem::temp_directory_path() / "lwf-x11-fake-bin") {
        std::filesystem::create_directories(dir_);
        old_path_ = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
        lwf_test::SetEnv("PATH", (dir_.string() + ":" + old_path_).c_str());
        const std::filesystem::path script = dir_ / "xclip";
        std::ofstream(script) << "#!/bin/sh\nexit 0\n";
        std::filesystem::permissions(script, std::filesystem::perms::owner_exec |
                                                 std::filesystem::perms::owner_read);
    }
    ~FakeXclip() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        lwf_test::SetEnv("PATH", old_path_.c_str());
    }

private:
    std::filesystem::path dir_;
    std::string old_path_;
};

lwf::process::RunResult EmptyClipboard(const lwf::process::Command&, const std::string&, int) {
    lwf::process::RunResult result;
    result.launched = true;
    result.exit_code = 0;
    return result;
}

bool RequiresDisplay(const XServer& x) {
    if (x.display != nullptr) {
        return false;
    }
    MESSAGE("active window X11 cases skipped: DISPLAY is not set (run under Xvfb)");
    return true;
}

}  // namespace

TEST_CASE("the active window reads WM_CLASS instance and class of the focused window on X11 (issue #87)") {
    XServer x;
    if (RequiresDisplay(x)) {
        return;
    }
    XSetErrorHandler(&RecordXError);
    g_x_errors = 0;
    lwf_test::UnsetEnv("WAYLAND_DISPLAY");
    IActiveWindow* active = CreateActiveWindow();

    TestWindow app(x.display, "lwf-instance", "Lwf-Class");
    app.Focus();
    ActiveWindowInfo info = active->Get();
    CHECK(info.process_name == "lwf-instance Lwf-Class");
    CHECK(info.window_title.empty());

    // No focused window: the window is unknown, which the resolver maps to
    // its default profile.
    XSetInputFocus(x.display, PointerRoot, RevertToPointerRoot, CurrentTime);
    XSync(x.display, False);
    CHECK(active->Get().process_name.empty());

    // A Wayland session keeps the active window unknown by design.
    lwf_test::SetEnv("WAYLAND_DISPLAY", "wayland-0");
    app.Focus();
    CHECK(active->Get().process_name.empty());
    lwf_test::UnsetEnv("WAYLAND_DISPLAY");

    CHECK(g_x_errors == 0);
}

TEST_CASE("the paste chord follows the profile, else the terminal class, on a real X server (issue #87)") {
    XServer x;
    if (RequiresDisplay(x)) {
        return;
    }
    XSetErrorHandler(&RecordXError);
    g_x_errors = 0;
    lwf_test::UnsetEnv("WAYLAND_DISPLAY");
    lwf_test::SetEnv("LWF_INJECT_MODE", "x11");
    FakeXclip xclip;

    LinuxTextInjector injector;
    injector.SetSelectionOwnerFactory({});
    injector.SetRunner(&EmptyClipboard);

    // A terminal-class window gets Ctrl+Shift+V, a chat window Ctrl+V - the
    // injector's own default that the pre-profile behavior already had.
    TestWindow chat(x.display, "slack", "Slack");
    chat.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    CHECK(PressedKeys(x.display) == std::vector<KeySym>{XK_Control_L, XK_v});

    TestWindow terminal(x.display, "kitty", "kitty");
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(PressedKeys(x.display) == std::vector<KeySym>{XK_Control_L, XK_Shift_L, XK_v});

    // A profile chord replaces the terminal default, whatever the class.
    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.paste_chord = "ctrl+v";
        return options;
    });
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(PressedKeys(x.display) == std::vector<KeySym>{XK_Control_L, XK_v});

    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.paste_chord = "shift+insert";
        return options;
    });
    chat.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(PressedKeys(x.display) == std::vector<KeySym>{XK_Shift_L, XK_Insert});

    // An unusable chord falls back to the terminal-aware default.
    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.paste_chord = "super+v";
        return options;
    });
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(PressedKeys(x.display) == std::vector<KeySym>{XK_Control_L, XK_Shift_L, XK_v});

    CHECK(g_x_errors == 0);
}
