/* UP-N2 evidence probe (learn-mode lockup): drives the REAL
 * LinuxHotkeyListener under Xvfb and verifies the two exits that were
 * missing at HEAD (the only exit was a non-modifier KeyPress):
 *
 *   A. Escape must CANCEL learn mode - at HEAD Escape was CAPTURED as the
 *      new binding instead (learned1 = "Escape");
 *   B. an abandoned session (user pressing only modifiers / hesitating)
 *      must auto-cancel at the 10 s deadline - at HEAD the keyboard stayed
 *      swallowed FOREVER (after_deadline_ctrl = 0 events) and the next
 *      non-modifier tap was force-captured as the binding ("A");
 *   C. after a cancelled session the chord grabs still work: a Ctrl+Win
 *      hold (the code-default PTT chord) emits PttPress/PttRelease through
 *      PollEvent, so "restore the normal grabs" is real.
 *
 * Observability follows the P1-2 escape-scope probe: this probe selects key
 * events on the root window (no window manager under Xvfb: ungrabged key
 * events land there). While the listener holds the learn-mode XGrabKeyboard,
 * taps are swallowed (0 events); after the session ends they arrive (2:
 * press + release). Phase A uses a Ctrl tap as the safe "still learning"
 * probe because modifier-only taps never end the session in EITHER build.
 * The Escape tap is the exception: its PRESS is swallowed by the learn grab
 * (that is what cancels the session), so only its release can reach the root,
 * and only once the grab is really gone (0-1 events, not 2).
 *
 * Build (in-tree core + sysroot X11/Xtst):
 *   g++ -std=c++17 -I<src> -I<sysroot>/usr/include \
 *     -I<build>/_deps/json-src/single_include learn_lockup_probe.cpp \
 *     src/os/LinuxHotkeyListener.cpp src/os/LinuxKeysym.cpp \
 *     src/core/HotkeyTracker.cpp src/core/HotkeyBinding.cpp \
 *     src/core/SettingsStore.cpp src/core/PathResolver.cpp \
 *     src/core/Log.cpp src/os/DataDir.cpp \
 *     -L<sysroot>/usr/lib/x86_64-linux-gnu -lX11 -lXtst -o learn_lockup_probe
 */
#include "core/HotkeyBinding.h"
#include "os/LinuxHotkeyListener.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace {

int TapAndCount(Display* dpy, KeyCode key, int settle_ms) {
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, key, True, 0);
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, key, False, 0);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(settle_ms));
    int seen = 0;
    while (XPending(dpy) > 0) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if ((ev.type == KeyPress || ev.type == KeyRelease) && ev.xkey.keycode == key) {
            ++seen;
        }
    }
    return seen;
}

int DrainEngineEvents(LinuxHotkeyListener& hotkey, std::string& joined) {
    int count = 0;
    EngineEvent event;
    while (hotkey.PollEvent(event)) {
        ++count;
        if (!joined.empty()) {
            joined += ",";
        }
        switch (event.type) {
            case EngineEventType::PttPress: joined += "PttPress"; break;
            case EngineEventType::PttRelease: joined += "PttRelease"; break;
            case EngineEventType::Toggle: joined += "Toggle"; break;
            case EngineEventType::Cancel: joined += "Cancel"; break;
            case EngineEventType::CommandMode: joined += "CommandMode"; break;
            case EngineEventType::PasteLast: joined += "PasteLast"; break;
            case EngineEventType::Quit: joined += "Quit"; break;
        }
    }
    return count;
}

}  // namespace

