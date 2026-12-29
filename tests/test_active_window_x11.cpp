// Issue #87: the X11 glue behind per-app profiles, exercised against a real X
// server (Xvfb is enough): the focused window's WM_CLASS read and the XTest
// paste chord. Without a display the server-dependent cases report the skip
// and pass (the pinned doctest, 2.4.12, has no runtime SKIP macro), so
// headless CI stays green; run with DISPLAY set to execute them. The
// no-display case needs no server and always runs.
#include <doctest/doctest.h>
#include "test_env.h"

#include "os/ActiveWindow.h"
#include "os/LinuxAppProfiles.h"
#include "os/LinuxTextInjector.h"

#include <X11/Xatom.h>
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

// Sets (or, with nullptr, unsets) an environment variable for a scope and
// puts back the prior value - or its absence - afterwards, so one case's
// session setup never leaks into the next.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : name_(name) {
        const char* old = std::getenv(name);
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        if (value != nullptr) {
            lwf_test::SetEnv(name, value);
        } else {
            lwf_test::UnsetEnv(name);
        }
    }
    ~ScopedEnv() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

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

// Input focus needs a viewable window: the map request is synced first (no
// window manager runs under Xvfb, so the window is viewable at once). Events
// left over from an earlier focus are dropped.
void FocusWindow(Display* display, Window window) {
    XSync(display, False);
    XSetInputFocus(display, window, RevertToParent, CurrentTime);
    XSync(display, False);
    XEvent event;
    while (XCheckMaskEvent(display, KeyPressMask | KeyReleaseMask, &event) != 0) {
        // Drop events from an earlier focus before this window's turn.
    }
}

// A mapped top-level window with a WM_CLASS that collects the key events
// the server delivers to it while it (or a subwindow of it) has focus.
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

    Window handle() const { return window_; }

    // A mapped subwindow without a WM_CLASS of its own, so focus can sit on
    // it while the class lives on an ancestor.
    Window AddChild() {
        const Window child = XCreateSimpleWindow(display_, window_, 0, 0, 40, 20, 0, 0, 0);
        XMapWindow(display_, child);
        return child;
    }

    void Focus() { FocusWindow(display_, window_); }

private:
    Display* display_;
    Window window_;
};

// Every key press and release the focused window received, in order, as
// "+Control_L" / "-Control_L", once no further event arrives for a round.
// Presses before releases in the chord's modifier order, and each release
// the reverse of its press, are what "no modifier left held" means here.
std::vector<std::string> KeyEvents(Display* display) {
    std::vector<std::string> events;
    for (int round = 0; round < 20; ++round) {
        ::usleep(20000);
        XSync(display, False);
        const std::size_t before = events.size();
        while (XPending(display) > 0) {
            XEvent event;
            XNextEvent(display, &event);
            if (event.type == KeyPress || event.type == KeyRelease) {
                const char* name = XKeysymToString(XLookupKeysym(&event.xkey, 0));
                events.push_back(std::string(event.type == KeyPress ? "+" : "-") +
                                 (name != nullptr ? name : "?"));
            }
        }
        if (!events.empty() && events.size() == before) {
            break;
        }
    }
    return events;
}

