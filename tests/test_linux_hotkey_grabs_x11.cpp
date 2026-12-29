// Issue #85: the real X11 grab tests - LinuxHotkeyListener against a live X
// server (Xvfb in CI and in the sandbox gates). lwf_tests is built without
// LWF_HAVE_X11 (LinuxHotkeyListener.cpp is not in it), so everything the
// "Test Chord" row relies on - GrabsFor / PublishGrabState, the re-grab
// generation, the cancel chord's D-6 grab, the chord synthesis that feeds
// the one-shot test session - was compile-checked only before this target
// existed (review round 1, required test 1).
//
// Display handling: the target is registered with SKIP_RETURN_CODE 77 and
// main() exits 77 when no X server is reachable (DISPLAY unset - the CI
// legs have no X server), so ctest reports it as "Not Run" there and never
// as a failure. With a display, every case talks to the real server: grabs
// are verified from a SECOND X connection (a conflicting grab is the
// server's own BadAccess), and chords are synthesized with XTest, which go
// through the server's normal grab processing exactly like a real key press.
//
// The keyboard model follows tests/test_linux_hotkey_x11.cpp (the pure
// synthesis/tracker seam); here the real listener replaces the model.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "os/LinuxHotkeyListener.h"
#include "os/LinuxHotkeyRules.h"
#include "test_env.h"

// Xlib.h defines `Status` as a macro (`#define Status int`), so the token
// ChordTestSession::Status cannot be written once it is included; the alias
// is declared before the X11 headers, in the order every TU that mixes the
// two must keep (the project headers first).
using TestStatus = lwf::linuxplatform::hotkey::ChordTestSession::Status;

#include "os/X11ErrorTrap.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

// <X11/keysym.h> defines XK_* as MACROS, which would rewrite the
// lwf::linuxkeys constants of the same names; local spellings instead
// (the same pin the listener TU uses for its escape keysym).
constexpr std::uint32_t kKeysymK = 0x4b;       // kKeysymK
constexpr std::uint32_t kKeysymCtrlL = 0xffe3;  // kKeysymCtrlL
constexpr std::uint32_t kKeysymEscape = 0xff1b;  // kKeysymEscape
constexpr std::uint32_t kKeysymF1 = 0xffbe;    // XK_F1
static_assert(kKeysymEscape == XK_Escape, "escape keysym pin drifted");
static_assert(kKeysymCtrlL == XK_Control_L, "control keysym pin drifted");
static_assert(kKeysymK == XK_K, "K keysym pin drifted");

constexpr unsigned int kLockMasks = kX11LockMask | kX11Mod2Mask;

Binding Chord(const char* text, BindingRole role) {
    const auto parsed = HotkeyBinding::Parse(text, role);
    REQUIRE_MESSAGE(parsed.has_value(), text);
    return *parsed;
}

// The listener names its grabs with the chord's STORED label
// (HotkeyBinding::Serialize sorts the key names, so Ctrl+K is "0x4b+Ctrl");
// the daemon looks the plan up through the same BindingGrabName.
std::string GrabName(const char* text, BindingRole role) {
    return lwf::linuxplatform::hotkey::BindingGrabName(Chord(text, role));
}

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The error trap of a test-owned X connection: the server's answer to a
// grab request is asynchronous (BadAccess = another client owns the key),
// so every probe grab runs inside the shared trap guard
// (os/X11ErrorTrap.h) exactly like the listener's own bursts - the two
// trap users never clobber each other's handler.
std::atomic<bool> g_probe_bad_access{false};
std::atomic<bool> g_probe_other_error{false};

int ProbeErrorHandler(Display* display, XErrorEvent* event) {
    if (lwf::x11trap::X11ErrorTrap::OwnsDisplay(&ProbeErrorHandler, display)) {
        if (event->error_code == BadAccess) {
            g_probe_bad_access.store(true);
        } else {
            g_probe_other_error.store(true);
        }
        return 0;
    }
    return lwf::x11trap::X11ErrorTrap::Delegate(&ProbeErrorHandler, display, event);
}