int main() {
    Display* dpy = XOpenDisplay(nullptr);
    if (dpy == nullptr) {
        std::fprintf(stderr, "probe: cannot open display\n");
        return 2;
    }
    const KeyCode esc = XKeysymToKeycode(dpy, XK_Escape);
    const KeyCode a = XKeysymToKeycode(dpy, XK_a);
    const KeyCode ctrl = XKeysymToKeycode(dpy, XK_Control_L);
    const KeyCode win = XKeysymToKeycode(dpy, XK_Super_L);
    if (esc == 0 || a == 0 || ctrl == 0 || win == 0) {
        std::fprintf(stderr, "probe: missing keycode\n");
        return 2;
    }
    XSelectInput(dpy, DefaultRootWindow(dpy), KeyPressMask | KeyReleaseMask);
    XSync(dpy, False);

    const auto ptt = HotkeyBinding::Parse("Ctrl+Win", BindingRole::PushToTalk);
    if (!ptt.has_value()) {
        std::fprintf(stderr, "probe: cannot parse the PTT chord\n");
        return 2;
    }
    HotkeyTracker::Options options;
    LinuxHotkeyListener hotkey({*ptt}, options);
    hotkey.Start();
    if (!hotkey.HookInstalled()) {
        std::fprintf(stderr, "probe: hotkey grabs not installed\n");
        return 2;
    }

    /* ---- A: Escape must cancel, never become the binding ---- */
    hotkey.BeginLearnMode();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int swallowed_ctrl_during_learn = TapAndCount(dpy, ctrl, 200);
    const int swallowed_escape_tap = TapAndCount(dpy, esc, 200);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int released_after_escape = TapAndCount(dpy, a, 200);
    std::string learned1;
    const bool captured_escape = hotkey.TryTakeLearnedBinding(learned1);
    std::printf("A swallowed_ctrl_during_learn=%d (0 expected in both builds)\n",
                swallowed_ctrl_during_learn);
    std::printf("A swallowed_escape_tap=%d (0-1 expected in both builds: the press is\n"
                "swallowed by the learn grab and cancels; only the release can land)\n",
                swallowed_escape_tap);
    std::printf("A released_after_escape=%d (2 expected in both builds: learn ended)\n",
                released_after_escape);
    std::printf("A binding_after_escape=%s (none expected; HEAD captured \"Escape\")\n",
                captured_escape ? learned1.c_str() : "none");

    /* ---- B: the 10 s deadline must auto-cancel an abandoned session ---- */
    hotkey.BeginLearnMode();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int swallowed_before_deadline = TapAndCount(dpy, ctrl, 200);
    /* Nothing but a modifier tap for 11 s: past the 10 s deadline. At HEAD
     * a modifier tap never exits learn mode, so the keyboard stayed
     * swallowed forever - the lockup. */
    std::this_thread::sleep_for(std::chrono::seconds(11));
    const int released_after_deadline = TapAndCount(dpy, ctrl, 200);
    const int final_tap = TapAndCount(dpy, a, 200);
    std::string learned2;
    const bool captured_after_deadline = hotkey.TryTakeLearnedBinding(learned2);
    std::printf("B swallowed_before_deadline=%d (0 expected in both builds)\n",
                swallowed_before_deadline);
    std::printf("B released_after_deadline=%d (2 expected; HEAD: 0 = forever lockup)\n",
                released_after_deadline);
    std::printf("B final_tap_after_deadline=%d (2 expected; HEAD captured it as the binding)\n",
                final_tap);
    std::printf("B binding_after_deadline=%s (none expected)\n",
                captured_after_deadline ? learned2.c_str() : "none");

    /* ---- C: the chord grabs still work after the cancelled sessions ---- */
    std::string events_baseline;
    (void)DrainEngineEvents(hotkey, events_baseline);
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, win, True, 0);  /* Win first: press never grabbed */
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, ctrl, True, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, ctrl, False, 0);
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, win, False, 0);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::string during;
    const int hold_events = DrainEngineEvents(hotkey, during);
    std::printf("C ptt_hold_events=%d [%s] (PttPress,PttRelease expected: grabs "
                "restored after the cancels)\n",
                hold_events, during.c_str());

    hotkey.Stop();
    XCloseDisplay(dpy);
    return 0;
}