// A fake xclip on PATH: the injector needs a clipboard tool to exist before
// it reaches the paste step; the runner below intercepts the calls.
class FakeXclip {
public:
    FakeXclip() : dir_(std::filesystem::path(lwf_test::TempPath("x11-fake-bin"))) {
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

// Points the window manager's _NET_ACTIVE_WINDOW at <window>.
void SetNetActiveWindow(Display* display, Window window) {
    const Atom atom = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
    XChangeProperty(display, DefaultRootWindow(display), atom, XA_WINDOW, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(&window), 1);
    XSync(display, False);
}

void ClearNetActiveWindow(Display* display) {
    const Atom atom = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
    XDeleteProperty(display, DefaultRootWindow(display), atom);
    XSync(display, False);
}

}  // namespace

// The headless path every CI run takes: XOpenDisplay fails, the window is
// unknown and the resolver maps it to its default profile. Needs no server,
// so it runs - and asserts - with or without one.
TEST_CASE("the active window is unknown without a display (issue #87)") {
    ScopedEnv no_display("DISPLAY", nullptr);
    ScopedEnv no_wayland("WAYLAND_DISPLAY", nullptr);
    IActiveWindow* active = CreateActiveWindow();
    const ActiveWindowInfo info = active->Get();
    CHECK(info.process_name.empty());
    CHECK(info.window_title.empty());
}

TEST_CASE("the active window reads WM_CLASS instance and class of the focused window on X11 (issue #87)") {
    XServer x;
    if (RequiresDisplay(x)) {
        return;
    }
    XSetErrorHandler(&RecordXError);
    g_x_errors = 0;
    ScopedEnv no_wayland("WAYLAND_DISPLAY", nullptr);
    IActiveWindow* active = CreateActiveWindow();

    TestWindow app(x.display, "lwf-instance", "Lwf-Class");
    app.Focus();
    ActiveWindowInfo info = active->Get();
    CHECK(info.process_name == "lwf-instance Lwf-Class");
    CHECK(info.window_title.empty());

    // Focus on a subwindow: the class lives on an ancestor, and the read
    // walks up to it (the shape every real toolkit's window tree has).
    FocusWindow(x.display, app.AddChild());
    CHECK(active->Get().process_name == "lwf-instance Lwf-Class");

    // No focused window: the window is unknown, which the resolver maps to
    // its default profile.
    XSetInputFocus(x.display, PointerRoot, RevertToPointerRoot, CurrentTime);
    XSync(x.display, False);
    CHECK(active->Get().process_name.empty());

    // The window manager's _NET_ACTIVE_WINDOW names the window while the
    // server's own focus says nothing (the primary path on every EWMH
    // desktop)...
    SetNetActiveWindow(x.display, app.handle());
    CHECK(active->Get().process_name == "lwf-instance Lwf-Class");

    // ...and it takes precedence over a different window's input focus.
    TestWindow other(x.display, "other-instance", "Other-Class");
    other.Focus();
    CHECK(active->Get().process_name == "lwf-instance Lwf-Class");
    ClearNetActiveWindow(x.display);
    CHECK(active->Get().process_name == "other-instance Other-Class");

    // A stale _NET_ACTIVE_WINDOW (the named window died before the daemon
    // read it): the window is unknown, and the dead window's BadWindow is
    // taken by the daemon's own trap - none reaches the handler below it.
    {
        TestWindow dead(x.display, "dead-instance", "Dead-Class");
        SetNetActiveWindow(x.display, dead.handle());
        XSetInputFocus(x.display, PointerRoot, RevertToPointerRoot, CurrentTime);
        XSync(x.display, False);
        CHECK(active->Get().process_name == "dead-instance Dead-Class");
    }
    XSync(x.display, False);
    CHECK(active->Get().process_name.empty());
    ClearNetActiveWindow(x.display);

    // A Wayland session keeps the active window unknown by design.
    {
        ScopedEnv wayland("WAYLAND_DISPLAY", "wayland-0");
        app.Focus();
        CHECK(active->Get().process_name.empty());
    }

    CHECK(g_x_errors == 0);
}

TEST_CASE("the paste chord follows the profile, else the terminal class, on a real X server (issue #87)") {
    XServer x;
    if (RequiresDisplay(x)) {
        return;
    }
    XSetErrorHandler(&RecordXError);
    g_x_errors = 0;
    ScopedEnv no_wayland("WAYLAND_DISPLAY", nullptr);
    ScopedEnv x11_mode("LWF_INJECT_MODE", "x11");
    FakeXclip xclip;

    LinuxTextInjector injector;
    injector.SetSelectionOwnerFactory({});
    injector.SetRunner(&EmptyClipboard);

    // Modifiers are pressed in ctrl/shift/alt order before the key and
    // released in reverse order after it.
    const std::vector<std::string> ctrl_v = {"+Control_L", "+v", "-v", "-Control_L"};
    const std::vector<std::string> ctrl_shift_v = {"+Control_L", "+Shift_L", "+v", "-v", "-Shift_L",
                                                   "-Control_L"};

    // A terminal-class window gets Ctrl+Shift+V, a chat window Ctrl+V - the
    // injector's own default that the pre-profile behavior already had.
    TestWindow chat(x.display, "slack", "Slack");
    chat.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    CHECK(KeyEvents(x.display) == ctrl_v);

    TestWindow terminal(x.display, "kitty", "kitty");
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(KeyEvents(x.display) == ctrl_shift_v);

    // A profile that omits paste_chord passes no chord: the terminal-aware
    // default stands, exactly as without a profile (review round 1).
    AppProfile minimal;
    minimal.name = "terminal";
    minimal.use_llm = false;
    injector.SetInjectionOptionsProvider(
        [&minimal] { return lwf::linuxprofiles::InjectionOptionsFor(minimal, true); });
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(injector.LastOutcome() == InjectionOutcome::Delivered);
    CHECK(KeyEvents(x.display) == ctrl_shift_v);

    // A written chord replaces the terminal default, whatever the class.
    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.paste_chord = "ctrl+v";
        return options;
    });
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(KeyEvents(x.display) == ctrl_v);

    // shift+insert is not pressable on Linux (the dictation is placed in
    // CLIPBOARD only, while Shift+Insert pastes PRIMARY in xterm-like
    // terminals): it falls back to the terminal-aware default.
    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.paste_chord = "shift+insert";
        return options;
    });
    chat.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(KeyEvents(x.display) == ctrl_v);
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(KeyEvents(x.display) == ctrl_shift_v);

    // An unusable chord falls back to the terminal-aware default.
    injector.SetInjectionOptionsProvider([] {
        LinuxTextInjector::InjectionOptions options;
        options.paste_chord = "super+v";
        return options;
    });
    terminal.Focus();
    injector.InjectText("first line\nsecond line");
    CHECK(KeyEvents(x.display) == ctrl_shift_v);

    CHECK(g_x_errors == 0);
}