// The sandbox's Xvfb resets roughly one new connection in a hundred under
// connect/disconnect churn (XOpenDisplay fails with ECONNRESET; measured
// with 400 back-to-back opens). That is the server, not the code under test
// - the listener itself answers a refused display with an honest Start
// failure - so the test's own connection setup may retry it, bounded.
constexpr int kConnectAttempts = 20;

Display* OpenDisplayWithRetry() {
    for (int attempt = 0; attempt < kConnectAttempts; ++attempt) {
        Display* display = XOpenDisplay(nullptr);
        if (display != nullptr) {
            return display;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return nullptr;
}

// The skip decision gets the same bounded retry as every other connection in
// this file. A single XOpenDisplay can land in one of the server's reset
// bursts, and a false SKIP exits 77 - ctest then shows "Not Run" for the only
// real-grab target inside a green run. The probe still goes through the
// listener's static so XInitThreads and the fatal I/O handler run before the
// first connection, exactly as the listener itself will use it.
bool DisplayAvailableWithRetry() {
    for (int attempt = 0; attempt < kConnectAttempts; ++attempt) {
        if (LinuxHotkeyListener::DisplayAvailable()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}

// Starts the listener; a refused display (the same transient server reset)
// is retried like the test's own connections, every other Start failure is
// real and propagates.
void StartListener(LinuxHotkeyListener& listener) {
    for (int attempt = 0;; ++attempt) {
        try {
            listener.Start();
            return;
        } catch (const std::runtime_error& error) {
            const std::string what = error.what();
            const bool refused_display = what.find("cannot open X display") != std::string::npos;
            if (!refused_display || attempt + 1 >= kConnectAttempts) {
                throw;
            }
            listener.Stop();
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    }
}

// A second X client on its own connection: the "other application" that can
// own a grab, and the XTest keyboard.
class SecondClient {
public:
    SecondClient() {
        display_ = OpenDisplayWithRetry();
        REQUIRE_MESSAGE(display_ != nullptr, "the test's second X connection failed");
        root_ = DefaultRootWindow(display_);
    }
    ~SecondClient() {
        for (const Grab& grab : grabbed_) {
            XUngrabKey(display_, grab.keycode, grab.modifiers, root_);
        }
        XSync(display_, False);
        XCloseDisplay(display_);
    }
    SecondClient(const SecondClient&) = delete;
    SecondClient& operator=(const SecondClient&) = delete;

    KeyCode KeyCodeOf(KeySym keysym) const {
        return XKeysymToKeycode(display_, keysym);
    }

    // Grabs `keycode` under `modifiers` and reports whether the server
    // accepted it (false = BadAccess: another client owns that grab).
    bool GrabSucceeds(KeyCode keycode, unsigned int modifiers) {
        g_probe_bad_access.store(false);
        g_probe_other_error.store(false);
        {
            const lwf::x11trap::X11ErrorTrap trap(&ProbeErrorHandler, display_);
            XGrabKey(display_, keycode, modifiers, root_, False, GrabModeAsync, GrabModeAsync);
            XSync(display_, False);
        }
        CHECK_FALSE(g_probe_other_error.load());
        if (g_probe_bad_access.load()) {
            return false;
        }
        grabbed_.push_back(Grab{keycode, modifiers});
        return true;
    }
    void Ungrab(KeyCode keycode, unsigned int modifiers) {
        XUngrabKey(display_, keycode, modifiers, root_);
        XSync(display_, False);
        for (auto it = grabbed_.begin(); it != grabbed_.end();) {
            if (it->keycode == keycode && it->modifiers == modifiers) {
                it = grabbed_.erase(it);
            } else {
                ++it;
            }
        }
    }
    void UngrabAll() {
        for (const Grab& grab : grabbed_) {
            XUngrabKey(display_, grab.keycode, grab.modifiers, root_);
        }
        grabbed_.clear();
        XSync(display_, False);
    }

    // A synthesized key event through the server (XTest): the listener's
    // passive grabs see it exactly like a physical press.
    void Key(KeyCode keycode, bool down) {
        XTestFakeKeyEvent(display_, keycode, down ? True : False, CurrentTime);
        XSync(display_, False);
    }

private:
    struct Grab {
        KeyCode keycode;
        unsigned int modifiers;
    };
    Display* display_ = nullptr;
    Window root_ = 0;
    std::vector<Grab> grabbed_;
};

// Drains the listener until an event arrives (its worker polls at 100 ms)
// or the bounded wait is over.
bool NextEvent(LinuxHotkeyListener& listener, EngineEvent& out, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (listener.PollEvent(out)) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// A synthesized key is released after a human-scale hold rather than right
// after the test has observed its press. With no hold the KeyRelease was
// measured not to reach the listener's connection at all (7 of 12 runs; the
// worker trace shows the press and then no release until the next test
// case), so the test waits out its 3 s on a release that never comes. The
// release is only synthesized after the press has been observed, so this is
// not a press/release pair arriving back to back; the cause at the server is
// not established, and a physical tap is never that fast anyway. The
// assertions still require the release, so the hold cannot hide a loss.
// Subcase "an armed test consumes the press and its release" holds 250 ms
// on purpose, to outlast the TUI's 200 ms poll.
void HoldLikeATap() {
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
}

bool NoEventWithin(LinuxHotkeyListener& listener, int timeout_ms) {
    EngineEvent event;
    return !NextEvent(listener, event, timeout_ms);
}

struct GrabState {
    bool has_state = false;
    std::vector<X11KeyGrab> planned;
    std::vector<X11KeyGrab> installed;
    lwf::linuxplatform::hotkey::GrabCoverage coverage;
};

GrabState GrabsOf(const LinuxHotkeyListener& listener, const std::string& name) {
    GrabState state;
    state.has_state = listener.GrabsFor(name, state.planned, state.installed);
    state.coverage = lwf::linuxplatform::hotkey::CoverageOfGrabs(state.planned, state.installed);
    return state;
}

// Every planned variant of a chord is `keycode` under `modifiers` plus each
// of the four lock combinations, and names its keysym.
void CheckVariants(const std::vector<X11KeyGrab>& planned, KeyCode keycode,
                   unsigned int modifiers, std::uint32_t keysym) {
    REQUIRE(planned.size() == 4);
    std::set<unsigned int> masks;
    for (const X11KeyGrab& grab : planned) {
        CHECK(grab.keycode == keycode);
        CHECK((grab.modifiers & ~kLockMasks) == modifiers);
        CHECK(grab.keysym == keysym);
        masks.insert(grab.modifiers);
    }
    CHECK(masks == std::set<unsigned int>{modifiers, modifiers | kX11LockMask,
                                          modifiers | kX11Mod2Mask,
                                          modifiers | kX11Mod2Mask | kX11LockMask});
}

}  // namespace

TEST_CASE("GrabsFor reports planned versus installed grabs against a live X server (#85)") {
    LinuxHotkeyListener listener({Chord("Ctrl+0x4b", BindingRole::PushToTalk)}, {});
    // A listener that never started holds no grab state.
    {
        LinuxHotkeyListener never_started({Chord("Ctrl+0x4b", BindingRole::PushToTalk)}, {});
        std::vector<X11KeyGrab> planned;
        std::vector<X11KeyGrab> installed;
        CHECK_FALSE(never_started.GrabsFor(GrabName("Ctrl+0x4b", BindingRole::PushToTalk), planned, installed));
        CHECK(planned.empty());
        CHECK(installed.empty());
    }
    StartListener(listener);
    REQUIRE(listener.WorkerAlive());
    CHECK(listener.HookInstalled());

    SecondClient other;
    const KeyCode k = other.KeyCodeOf(kKeysymK);
    REQUIRE(k != 0);
    // The stored label names the grab (BindingGrabName): the K is the code
    // the parser stores, and the plan is K under Ctrl in all four lock
    // states - resolved through the real server keymap.
    const GrabState state = GrabsOf(listener, GrabName("Ctrl+0x4b", BindingRole::PushToTalk));
    REQUIRE(state.has_state);
    CheckVariants(state.planned, k, kX11ControlMask, kKeysymK);
    CHECK(state.coverage.planned);
    CHECK(state.coverage.complete);
    CHECK(state.coverage.missing_keysyms.empty());
    CHECK(state.installed.size() == 4);

    // Another chord's label: the listener holds state, but nothing is
    // planned under a binding it was not given.
    const GrabState other_label = GrabsOf(listener, GrabName("Ctrl+0x4d", BindingRole::PushToTalk));
    CHECK(other_label.has_state);
    CHECK(other_label.planned.empty());
    CHECK_FALSE(other_label.coverage.planned);

    // The grabs are real: the server refuses the same grab to a second
    // client (BadAccess) and still grants a different modifier mask.
    CHECK_FALSE(other.GrabSucceeds(k, kX11ControlMask));
    CHECK(other.GrabSucceeds(k, kX11ShiftMask));
    other.Ungrab(k, kX11ShiftMask);
    // A key nobody grabbed is free.
    const KeyCode escape = other.KeyCodeOf(kKeysymEscape);
    CHECK(escape != 0);
    CHECK(other.GrabSucceeds(escape, 0));
    other.Ungrab(escape, 0);

    // Stop retires the state and the server releases the grabs.
    listener.Stop();
    std::vector<X11KeyGrab> planned;
    std::vector<X11KeyGrab> installed;
    CHECK_FALSE(listener.GrabsFor(GrabName("Ctrl+0x4b", BindingRole::PushToTalk), planned, installed));
    CHECK(other.GrabSucceeds(k, kX11ControlMask));
    other.Ungrab(k, kX11ControlMask);
}

TEST_CASE("a grab another client owns is reported as a conflict on that key (#85)") {
    SecondClient other;
    // F8, not F13: the Xvfb keymap maps F1..F12 only (keycode 0 = never
    // planned), and the listener must be able to install SOMETHING to start.
    REQUIRE(other.KeyCodeOf(kKeysymF1 + 7) != 0);
    const KeyCode k = other.KeyCodeOf(kKeysymK);
    REQUIRE(k != 0);
    // The other application owns K under Ctrl in every lock state.
    for (const unsigned int lock : {0u, kX11LockMask, kX11Mod2Mask, kX11LockMask | kX11Mod2Mask}) {
        REQUIRE(other.GrabSucceeds(k, kX11ControlMask | lock));
    }
    const std::vector<Binding> bindings = {Chord("Ctrl+0x4b", BindingRole::PushToTalk),
                                           Chord("F8", BindingRole::HandsFreeToggle)};
    // The listener starts: the chord it cannot own is skipped, the other
    // one is installed.
    LinuxHotkeyListener listener(bindings, {});
    StartListener(listener);
    CHECK(listener.HookInstalled());

    const GrabState ctrl_k = GrabsOf(listener, GrabName("Ctrl+0x4b", BindingRole::PushToTalk));
    REQUIRE(ctrl_k.has_state);
    CHECK(ctrl_k.coverage.planned);
    CHECK_FALSE(ctrl_k.coverage.complete);
    REQUIRE(ctrl_k.coverage.missing_keysyms.size() == 1);
    CHECK(ctrl_k.coverage.missing_keysyms[0] == kKeysymK);
    CHECK(lwf::linuxplatform::hotkey::JoinMissingKeys(ctrl_k.coverage.missing_keysyms) == "K");
    // `installed` is everything the listener holds: the other chord's
    // variants, and not one of K's.
    CHECK(std::none_of(ctrl_k.installed.begin(), ctrl_k.installed.end(),
                       [k](const X11KeyGrab& grab) { return grab.keycode == k; }));
    // The unrelated chord is complete.
    const GrabState f8 = GrabsOf(listener, GrabName("F8", BindingRole::HandsFreeToggle));
    REQUIRE(f8.has_state);
    CHECK(f8.coverage.complete);

    // The owner lets go: the re-grab UpdateBindings requests installs the
    // chord, and GrabsFor waits for it rather than answering from the
    // previous plan.
    other.UngrabAll();
    listener.UpdateBindings(bindings);
    const GrabState after = GrabsOf(listener, GrabName("Ctrl+0x4b", BindingRole::PushToTalk));
    CHECK(after.coverage.complete);
    CHECK(std::count_if(after.installed.begin(), after.installed.end(),
                        [k](const X11KeyGrab& grab) { return grab.keycode == k; }) == 4);
    CHECK_FALSE(other.GrabSucceeds(k, kX11ControlMask));
    listener.Stop();
}

TEST_CASE("a synthesized chord press reaches the listener and a test session consumes it (#85)") {
    LinuxHotkeyListener listener({Chord("Ctrl+0x4b", BindingRole::PushToTalk)}, {});
    StartListener(listener);
    SecondClient other;
    const KeyCode ctrl = other.KeyCodeOf(kKeysymCtrlL);
    const KeyCode k = other.KeyCodeOf(kKeysymK);
    REQUIRE(ctrl != 0);
    REQUIRE(k != 0);

    SUBCASE("an armed test consumes the press and its release") {
        lwf::linuxplatform::hotkey::ChordTestSession test;
        const std::int64_t armed_at = NowMs();
        REQUIRE(test.Arm(BindingRole::PushToTalk, armed_at));
        // The daemon loop's pass: the test is live, so the chord is owed to
        // the session.
        CHECK_FALSE(lwf::linuxplatform::hotkey::ServiceChordTest(test, NowMs()));
        other.Key(ctrl, true);
        other.Key(k, true);
        EngineEvent event;
        REQUIRE(NextEvent(listener, event, 3000));
        CHECK(event.type == EngineEventType::PttPress);
        // The event path offers it to the session before the engine.
        REQUIRE(test.ConsumeEvent(event.type, NowMs()));
        CHECK(test.Poll(NowMs()) == TestStatus::Fired);
        // Held longer than the client's poll interval, then released: the
        // release is swallowed too - the engine never sees a release
        // without its press.
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        other.Key(k, false);
        other.Key(ctrl, false);
        REQUIRE(NextEvent(listener, event, 3000));
        CHECK(event.type == EngineEventType::PttRelease);
        CHECK(test.ConsumeEvent(event.type, NowMs()));
        CHECK(NoEventWithin(listener, 300));
    }
    SUBCASE("without a test the chord reaches the engine as a press and a release") {
        lwf::linuxplatform::hotkey::ChordTestSession idle;
        other.Key(ctrl, true);
        other.Key(k, true);
        EngineEvent event;
        REQUIRE(NextEvent(listener, event, 3000));
        CHECK(event.type == EngineEventType::PttPress);
        CHECK_FALSE(idle.ConsumeEvent(event.type, NowMs()));
        HoldLikeATap();
        other.Key(k, false);
        other.Key(ctrl, false);
        REQUIRE(NextEvent(listener, event, 3000));
        CHECK(event.type == EngineEventType::PttRelease);
        CHECK_FALSE(idle.ConsumeEvent(event.type, NowMs()));
        CHECK(NoEventWithin(listener, 300));
    }
    SUBCASE("a test whose window passed no longer consumes the chord") {
        lwf::linuxplatform::hotkey::ChordTestSession test;
        const std::int64_t armed_at = NowMs() - lwf::linuxplatform::hotkey::kChordTestWindowMs - 1;
        REQUIRE(test.Arm(BindingRole::PushToTalk, armed_at));
        // The loop's poll ended it before the key arrived.
        CHECK_FALSE(lwf::linuxplatform::hotkey::ServiceChordTest(test, NowMs()));
        CHECK_FALSE(test.armed());
        other.Key(ctrl, true);
        other.Key(k, true);
        EngineEvent event;
        REQUIRE(NextEvent(listener, event, 3000));
        CHECK(event.type == EngineEventType::PttPress);
        CHECK_FALSE(test.ConsumeEvent(event.type, NowMs()));
        // The release is the engine's too: a normal press/release pair.
        HoldLikeATap();
        other.Key(k, false);
        other.Key(ctrl, false);
        EngineEvent release;
        REQUIRE(NextEvent(listener, release, 3000));
        CHECK(release.type == EngineEventType::PttRelease);
        CHECK_FALSE(test.ConsumeEvent(release.type, NowMs()));
        CHECK(NoEventWithin(listener, 300));
    }
    listener.Stop();
}

// The blocker of review round 1, against the server: the cancel chord
// (Escape by default) is grabbed only while a test of it is live, and the
// window ends on the daemon's own clock - with no client polling at all.
TEST_CASE("the cancel chord is grabbed only while a test of it is live (#85)") {
    namespace rules = lwf::linuxplatform::hotkey;
    const std::string cancel_name = GrabName("Escape", BindingRole::Cancel);
    const std::vector<Binding> bindings = {Chord("Ctrl+0x4b", BindingRole::PushToTalk),
                                           Chord("Escape", BindingRole::Cancel)};
    LinuxHotkeyListener listener(bindings, {});
    StartListener(listener);
    SecondClient other;
    const KeyCode escape = other.KeyCodeOf(kKeysymEscape);
    REQUIRE(escape != 0);
    const auto escape_is_free = [&]() { return other.GrabSucceeds(escape, 0); };

    // Idle (D-6): the cancel chord is not in the plan, and the server hands
    // Escape to anyone - the TUI is told "not grabbed" for it.
    const GrabState idle = GrabsOf(listener, cancel_name);
    REQUIRE(idle.has_state);
    CHECK(idle.planned.empty());
    CHECK_FALSE(idle.coverage.planned);
    CHECK(escape_is_free());
    other.UngrabAll();

    // A test of the cancel chord is armed: the loop keeps the cancel grab
    // armed for it (ServiceChordTest) and the re-grab installs Escape.
    rules::ChordTestSession test;
    const std::int64_t armed_at = NowMs();
    REQUIRE(test.Arm(BindingRole::Cancel, armed_at));
    const bool keep_armed = rules::ServiceChordTest(test, NowMs());
    REQUIRE(keep_armed);
    listener.SetCancelArmed(keep_armed);
    const GrabState live = GrabsOf(listener, cancel_name);
    REQUIRE(live.has_state);
    CheckVariants(live.planned, escape, 0, kKeysymEscape);
    CHECK(live.coverage.complete);
    CHECK_FALSE(escape_is_free());  // the server refuses Escape to a second client
    // The push-to-talk chord is untouched by the armed state.
    CHECK(GrabsOf(listener, GrabName("Ctrl+0x4b", BindingRole::PushToTalk)).coverage.complete);

    // Escape pressed during the test fires its event (consumed by the
    // session on the daemon's event path) and ends the test; the loop then
    // drops the grab.
    other.Key(escape, true);
    EngineEvent event;
    REQUIRE(NextEvent(listener, event, 3000));
    CHECK(event.type == EngineEventType::Cancel);
    REQUIRE(test.ConsumeEvent(event.type, NowMs()));
    CHECK_FALSE(rules::ServiceChordTest(test, NowMs()));
    listener.SetCancelArmed(false);
    other.Key(escape, false);
    // GrabsFor waits for the re-grab the loop just requested; only then
    // does the server hand Escape out again.
    CHECK(GrabsOf(listener, cancel_name).planned.empty());
    CHECK(escape_is_free());
    other.UngrabAll();

    // The blocker's path - no client ever polls: the window passes on the
    // daemon's clock alone and the grab goes with it.
    rules::ChordTestSession abandoned;
    REQUIRE(abandoned.Arm(BindingRole::Cancel, NowMs()));
    const bool live_again = rules::ServiceChordTest(abandoned, NowMs());
    REQUIRE(live_again);
    listener.SetCancelArmed(live_again);
    CHECK(GrabsOf(listener, cancel_name).coverage.complete);
    CHECK_FALSE(escape_is_free());
    CHECK_FALSE(rules::ServiceChordTest(abandoned, armed_at + rules::kChordTestWindowMs + 60'000));
    listener.SetCancelArmed(false);
    CHECK(GrabsOf(listener, cancel_name).planned.empty());
    CHECK(escape_is_free());  // Escape is not grabbed after the window
    other.UngrabAll();
    listener.Stop();
}

TEST_CASE("GrabsFor reflects a new chord the moment UpdateBindings is called (#85)") {
    LinuxHotkeyListener listener({Chord("Ctrl+0x4b", BindingRole::PushToTalk)}, {});
    StartListener(listener);
    SecondClient other;
    CHECK(GrabsOf(listener, GrabName("Ctrl+0x4b", BindingRole::PushToTalk)).coverage.complete);

    // An F2 save: the TUI writes config.json, SIGHUPs the daemon, whose
    // reload swaps the bindings and only REQUESTS the re-grab. A Test Chord
    // started in that gap must not read the new label from the old plan.
    listener.UpdateBindings({Chord("Ctrl+0x4d", BindingRole::PushToTalk)});
    const GrabState ctrl_j = GrabsOf(listener, GrabName("Ctrl+0x4d", BindingRole::PushToTalk));
    REQUIRE(ctrl_j.has_state);
    CheckVariants(ctrl_j.planned, other.KeyCodeOf(0x4d), kX11ControlMask, 0x4d);
    CHECK(ctrl_j.coverage.complete);
    CHECK(GrabsOf(listener, GrabName("Ctrl+0x4b", BindingRole::PushToTalk)).planned.empty());
    // The server agrees: the new chord's key is the daemon's now, and the
    // old one was released by the re-grab.
    CHECK_FALSE(other.GrabSucceeds(other.KeyCodeOf(0x4d), kX11ControlMask));
    CHECK(other.GrabSucceeds(other.KeyCodeOf(kKeysymK), kX11ControlMask));
    other.Ungrab(other.KeyCodeOf(kKeysymK), kX11ControlMask);

    // An unbound chord leaves the plan.
    listener.UpdateBindings({Chord("Ctrl+0x4d", BindingRole::PushToTalk), Chord("F9", BindingRole::CommandMode)});
    CHECK(GrabsOf(listener, GrabName("F9", BindingRole::CommandMode)).coverage.complete);
    listener.Stop();
}

TEST_CASE("an F-key chord is grabbed on the F-key's keycode, never a letter's (#85)") {
    LinuxHotkeyListener listener({Chord("F8", BindingRole::HandsFreeToggle)}, {});
    StartListener(listener);
    SecondClient other;
    const KeyCode f8 = other.KeyCodeOf(kKeysymF1 + 7);
    const KeyCode w = other.KeyCodeOf(0x77);
    REQUIRE(f8 != 0);
    REQUIRE(w != 0);
    REQUIRE(f8 != w);
    const GrabState state = GrabsOf(listener, GrabName("F8", BindingRole::HandsFreeToggle));
    REQUIRE(state.has_state);
    CheckVariants(state.planned, f8, 0, kKeysymF1 + 7);
    CHECK(state.coverage.complete);
    // F8 is the daemon's; the letter 'w' stays everyone's.
    CHECK_FALSE(other.GrabSucceeds(f8, 0));
    CHECK(other.GrabSucceeds(w, 0));
    other.Ungrab(w, 0);
    // Pressing F8 fires the hands-free chord through the real event path.
    other.Key(f8, true);
    EngineEvent event;
    REQUIRE(NextEvent(listener, event, 3000));
    CHECK(event.type == EngineEventType::Toggle);
    other.Key(f8, false);
    listener.Stop();
}

int main(int argc, char** argv) {
    // The listener's Xlib setup pre-opens its fatal-error marker under
    // <data dir>/logs: keep it away from the user's real data directory.
    const std::string scratch = (std::filesystem::temp_directory_path() /
                                 ("lwf_x11_tests_" + lwf_test::PidToken()))
                                    .string();
    std::error_code ec;
    std::filesystem::create_directories(scratch, ec);
    lwf_test::SetEnv("LWF_HOME", scratch.c_str());

    // The probe goes through the listener's own static (XInitThreads and
    // the I/O handler first, then the connection), so a server that is up
    // is probed in the same order the listener will use it; the retry gives
    // the skip decision the same budget as the test's other connections.
    if (!DisplayAvailableWithRetry()) {
        std::cout << "[x11-tests] SKIP (77): no X display - DISPLAY is unset or the server is "
                     "unreachable\n";
        std::filesystem::remove_all(scratch, ec);
        return 77;
    }
    doctest::Context context;
    context.applyCommandLine(argc, argv);
    const int result = context.run();
    std::filesystem::remove_all(scratch, ec);
    return result;
}
