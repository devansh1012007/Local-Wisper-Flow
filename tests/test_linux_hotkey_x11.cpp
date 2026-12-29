#include "os/LinuxHotkeyListener.h"

#include <doctest/doctest.h>

#include <poll.h>

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

TEST_CASE("one X11 grab conflict does not disable unrelated successful variants") {
    const std::vector<X11KeyGrab> candidates = {
        {38, 0x00, "PushToTalk (Ctrl+Win)"},
        {39, 0x04, "HandsFreeToggle (F8)"},
        {40, 0x08, "Cancel (Escape)"},
    };
    const std::vector<X11KeyGrab> installed =
        FilterSuccessfulX11Grabs(candidates, {true, false, true});
    REQUIRE(installed.size() == 2);
    CHECK(installed[0].keycode == 38);
    CHECK(installed[0].modifiers == 0x00);
    CHECK(installed[0].binding == "PushToTalk (Ctrl+Win)");
    CHECK(installed[1].keycode == 40);
    CHECK(installed[1].modifiers == 0x08);
    CHECK(installed[1].binding == "Cancel (Escape)");

    CHECK(FilterSuccessfulX11Grabs(candidates, {false, false, false}).empty());
    CHECK(FilterSuccessfulX11Grabs({}, {}).empty());
    CHECK(FilterSuccessfulX11Grabs(candidates, {true}).empty());
    CHECK(FilterSuccessfulX11Grabs(candidates, {true, true, true, true}).empty());
}

// P0-7 (audit H6, +UP-N3/N4): fd-set hygiene for the X connection. The
// listener's poll loop used to check only POLLIN, so POLLERR/POLLHUP on the
// X socket meant an instant-return poll forever (100% CPU) and a lost X
// server surfaced as Xlib's default exit(1) with nothing in lwf.log. The
// classification below is the pure decision: a dead connection must break
// the loop (logged), never spin, and the fatal path exits observably.

TEST_CASE("x connection poll bits match the POSIX poll constants") {
    // The header pins its own bits (portable header, no <poll.h> include);
    // this Linux-gated test asserts the pin matches the real constants the
    // listener feeds in from poll(2), and the .cpp static_asserts it too.
    CHECK(kXPollReadable == POLLIN);
    CHECK(kXPollError == POLLERR);
    CHECK(kXPollHangup == POLLHUP);
    CHECK(kXPollInvalid == POLLNVAL);
}

TEST_CASE("x connection poll classification: idle, ready, dead") {
    CHECK(ClassifyXConnectionPoll(0) == XConnectionPollStatus::Idle);
    CHECK(ClassifyXConnectionPoll(POLLIN) == XConnectionPollStatus::EventsReady);
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLOUT) == XConnectionPollStatus::EventsReady);
    CHECK(ClassifyXConnectionPoll(POLLOUT) == XConnectionPollStatus::Idle);
    CHECK(ClassifyXConnectionPoll(POLLERR) == XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLHUP) == XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLNVAL) == XConnectionPollStatus::ConnectionLost);
}

TEST_CASE("x connection poll classification: dead wins over readable") {
    // POLLIN|POLLHUP (final bytes then hangup) still means the connection
    // is gone: classify it as lost so the loop never sits on a dead fd.
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLHUP) ==
          XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLERR) ==
          XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLNVAL) ==
          XConnectionPollStatus::ConnectionLost);
}

TEST_CASE("x io error exit code is distinctive and nonzero") {
    // Observability contract: 0 = clean shutdown, 1/2 = main's own
    // failures, 127 = child spawn failure, 128+n = fatal signals
    // (CrashHandler). The X I/O error exit must collide with none of them
    // so a supervisor (systemd Restart=on-failure) restarts X-death
    // observably and distinctly.
    CHECK(kXIoErrorExitCode != 0);
    CHECK(kXIoErrorExitCode != 1);
    CHECK(kXIoErrorExitCode != 2);
    CHECK(kXIoErrorExitCode != 127);
    CHECK((kXIoErrorExitCode < 128 || kXIoErrorExitCode > 192));
}

// R28-1: Stop()'s join policy. RunLoop exits on its own when the X
// connection dies and used to clear worker_running on the way out, so the
// old early-return guard ("not running -> nothing to join") skipped the
// join: the joinable std::thread member then invoked std::terminate in
// ~thread at daemon shutdown, and a Start() restart move-assigned onto the
// still-joinable thread. The pinned rule: joinability of the thread OBJECT
// decides, never the worker_running flag.
TEST_CASE("stop join policy: joinability decides, worker_running does not (R28-1)") {
    // Normal stop: the loop is alive and the thread object is joinable.
    CHECK(StopShouldJoinWorker(true, true));
    // The R28-1 regression: the worker exited by itself (X connection
    // lost) and had cleared worker_running - it still must be joined.
    // The old policy (worker_running && joinable) left it dangling.
    CHECK(StopShouldJoinWorker(false, true));
    // Never started, or already joined/reaped: nothing to join.
    CHECK_FALSE(StopShouldJoinWorker(false, false));
    // Even a contradictory pair (flag set, thread object not joinable)
    // must not attempt a join - join() on a non-joinable thread throws.
    CHECK_FALSE(StopShouldJoinWorker(true, false));
}

// P1-1 (audit H1, +UP-N1/N16): chord synthesis. X11 delivers events only
// for the grabbed key; a chord's other participants never arrive as their
// own events, so the portable tracker (which needs every binding key down)
// never matched a chord, and the code-default Ctrl+Win PTT binding was
// dead on X11. The translation below derives modifier press/release events
// from the state-mask delta between consecutive key events so the tracker
// observes a coherent chord press/release stream.

TEST_CASE("state delta translation synthesizes a down for a newly held modifier") {
    // A Win press arrives while Ctrl is held: Ctrl was never delivered as
    // its own event (only Win is grabbed, under Control), so the delta must
    // synthesize the Ctrl down BEFORE the Win press for the chord to match
    // at the Win press.
    const std::vector<RawKeyEvent> seq =
        TranslateXKeyEvent(0, kX11ControlMask, HotkeyBinding::kWin, true, 1000);
    REQUIRE(seq.size() == 2);
    CHECK(seq[0].vk == HotkeyBinding::kCtrl);
    CHECK(seq[0].is_down);
    CHECK(seq[1].vk == HotkeyBinding::kWin);
    CHECK(seq[1].is_down);
}

TEST_CASE("state delta translation synthesizes an up for a released modifier") {
    // Ctrl was down at the previous event and is absent from this event's
    // state: the delta must synthesize the Ctrl release before the event's
    // own key press.
    const std::vector<RawKeyEvent> seq =
        TranslateXKeyEvent(kX11ControlMask, 0, HotkeyBinding::kWin, true, 1000);
    REQUIRE(seq.size() == 2);
    CHECK(seq[0].vk == HotkeyBinding::kCtrl);
    CHECK_FALSE(seq[0].is_down);
    CHECK(seq[1].vk == HotkeyBinding::kWin);
    CHECK(seq[1].is_down);
}

TEST_CASE("state delta translation emits no duplicates when unchanged") {
    // Win release while Ctrl is still held: the state (prior to the event)
    // equals the previous state, so only the event's own key is fed.
    const std::vector<RawKeyEvent> seq = TranslateXKeyEvent(
        kX11ControlMask, kX11ControlMask, HotkeyBinding::kWin, false, 1000);
    REQUIRE(seq.size() == 1);
    CHECK(seq[0].vk == HotkeyBinding::kWin);
    CHECK_FALSE(seq[0].is_down);
}

TEST_CASE("state delta translation ignores lock bits in the state mask") {
    // CapsLock (Lock) and NumLock (Mod2) toggling between events must not
    // synthesize anything: only Shift/Ctrl/Mod1/Mod4 are tracked modifiers.
    const std::vector<RawKeyEvent> seq =
        TranslateXKeyEvent(0, kX11LockMask | kX11Mod2Mask, 0x41, true, 1000);
    REQUIRE(seq.size() == 1);
    CHECK(seq[0].vk == 0x41);
    CHECK(seq[0].is_down);
}

TEST_CASE("state delta translation drops the event key's own down on its release") {
    // A release event's prior state still contains its own modifier bit
    // (the key was down immediately prior), so the delta wants to synthesize
    // a Win down right before the real Win up - pointless noise; the down
    // must be skipped and only the release fed.
    const std::vector<RawKeyEvent> seq = TranslateXKeyEvent(
        kX11ControlMask, kX11ControlMask | kX11Mod4Mask, HotkeyBinding::kWin, false, 1000);
    REQUIRE(seq.size() == 1);
    CHECK(seq[0].vk == HotkeyBinding::kWin);
    CHECK_FALSE(seq[0].is_down);
}

TEST_CASE("state delta translation keeps modifier deltas for unmapped event keys") {
    // Even when the event's own keysym has no core VK (0), the modifier
    // delta still feeds the tracker so chord state stays coherent.
    const std::vector<RawKeyEvent> seq =
        TranslateXKeyEvent(0, kX11ControlMask, 0, true, 1000);
    REQUIRE(seq.size() == 1);
    CHECK(seq[0].vk == HotkeyBinding::kCtrl);
    CHECK(seq[0].is_down);
}

TEST_CASE("state delta translation expands Mod1 to both Alt codes") {
    // Mod1 carries no side information: like the learn-mode capture path,
    // synthesis feeds the generic Alt plus the left code, then the event.
    const std::vector<RawKeyEvent> seq =
        TranslateXKeyEvent(0, kX11Mod1Mask, HotkeyBinding::kCtrl, true, 1000);
    REQUIRE(seq.size() == 3);
    CHECK(seq[0].vk == HotkeyBinding::kAlt);
    CHECK(seq[0].is_down);
    CHECK(seq[1].vk == lwf::linuxkeys::kVkLeftAlt);
    CHECK(seq[1].is_down);
    CHECK(seq[2].vk == HotkeyBinding::kCtrl);
    CHECK(seq[2].is_down);
}

namespace {

// One X key event as the daemon observes it: the state mask plus the
// event's own key. Mirrors what HandlePendingEvents feeds the synthesis.
struct ObservedXEvent {
    unsigned int state;
    std::uint32_t vk;
    bool is_down;
};

// Feeds the observed X stream through the synthesis state machine and the
// tracker exactly like HandlePendingEvents does: every synthesized event
// goes to tracker.Feed, and a chord reset (the tracker's ResetChord marker
// for ANY role, reported as TrackerResult::chord_reset) drops the
// previous-state mask so the next event re-synthesizes every participant
// its state shows. Steps are 500 ms so consecutive cycle presses land
// outside the tracker's 400 ms double-tap window (a second cycle inside
// the window legitimately emits Toggle, not PttPress).
std::vector<EngineEventType> FeedObservedXEvents(HotkeyTracker& tracker,
                                                 X11ModifierStateTracker& synthesis,
                                                 const std::vector<ObservedXEvent>& events,
                                                 std::int64_t start_ms) {
    std::vector<EngineEventType> emitted;
    std::int64_t now = start_ms;
    for (const ObservedXEvent& observed : events) {
        const std::vector<RawKeyEvent> sequence =
            synthesis.OnKeyEvent(observed.state, observed.vk, observed.is_down, now);
        for (const RawKeyEvent& raw : sequence) {
            const TrackerResult result = tracker.Feed(raw);
            for (const EngineEvent& engine_event : result.events) {
                emitted.push_back(engine_event.type);
            }
            if (result.chord_reset) {
                synthesis.OnChordReset();
            }
        }
        now += 500;
    }
    return emitted;
}

std::string JoinTypes(const std::vector<EngineEventType>& types) {
    std::string joined;
    for (const EngineEventType type : types) {
        if (!joined.empty()) {
            joined += ",";
        }
        switch (type) {
            case EngineEventType::PttPress: joined += "PttPress"; break;
            case EngineEventType::PttRelease: joined += "PttRelease"; break;
            case EngineEventType::Toggle: joined += "Toggle"; break;
            case EngineEventType::Cancel: joined += "Cancel"; break;
            case EngineEventType::CommandMode: joined += "CommandMode"; break;
            case EngineEventType::PasteLast: joined += "PasteLast"; break;
            // #53: the retry trigger command never comes from a hotkey
            // binding, but the exhaustive switch keeps the mapping honest.
            case EngineEventType::Retry: joined += "Retry"; break;
            case EngineEventType::Quit: joined += "Quit"; break;
        }
    }
    return joined;
}

}  // namespace

TEST_CASE("synthesized x11 stream completes ctrl+win PTT holds across repeat cycles") {
    HotkeyTracker tracker;
    const auto ptt = HotkeyBinding::Parse("Ctrl+Win", BindingRole::PushToTalk);
    REQUIRE(ptt.has_value());
    tracker.SetBindings({*ptt});
    X11ModifierStateTracker synthesis;

    SUBCASE("win pressed first, ctrl observed; releases in reverse order") {
        // The user presses Win first (its press is NEVER delivered: the Win
        // grab needs Control), then Ctrl (delivered: the Ctrl grab needs
        // Mod4=Win down). Two full cycles so the second cycle proves the
        // previous-state reset after the tracker's chord reset.
        const std::vector<ObservedXEvent> events = {
            {kX11Mod4Mask, HotkeyBinding::kCtrl, true},
            {kX11ControlMask | kX11Mod4Mask, HotkeyBinding::kCtrl, false},
            {kX11Mod4Mask, HotkeyBinding::kWin, false},
            {kX11Mod4Mask, HotkeyBinding::kCtrl, true},
            {kX11ControlMask | kX11Mod4Mask, HotkeyBinding::kCtrl, false},
            {kX11Mod4Mask, HotkeyBinding::kWin, false},
        };
        const auto emitted = FeedObservedXEvents(tracker, synthesis, events, 1'000'000);
        CHECK(JoinTypes(emitted) == "PttPress,PttRelease,PttPress,PttRelease");
    }

    SUBCASE("ctrl pressed first, win observed; releases in the same order") {
        // The user presses Ctrl first (undelivered: the Ctrl grab needs
        // Win), then Win (delivered: the Win grab needs Control).
        const std::vector<ObservedXEvent> events = {
            {kX11ControlMask, HotkeyBinding::kWin, true},
            {kX11ControlMask | kX11Mod4Mask, HotkeyBinding::kWin, false},
            {kX11ControlMask, HotkeyBinding::kCtrl, false},
            {kX11ControlMask, HotkeyBinding::kWin, true},
            {kX11ControlMask | kX11Mod4Mask, HotkeyBinding::kWin, false},
            {kX11ControlMask, HotkeyBinding::kCtrl, false},
        };
        const auto emitted = FeedObservedXEvents(tracker, synthesis, events, 2'000'000);
        CHECK(JoinTypes(emitted) == "PttPress,PttRelease,PttPress,PttRelease");
    }
}

// REV-2 (P1-1 follow-up): the chord-reset invariant must hold for EVERY
// binding role, not just PushToTalk. The portable tracker resets a completed
// chord's state on the fully-matched release regardless of role, but only
// PttRelease ever reset the synthesis previous-state mask here, so a
// multi-key NON-PTT chord fired once and then never again: after the
// completed chord the mask still held the modifiers whose releases the
// daemon never observed, the next cycle's state delta was empty, and the
// missing participant was never re-synthesized (permanently for main-key
// chords, whose modifier is never delivered at all). The end-to-end cases
// above only drive PushToTalk chords - exactly why this stayed green.
TEST_CASE("synthesized x11 stream keeps non-ptt chords firing across repeat cycles") {
    SUBCASE("command-mode main-key chord (Ctrl+F13): the modifier is never delivered") {
        HotkeyTracker tracker;
        const auto command = HotkeyBinding::Parse("Ctrl+F13", BindingRole::CommandMode);
        REQUIRE(command.has_value());
        tracker.SetBindings({*command});
        X11ModifierStateTracker synthesis;
        // Only F13's press/release are delivered (the F13 grab needs
        // Control; for a main-key chord Ctrl itself is not grabbed at all).
        // Two full press/release cycles.
        const std::vector<ObservedXEvent> events = {
            {kX11ControlMask, HotkeyBinding::kF1 + 12, true},
            {kX11ControlMask, HotkeyBinding::kF1 + 12, false},
            {kX11ControlMask, HotkeyBinding::kF1 + 12, true},
            {kX11ControlMask, HotkeyBinding::kF1 + 12, false},
        };
        const auto emitted = FeedObservedXEvents(tracker, synthesis, events, 3'000'000);
        CHECK(JoinTypes(emitted) == "CommandMode,CommandMode");
    }

    SUBCASE("hands-free modifiers-only chord (Ctrl+Win): the last release is never delivered") {
        HotkeyTracker tracker;
        const auto handsfree = HotkeyBinding::Parse("Ctrl+Win", BindingRole::HandsFreeToggle);
        REQUIRE(handsfree.has_value());
        tracker.SetBindings({*handsfree});
        X11ModifierStateTracker synthesis;
        // Win is pressed first and released last: neither its press nor its
        // release is ever delivered (Win's grab needs Control, Ctrl's grab
        // needs Win); only Ctrl's press/release under Mod4 arrive. Two full
        // cycles.
        const std::vector<ObservedXEvent> events = {
            {kX11Mod4Mask, HotkeyBinding::kCtrl, true},
            {kX11Mod4Mask, HotkeyBinding::kCtrl, false},
            {kX11Mod4Mask, HotkeyBinding::kCtrl, true},
            {kX11Mod4Mask, HotkeyBinding::kCtrl, false},
        };
        const auto emitted = FeedObservedXEvents(tracker, synthesis, events, 4'000'000);
        // R05-3: a HandsFreeToggle press maps to Toggle (not PttPress); two
        // full press/release cycles toggle twice, and the releases never
        // emit anything for this role.
        CHECK(JoinTypes(emitted) == "Toggle,Toggle");
    }
}

// P1-2 (audit H2, decision D-6 = YES): the cancel key (Escape by default)
// used to be grabbed unconditionally for the whole daemon uptime, so Escape
// was swallowed system-wide even while idle - no other application could
// use it. The grab plan below is a pure function of (bindings, armed):
// cancel-role bindings join the grab set only while armed (the engine is
// recording/armed and can act on a cancel); every other binding is grabbed
// identically in both states.
namespace {

// Deterministic injective keysym -> keycode stand-in (identity): the planner
// only needs distinct keycodes; 0 stays reserved for "no keycode here".
std::uint32_t IdentityKeycode(std::uint32_t keysym) { return keysym; }

std::vector<std::string> GrabSignatures(const std::vector<X11KeyGrab>& grabs,
                                        std::uint32_t skip_keycode) {
    std::vector<std::string> signatures;
    for (const X11KeyGrab& grab : grabs) {
        if (grab.keycode == skip_keycode) {
            continue;
        }
        signatures.push_back(std::to_string(grab.keycode) + ":" +
                              std::to_string(grab.modifiers));
    }
    std::sort(signatures.begin(), signatures.end());
    return signatures;
}

}  // namespace

TEST_CASE("grab plan holds the cancel key only while armed (D-6)") {
    std::vector<Binding> bindings;
    const auto ptt = HotkeyBinding::Parse("Ctrl+Win", BindingRole::PushToTalk);
    const auto cancel = HotkeyBinding::Parse("Escape", BindingRole::Cancel);
    const auto command = HotkeyBinding::Parse("F13", BindingRole::CommandMode);
    REQUIRE(ptt.has_value());
    REQUIRE(cancel.has_value());
    REQUIRE(command.has_value());
    bindings.push_back(*ptt);
    bindings.push_back(*cancel);
    bindings.push_back(*command);

    const std::uint32_t escape_keycode = IdentityKeycode(lwf::linuxkeys::XK_Escape);
    const std::vector<X11KeyGrab> idle = PlanX11Grabs(bindings, false, IdentityKeycode);
    const std::vector<X11KeyGrab> armed = PlanX11Grabs(bindings, true, IdentityKeycode);

    SUBCASE("idle: the cancel keycode is not grabbed - Escape stays free") {
        for (const X11KeyGrab& grab : idle) {
            CHECK(grab.keycode != escape_keycode);
        }
        CHECK_FALSE(idle.empty());  // the other bindings still are
    }

    SUBCASE("armed: the cancel keycode is grabbed (all lock combos)") {
        const std::string expected_cancel_name =
            std::string(ToString(BindingRole::Cancel)) + " (" + HotkeyBinding::Serialize(*cancel) +
            ")";
        int escape_grabs = 0;
        for (const X11KeyGrab& grab : armed) {
            CHECK_FALSE(grab.binding.empty());
            if (grab.keycode == escape_keycode) {
                CHECK(grab.binding == expected_cancel_name);
                ++escape_grabs;
            }
        }
        CHECK(escape_grabs == 4);  // 0, Lock, Mod2, Lock|Mod2
    }

    SUBCASE("all non-cancel keys are unaffected by the armed state") {
        CHECK(GrabSignatures(idle, escape_keycode) ==
              GrabSignatures(armed, escape_keycode));
    }
}

// Issue #85: a chord captured as an F-key is planned as that F-key. The
// plan resolves each key through CoreVkToKeysym, and the F-key VKs are not
// keysyms (0x77 is 'w'): before the inverse was corrected, an F8 chord was
// planned as plain 'w' - swallowed system-wide, while F8 never fired.
TEST_CASE("grab plan resolves an F-key chord to the F-key's keycode, never a letter (#85)") {
    const auto handsfree = HotkeyBinding::Parse("F8", BindingRole::HandsFreeToggle);
    REQUIRE(handsfree.has_value());
    REQUIRE(handsfree->keys == std::vector<std::uint32_t>{HotkeyBinding::kF1 + 7});
    const std::vector<X11KeyGrab> grabs = PlanX11Grabs({*handsfree}, false, IdentityKeycode);
    REQUIRE(grabs.size() == 4);  // the four lock variants
    for (const X11KeyGrab& grab : grabs) {
        CHECK(grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_F1 + 7));
        CHECK(grab.keysym == lwf::linuxkeys::XK_F1 + 7);
        CHECK(grab.keycode != 0x77);  // the letter 'w'
        CHECK(grab.modifiers == (grab.modifiers & (kX11LockMask | kX11Mod2Mask)));  // no chord modifiers
    }
    CHECK(grabs[0].binding == "HandsFreeToggle (F8)");
}

TEST_CASE("modifier-only chords grab both left and right physical modifiers") {
    std::vector<Binding> bindings;
    const auto ptt = HotkeyBinding::Parse("Ctrl+Win", BindingRole::PushToTalk);
    REQUIRE(ptt.has_value());
    bindings.push_back(*ptt);
    const std::vector<X11KeyGrab> grabs = PlanX11Grabs(bindings, false, IdentityKeycode);

    // Two physical Ctrl keycodes and two physical Super keycodes, each under
    // all four lock combinations, so either hand can complete the chord.
    REQUIRE(grabs.size() == 16);
    std::set<unsigned int> win_masks;
    std::set<unsigned int> ctrl_masks;
    for (const X11KeyGrab& grab : grabs) {
        if (grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_Super_L) ||
            grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_Super_R)) {
            win_masks.insert(grab.modifiers & ~kX11LockMask & ~kX11Mod2Mask);
        }
        if (grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_Control_L) ||
            grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_Control_R)) {
            ctrl_masks.insert(grab.modifiers & ~kX11LockMask & ~kX11Mod2Mask);
        }
    }
    REQUIRE(win_masks.size() == 1);
    REQUIRE(ctrl_masks.size() == 1);
    CHECK(*win_masks.begin() == kX11ControlMask);
    CHECK(*ctrl_masks.begin() == kX11Mod4Mask);

    // Both sides of every modifier are represented, not just left-side defaults.
    for (const std::uint32_t keysym : {
             lwf::linuxkeys::XK_Control_L, lwf::linuxkeys::XK_Control_R,
             lwf::linuxkeys::XK_Super_L, lwf::linuxkeys::XK_Super_R}) {
        CHECK(std::count_if(grabs.begin(), grabs.end(), [keysym](const X11KeyGrab& grab) {
                  return grab.keycode == IdentityKeycode(keysym);
              }) == 4);
    }
}

TEST_CASE("generic Shift and Alt modifier-only chords include both physical sides") {
    const auto binding =
        HotkeyBinding::Parse("Shift+Alt", BindingRole::PushToTalk);
    REQUIRE(binding.has_value());
    const std::vector<X11KeyGrab> grabs =
        PlanX11Grabs({*binding}, false, IdentityKeycode);
    REQUIRE(grabs.size() == 16);

    for (const std::uint32_t keysym : {
             lwf::linuxkeys::XK_Shift_L, lwf::linuxkeys::XK_Shift_R}) {
        CHECK(std::count_if(grabs.begin(), grabs.end(), [keysym](const X11KeyGrab& grab) {
                  return grab.keycode == IdentityKeycode(keysym) &&
                         (grab.modifiers & ~(kX11LockMask | kX11Mod2Mask)) == kX11Mod1Mask;
              }) == 4);
    }
    for (const std::uint32_t keysym : {
             lwf::linuxkeys::XK_Alt_L, lwf::linuxkeys::XK_Alt_R}) {
        CHECK(std::count_if(grabs.begin(), grabs.end(), [keysym](const X11KeyGrab& grab) {
                  return grab.keycode == IdentityKeycode(keysym) &&
                         (grab.modifiers & ~(kX11LockMask | kX11Mod2Mask)) == kX11ShiftMask;
              }) == 4);
    }
}

TEST_CASE("right Alt binding grabs both RightAlt and AltGr keysyms") {
    const auto right_alt =
        HotkeyBinding::Parse("RightAlt", BindingRole::PushToTalk);
    REQUIRE(right_alt.has_value());
    const std::vector<X11KeyGrab> grabs =
        PlanX11Grabs({*right_alt}, false, IdentityKeycode);
    REQUIRE(grabs.size() == 8);  // RightAlt + ISO_Level3_Shift, x four lock masks
    CHECK(std::count_if(grabs.begin(), grabs.end(), [](const X11KeyGrab& grab) {
              return grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_Alt_R);
          }) == 4);
    CHECK(std::count_if(grabs.begin(), grabs.end(), [](const X11KeyGrab& grab) {
              return grab.keycode == IdentityKeycode(lwf::linuxkeys::XK_ISO_Level3_Shift);
          }) == 4);
}

// UP-N2 (learn-mode lockup): learn mode XGrabKeyboards the WHOLE keyboard
// and exited only on a non-modifier KeyPress. A hesitant user had every
// keystroke swallowed system-wide with no cancel and no timeout - and
// Escape itself was captured as the new binding instead of cancelling. The
// pure decision table below restores the exits: Escape always cancels, the
// 10 s deadline cancels (even with nothing pressed - the loop checks the
// same predicate between events), a non-modifier KeyPress captures, and a
// modifier press never captures by itself. IB-81: the modifier-only exit
// lives in LearnModifierTracker (cases below), which captures a modifier
// held alone for kModifierOnlyHoldMs between events.
TEST_CASE("learn exit predicate: escape cancels, timeout cancels, key captures, modifier presses only start a candidate") {
    const std::int64_t start = 1'000'000;
    const std::int64_t deadline = start + kLearnModeTimeoutMs;

    // Documented budget: 10 s auto-cancel.
    CHECK(kLearnModeTimeoutMs == 10'000);

    // Escape ALWAYS exits as a cancel, press or release - it never becomes
    // the learned binding (the swallowed-keyboard regression). The decision
    // is on the event's own key, so held chord modifiers change nothing.
    CHECK(EvaluateLearnEvent(true, false, true, start + 100, deadline) == LearnExit::Cancel);
    CHECK(EvaluateLearnEvent(false, false, true, start + 100, deadline) == LearnExit::Cancel);

    // Reaching the deadline exits as a cancel, timeout winning over a
    // capture press that arrives too late.
    CHECK(EvaluateLearnEvent(false, false, false, deadline, deadline) == LearnExit::Cancel);
    CHECK(EvaluateLearnEvent(false, false, false, deadline + 1, deadline) ==
          LearnExit::Cancel);
    CHECK(EvaluateLearnEvent(true, false, false, deadline + 1, deadline) ==
          LearnExit::Cancel);
    CHECK(EvaluateLearnEvent(true, false, true, deadline + 1, deadline) ==
          LearnExit::Cancel);
    // One ms before the deadline a capture is still legitimate.
    CHECK(EvaluateLearnEvent(true, false, false, deadline - 1, deadline) ==
          LearnExit::Capture);

    // A non-modifier KeyPress before the deadline captures (unchanged).
    CHECK(EvaluateLearnEvent(true, false, false, start + 500, deadline) ==
          LearnExit::Capture);

    // IB-81 (flipped pin): a modifier press is still ignored by this
    // single-event table - it must not capture at once, because the user
    // may be starting a chord (Ctrl+K). It is no longer a dead end: the
    // press starts the lone-modifier candidate of LearnModifierTracker,
    // which captures after kModifierOnlyHoldMs. Modifier releases stay
    // ignored here; inside the hold window they cancel that candidate.
    CHECK(EvaluateLearnEvent(true, true, false, start + 100, deadline) == LearnExit::Ignore);
    CHECK(EvaluateLearnEvent(false, true, false, start + 100, deadline) == LearnExit::Ignore);
    CHECK(EvaluateLearnEvent(true, true, false, start + 9'999, deadline) == LearnExit::Ignore);

    // Releases of capture keys do not end the session either.
    CHECK(EvaluateLearnEvent(false, false, false, start + 100, deadline) == LearnExit::Ignore);
}

// IB-81 (learn-mode modifier-only chords): nothing called BeginLearnMode on
// Linux and a modifier-only press could never become a binding - the
// single-event table above ignores it, and no state survived between
// events to notice that the modifier was simply held. LearnModifierTracker
// is that state, driven here without Xlib exactly as the worker drives it
// (OnEvent per key event with the event's own state mask, OnTick once per
// loop pass, at most ~100 ms apart).

namespace {

constexpr std::int64_t kLearnStart = 1'000'000;
constexpr std::int64_t kLearnDeadline = kLearnStart + kLearnModeTimeoutMs;

constexpr std::uint32_t kKeyK = 0x4B;

// The X11 modifier mask of a modifier keysym's family under the identity
// resolver (0 for anything else): what the server reports in an event's
// state while that key is held, what the grab plan must leave out of the
// grab's own mask and put in for every other participant. (AltGr counts as
// Mod1 here: the layout where ISO_Level3_Shift is the Alt key.)
unsigned int FamilyMask(std::uint32_t keysym) {
    switch (keysym) {
        case lwf::linuxkeys::XK_Control_L:
        case lwf::linuxkeys::XK_Control_R:
            return kX11ControlMask;
        case lwf::linuxkeys::XK_Shift_L:
        case lwf::linuxkeys::XK_Shift_R:
            return kX11ShiftMask;
        case lwf::linuxkeys::XK_Alt_L:
        case lwf::linuxkeys::XK_Alt_R:
        case lwf::linuxkeys::XK_ISO_Level3_Shift:
            return kX11Mod1Mask;
        case lwf::linuxkeys::XK_Super_L:
        case lwf::linuxkeys::XK_Super_R:
            return kX11Mod4Mask;
        default:
            return 0;
    }
}

// Feeds one key event to the tracker with the learn session's clock and the
// X state mask the server reports for it: the modifiers held immediately
// BEFORE the event, so a press excludes its own key and a release still
// includes it.
LearnExit FeedKey(LearnModifierTracker& tracker, std::uint32_t keysym, unsigned int state,
                  std::int64_t at_ms, bool is_down = true) {
    return tracker.OnEvent(is_down, lwf::linuxkeys::IsModifierKeysym(keysym),
                           keysym == lwf::linuxkeys::XK_Escape, keysym, state, at_ms,
                           kLearnDeadline);
}

LearnExit Tick(LearnModifierTracker& tracker, std::int64_t at_ms) {
    return tracker.OnTick(at_ms, kLearnDeadline);
}

// The physical keysyms the grab plan resolves each modifier VK to (both
// sides of the side-neutral families, the one key of an explicit left Alt,
// RightAlt or AltGr for the right).
std::vector<std::uint32_t> KeysymsOfVk(std::uint32_t vk) {
    switch (vk) {
        case lwf::linuxkeys::kVkCtrl:
            return {lwf::linuxkeys::XK_Control_L, lwf::linuxkeys::XK_Control_R};
        case lwf::linuxkeys::kVkShift:
            return {lwf::linuxkeys::XK_Shift_L, lwf::linuxkeys::XK_Shift_R};
        case lwf::linuxkeys::kVkLeftAlt:
            return {lwf::linuxkeys::XK_Alt_L};
        case lwf::linuxkeys::kVkRightAlt:
            return {lwf::linuxkeys::XK_Alt_R, lwf::linuxkeys::XK_ISO_Level3_Shift};
        case lwf::linuxkeys::kVkWin:
            return {lwf::linuxkeys::XK_Super_L, lwf::linuxkeys::XK_Super_R};
        default:
            return {};
    }
}

// One physical key press or release on the keyboard, before X11 decides
// whether the daemon's grabs deliver it.
struct PhysicalKey {
    std::uint32_t keysym;
    bool is_down;
};

// The events the daemon observes for a grab plan (passive-grab delivery as
// measured on Xvfb): a key PRESS is delivered only when its keycode is
// grabbed under exactly the tracked modifiers held immediately before it
// (the lock bits never decide - the plan grabs every lock combination).
// That press activates the passive grab, and from then on every key event
// is delivered until the activating key is released - that release is
// delivered too, whatever the modifier state by then, and once it is
// processed the grab is over even if other keys are still down. Each
// delivered event carries its mask and the key's own core VK - what
// HandlePendingEvents feeds the synthesis.
std::vector<ObservedXEvent> DeliverThroughGrabs(const std::vector<X11KeyGrab>& grabs,
                                                 const std::vector<PhysicalKey>& physical) {
    std::set<std::uint32_t> down;
    std::uint32_t grabbed_keycode = 0;  // the key whose press activated the grab (0: none)
    std::vector<ObservedXEvent> delivered;
    for (const PhysicalKey& key : physical) {
        unsigned int state = 0;
        for (const std::uint32_t held : down) {
            state |= FamilyMask(held);
        }
        state &= kX11TrackedModifierMask;
        const std::uint32_t keycode = IdentityKeycode(key.keysym);
        if (grabbed_keycode == 0 && key.is_down) {
            const bool grabbed = std::any_of(grabs.begin(), grabs.end(),
                                             [&](const X11KeyGrab& grab) {
                                                 return grab.keycode == keycode &&
                                                        (grab.modifiers &
                                                         ~(kX11LockMask | kX11Mod2Mask)) == state;
                                             });
            if (grabbed) {
                grabbed_keycode = keycode;
            }
        }
        if (grabbed_keycode != 0) {
            delivered.push_back(ObservedXEvent{
                state, lwf::linuxkeys::KeysymToCoreVk(key.keysym), key.is_down});
        }
        if (!key.is_down && keycode == grabbed_keycode) {
            grabbed_keycode = 0;  // the grab ends with the activating key's release
        }
        if (key.is_down) {
            down.insert(key.keysym);
        } else {
            down.erase(key.keysym);
        }
    }
    return delivered;
}

// A modifier-only chord the user can learn: the physical keys held, in press
// order, and the canonical label HotkeyBinding::Serialize gives it.
struct LearnedChord {
    std::vector<std::uint32_t> keysyms;
    const char* label;
};

// Both sides of every family, AltGr, and two-modifier chords.
const std::vector<LearnedChord>& LearnedChords() {
    static const std::vector<LearnedChord> chords = {
        {{lwf::linuxkeys::XK_Control_L}, "Ctrl"},
        {{lwf::linuxkeys::XK_Control_R}, "Ctrl"},
        {{lwf::linuxkeys::XK_Shift_L}, "Shift"},
        {{lwf::linuxkeys::XK_Shift_R}, "Shift"},
        {{lwf::linuxkeys::XK_Alt_L}, "Leftalt"},
        {{lwf::linuxkeys::XK_Alt_R}, "Rightalt"},
        {{lwf::linuxkeys::XK_ISO_Level3_Shift}, "Rightalt"},
        {{lwf::linuxkeys::XK_Super_L}, "Win"},
        {{lwf::linuxkeys::XK_Super_R}, "Win"},
        {{lwf::linuxkeys::XK_Control_L, lwf::linuxkeys::XK_Super_L}, "Ctrl+Win"},
        {{lwf::linuxkeys::XK_Control_L, lwf::linuxkeys::XK_Shift_L}, "Ctrl+Shift"},
        {{lwf::linuxkeys::XK_Shift_L, lwf::linuxkeys::XK_Alt_L}, "Leftalt+Shift"},
    };
    return chords;
}

// Learns a chord the way the worker does - every keysym pressed with the
// state mask the earlier presses produced, then the hold window elapsed on
// a tick - and returns the published binding (role, keys, Serialize label).
Binding LearnModifierOnly(const std::vector<std::uint32_t>& keysyms) {
    LearnModifierTracker tracker;
    std::int64_t at = kLearnStart;
    unsigned int held = 0;
    for (const std::uint32_t keysym : keysyms) {
        CHECK(FeedKey(tracker, keysym, held, at) == LearnExit::Ignore);
        held |= FamilyMask(keysym);
        at += 100;
    }
    CHECK(Tick(tracker, at + kModifierOnlyHoldMs) == LearnExit::Capture);
    CHECK(tracker.ModifierOnlyPending());
    Binding learned;
    learned.role = BindingRole::PushToTalk;
    learned.keys = tracker.HeldModifierVks();
    learned.label = HotkeyBinding::Serialize(learned);
    return learned;
}

}  // namespace

TEST_CASE("learn modifier tracker: a lone modifier held for the hold window captures a modifier-only chord") {
    // Documented hold window.
    CHECK(kModifierOnlyHoldMs == 600);
    // The window is a fraction of the session budget, so a held modifier
    // is always decided (captured or cancelled) before the timeout.
    CHECK(kModifierOnlyHoldMs < kLearnModeTimeoutMs);

    LearnModifierTracker tracker;
    // The press itself never captures (the user may be starting Ctrl+K);
    // it only starts the candidate.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});

    // The worker ticks once per loop pass (~100 ms): nothing before the
    // window elapses, the capture exactly when it does.
    for (std::int64_t at = 100; at < kModifierOnlyHoldMs; at += 100) {
        CHECK(Tick(tracker, kLearnStart + at) == LearnExit::Ignore);
    }
    CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs - 1) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Capture);
    // The capture is modifier-only: the candidate still carries the keys
    // for the caller to build the binding from.
    CHECK(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
}

TEST_CASE("learn modifier tracker: a key pressed inside the hold window captures the chord instead") {
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    // Ctrl, then K 300 ms later (K's press reports Ctrl held): a chord, not
    // "Ctrl" alone - today's behaviour is kept and the event's key completes
    // the binding.
    CHECK(FeedKey(tracker, kKeyK, kX11ControlMask, kLearnStart + 300) == LearnExit::Capture);
    // Not a modifier-only capture: the caller builds the chord from the
    // event's state mask plus its own key.
    CHECK_FALSE(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks().empty());
}

TEST_CASE("learn modifier tracker: releasing the modifier inside the hold window cancels the candidate") {
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    // Released too early (its release still reports Ctrl held): nothing is
    // captured and the session stays active - a later tick does not
    // resurrect the candidate.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnStart + 300,
                  false) == LearnExit::Ignore);
    CHECK_FALSE(tracker.ModifierOnlyPending());
    CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs + 5'000) == LearnExit::Ignore);

    // The user tries again: a new press starts a fresh candidate that
    // matures normally.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart + 6'000) ==
          LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 6'000 + kModifierOnlyHoldMs - 1) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 6'000 + kModifierOnlyHoldMs) == LearnExit::Capture);
}

TEST_CASE("learn modifier tracker: a release after the hold window captures instead of losing the hold") {
    // The tick runs at most every ~100 ms, so the release can arrive after
    // the window elapsed but before the tick saw it: the hold was long
    // enough, and it captures (this also covers a synthetic repeat release
    // on servers without detectable auto-repeat).
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask,
                  kLearnStart + kModifierOnlyHoldMs + 50, false) == LearnExit::Capture);
    CHECK(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
}

TEST_CASE("learn modifier tracker: a key pressed after the hold window captures the modifier alone") {
    // Same rule for a chord key that arrives too late: the modifier was
    // already held alone for the window, so "Ctrl" is captured, not Ctrl+K
    // - the outcome does not depend on whether the tick ran first.
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(tracker, kKeyK, kX11ControlMask, kLearnStart + kModifierOnlyHoldMs + 50) ==
          LearnExit::Capture);
    CHECK(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
}

TEST_CASE("learn modifier tracker: a second modifier joins the chord and restarts the hold window") {
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    // Win 400 ms into Ctrl's window (its press reports Ctrl held): the
    // candidate grows to both held modifiers and the window restarts, so
    // the pair is what gets bound.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Super_L, kX11ControlMask, kLearnStart + 400) ==
          LearnExit::Ignore);
    CHECK(tracker.HeldModifierVks() ==
          std::vector<std::uint32_t>{HotkeyBinding::kCtrl, HotkeyBinding::kWin});
    // Ctrl's original window (600 ms) must not fire on the pair.
    CHECK(Tick(tracker, kLearnStart + 600) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 400 + kModifierOnlyHoldMs - 1) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 400 + kModifierOnlyHoldMs) == LearnExit::Capture);
    CHECK(tracker.HeldModifierVks() ==
          std::vector<std::uint32_t>{HotkeyBinding::kCtrl, HotkeyBinding::kWin});
}

TEST_CASE("learn modifier tracker: auto-repeat presses of the held modifier do not restart the hold window") {
    // With detectable auto-repeat a held key keeps sending KeyPress
    // events; each one must leave the window running, or a held modifier
    // would never mature.
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    for (std::int64_t at = 100; at < kModifierOnlyHoldMs; at += 50) {
        // A repeat press reports the held key itself in its state.
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnStart + at) ==
              LearnExit::Ignore);
    }
    // The other physical Ctrl key is the same modifier to the binding
    // vocabulary: it is a repeat too, not a new participant.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_R, kX11ControlMask, kLearnStart + 550) ==
          LearnExit::Ignore);
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
    CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Capture);
}

TEST_CASE("learn modifier tracker: escape cancels even with a modifier held or matured") {
    SUBCASE("escape inside the hold window") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Escape, kX11ControlMask, kLearnStart + 100) ==
              LearnExit::Cancel);
        CHECK_FALSE(tracker.ModifierOnlyPending());
        // The modifier's release arrives on a session that is already over
        // as far as the tracker is concerned: nothing captures and nothing
        // restarts a candidate on its own.
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnStart + 150,
                      false) == LearnExit::Ignore);
        CHECK_FALSE(tracker.ModifierOnlyPending());
        CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Ignore);
    }
    SUBCASE("escape after the hold window, before the tick") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
        // Escape wins over a matured candidate: it never becomes the
        // binding and never lets the held modifier capture.
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Escape, kX11ControlMask,
                      kLearnStart + kModifierOnlyHoldMs + 50) == LearnExit::Cancel);
        CHECK_FALSE(tracker.ModifierOnlyPending());
        CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs + 100) == LearnExit::Ignore);
    }
}

TEST_CASE("learn modifier tracker: the deadline cancels unless the candidate matured before it") {
    SUBCASE("matured before the deadline: captured") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnDeadline - 700) ==
              LearnExit::Ignore);
        CHECK(Tick(tracker, kLearnDeadline - 100) == LearnExit::Capture);
    }
    SUBCASE("still pending at the deadline: cancelled, timeout winning") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnDeadline - 300) ==
              LearnExit::Ignore);
        CHECK(Tick(tracker, kLearnDeadline - 1) == LearnExit::Ignore);
        CHECK(Tick(tracker, kLearnDeadline) == LearnExit::Cancel);
        CHECK_FALSE(tracker.ModifierOnlyPending());
    }
    SUBCASE("the modifier's own release after the deadline: cancelled, not captured") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnDeadline - 300) ==
              LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnDeadline + 50,
                      false) == LearnExit::Cancel);
        CHECK_FALSE(tracker.ModifierOnlyPending());
    }
}

TEST_CASE("learn modifier tracker: an idle session never captures and times out") {
    // Nothing pressed: every tick keeps learning until the deadline - the
    // UP-N2 auto-cancel is unchanged by the candidate machinery.
    LearnModifierTracker tracker;
    for (std::int64_t at = 100; at < kLearnModeTimeoutMs; at += 100) {
        CHECK(Tick(tracker, kLearnStart + at) == LearnExit::Ignore);
    }
    CHECK(Tick(tracker, kLearnDeadline) == LearnExit::Cancel);
    // A non-modifier release is not a capture key either.
    CHECK(FeedKey(tracker, kKeyK, 0, kLearnStart + 100, false) == LearnExit::Ignore);
    CHECK_FALSE(tracker.ModifierOnlyPending());
}

TEST_CASE("learn modifier tracker: every physical modifier keysym maps to the core vk its own event reports") {
    // Review finding 1: a learned modifier must be stored as the VK the
    // event path produces for the same keysym (KeysymToCoreVk in
    // HandlePendingEvents), or the binding can never match the key.
    const std::uint32_t modifier_keysyms[] = {
        lwf::linuxkeys::XK_Control_L,     lwf::linuxkeys::XK_Control_R,
        lwf::linuxkeys::XK_Shift_L,       lwf::linuxkeys::XK_Shift_R,
        lwf::linuxkeys::XK_Alt_L,         lwf::linuxkeys::XK_Alt_R,
        lwf::linuxkeys::XK_ISO_Level3_Shift, lwf::linuxkeys::XK_Super_L,
        lwf::linuxkeys::XK_Super_R,
    };
    for (const std::uint32_t keysym : modifier_keysyms) {
        REQUIRE(lwf::linuxkeys::IsModifierKeysym(keysym));
        CAPTURE(keysym);
        // Always bindable, and exactly the event path's VK - the invariant
        // the real-event-path case below relies on.
        CHECK(ModifierVkForKeysym(keysym) != 0);
        CHECK(ModifierVkForKeysym(keysym) == lwf::linuxkeys::KeysymToCoreVk(keysym));
        // Never the generic Alt: no key reports it as its own event.
        CHECK(ModifierVkForKeysym(keysym) != lwf::linuxkeys::kVkAlt);
    }
    // Non-modifiers never map to a modifier VK.
    CHECK(ModifierVkForKeysym(kKeyK) == 0);
    CHECK(ModifierVkForKeysym(lwf::linuxkeys::XK_Escape) == 0);
    CHECK(ModifierVkForKeysym(lwf::linuxkeys::XK_Caps_Lock) == 0);

    struct Expectation {
        std::uint32_t keysym;
        std::uint32_t vk;
    };
    const Expectation expectations[] = {
        {lwf::linuxkeys::XK_Control_L, lwf::linuxkeys::kVkCtrl},
        {lwf::linuxkeys::XK_Control_R, lwf::linuxkeys::kVkCtrl},
        {lwf::linuxkeys::XK_Shift_L, lwf::linuxkeys::kVkShift},
        {lwf::linuxkeys::XK_Shift_R, lwf::linuxkeys::kVkShift},
        // The physical key decides the Alt side: Alt_L learns "Leftalt";
        // Alt_R and AltGr learn "Rightalt" (the canonical labels of
        // kVkLeftAlt / kVkRightAlt: core capitalizes only the first letter
        // of the parser's "leftalt" / "rightalt").
        {lwf::linuxkeys::XK_Alt_L, lwf::linuxkeys::kVkLeftAlt},
        {lwf::linuxkeys::XK_Alt_R, lwf::linuxkeys::kVkRightAlt},
        {lwf::linuxkeys::XK_ISO_Level3_Shift, lwf::linuxkeys::kVkRightAlt},
        {lwf::linuxkeys::XK_Super_L, lwf::linuxkeys::kVkWin},
        {lwf::linuxkeys::XK_Super_R, lwf::linuxkeys::kVkWin},
    };
    for (const Expectation& expectation : expectations) {
        CAPTURE(expectation.keysym);
        CHECK(ModifierVkForKeysym(expectation.keysym) == expectation.vk);

        // Through the tracker: the held key captures as that VK.
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, expectation.keysym, 0, kLearnStart) == LearnExit::Ignore);
        CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Capture);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{expectation.vk});
    }

    // A family the state mask reports without a physical key takes the VK
    // of either key of the family; Mod1 (no side in the mask) takes the
    // code the chord synthesis derives from it for either Alt.
    CHECK(ModifierFamilyVk(kX11ControlMask) == ModifierVkForKeysym(lwf::linuxkeys::XK_Control_L));
    CHECK(ModifierFamilyVk(kX11ControlMask) == ModifierVkForKeysym(lwf::linuxkeys::XK_Control_R));
    CHECK(ModifierFamilyVk(kX11ShiftMask) == ModifierVkForKeysym(lwf::linuxkeys::XK_Shift_L));
    CHECK(ModifierFamilyVk(kX11ShiftMask) == ModifierVkForKeysym(lwf::linuxkeys::XK_Shift_R));
    CHECK(ModifierFamilyVk(kX11Mod4Mask) == ModifierVkForKeysym(lwf::linuxkeys::XK_Super_L));
    CHECK(ModifierFamilyVk(kX11Mod4Mask) == ModifierVkForKeysym(lwf::linuxkeys::XK_Super_R));
    CHECK(ModifierFamilyVk(kX11Mod1Mask) == lwf::linuxkeys::kVkLeftAlt);
    CHECK(ModifierFamilyVk(kX11Mod1Mask) != lwf::linuxkeys::kVkAlt);
    CHECK(ModifierFamilyVk(0) == 0);
    CHECK(ModifierFamilyVk(kX11LockMask) == 0);
}

TEST_CASE("learn modifier tracker: reset clears the candidate") {
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    tracker.Reset();
    CHECK_FALSE(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks().empty());
    // The next session's tick must not inherit the previous candidate.
    CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Ignore);
    // A fresh press starts over with its own window.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart + 1'000) ==
          LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 1'000 + kModifierOnlyHoldMs - 1) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 1'000 + kModifierOnlyHoldMs) == LearnExit::Capture);
    // Reset forgets the physical keys too: a release on the reset tracker
    // rebuilds nothing.
    tracker.Reset();
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnStart + 2'000,
                  false) == LearnExit::Ignore);
    CHECK_FALSE(tracker.ModifierOnlyPending());
}

// Review finding 2: the candidate used to be built from key events alone,
// so a partial release lost the still-held modifiers - Ctrl+Shift, Ctrl
// released, left nothing although Shift was held, and re-pressing Ctrl
// then produced "Ctrl" alone. The release event's own state mask still
// reports every held modifier (including the released key itself), so the
// candidate is rebuilt from it minus the released key's family.
TEST_CASE("learn modifier tracker: a partially released chord keeps the still-held modifiers as the candidate") {
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Shift_L, kX11ControlMask, kLearnStart + 100) ==
          LearnExit::Ignore);
    CHECK(tracker.HeldModifierVks() ==
          std::vector<std::uint32_t>{HotkeyBinding::kShift, HotkeyBinding::kCtrl});
    // Ctrl released 200 ms in, Shift still held (the release reports both).
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask | kX11ShiftMask,
                  kLearnStart + 200, false) == LearnExit::Ignore);
    CHECK(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kShift});

    // What remains must be held alone afresh: the original window (which
    // would elapse at +600) must not fire on Shift alone; the fresh window
    // captures "Shift".
    CHECK(Tick(tracker, kLearnStart + 600) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 200 + kModifierOnlyHoldMs - 1) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 200 + kModifierOnlyHoldMs) == LearnExit::Capture);
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kShift});

    // The same chord learned end to end: "Shift", not "Ctrl+Shift" and not
    // nothing.
    LearnModifierTracker fresh;
    CHECK(FeedKey(fresh, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(fresh, lwf::linuxkeys::XK_Shift_L, kX11ControlMask, kLearnStart + 100) ==
          LearnExit::Ignore);
    CHECK(FeedKey(fresh, lwf::linuxkeys::XK_Control_L, kX11ControlMask | kX11ShiftMask,
                  kLearnStart + 200, false) == LearnExit::Ignore);
    CHECK(Tick(fresh, kLearnStart + 800) == LearnExit::Capture);
    Binding learned;
    learned.role = BindingRole::PushToTalk;
    learned.keys = fresh.HeldModifierVks();
    CHECK(HotkeyBinding::Serialize(learned) == "Shift");
}

TEST_CASE("learn modifier tracker: re-pressing a released modifier restores the full chord, never the pressed key alone") {
    // Ctrl+Shift, Ctrl released (Shift stays held), Ctrl pressed again: the
    // new press reports Shift in its state, so the candidate is the pair
    // again - the old tracker produced {Ctrl} alone here and would have
    // bound "Ctrl" while the user was holding Ctrl+Shift.
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Shift_L, kX11ControlMask, kLearnStart + 100) ==
          LearnExit::Ignore);
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask | kX11ShiftMask,
                  kLearnStart + 200, false) == LearnExit::Ignore);
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kShift});
    // The re-press reports Shift held and starts a fresh window on the pair.
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ShiftMask, kLearnStart + 300) ==
          LearnExit::Ignore);
    CHECK(tracker.HeldModifierVks() ==
          std::vector<std::uint32_t>{HotkeyBinding::kShift, HotkeyBinding::kCtrl});
    // Shift's rebuilt window (elapsing at +800) must not fire on the pair.
    CHECK(Tick(tracker, kLearnStart + 800) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 300 + kModifierOnlyHoldMs - 1) == LearnExit::Ignore);
    CHECK(Tick(tracker, kLearnStart + 300 + kModifierOnlyHoldMs) == LearnExit::Capture);
    CHECK(tracker.HeldModifierVks() ==
          std::vector<std::uint32_t>{HotkeyBinding::kShift, HotkeyBinding::kCtrl});

    // The other order - Shift released while Ctrl stays held, then a repeat
    // press of the held Ctrl - leaves Ctrl alone: a key that was released
    // does not come back through a later press of another key.
    LearnModifierTracker other;
    CHECK(FeedKey(other, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(other, lwf::linuxkeys::XK_Shift_L, kX11ControlMask, kLearnStart + 100) ==
          LearnExit::Ignore);
    CHECK(FeedKey(other, lwf::linuxkeys::XK_Shift_L, kX11ControlMask | kX11ShiftMask,
                  kLearnStart + 200, false) == LearnExit::Ignore);
    CHECK(other.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
    CHECK(FeedKey(other, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnStart + 300) ==
          LearnExit::Ignore);
    CHECK(other.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
    CHECK(Tick(other, kLearnStart + 200 + kModifierOnlyHoldMs) == LearnExit::Capture);
    CHECK(other.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
}

TEST_CASE("learn modifier tracker: a partially released Alt chord keeps the Alt side the user pressed") {
    // The state mask carries no Alt side; the side comes from the keysym
    // the session saw pressed, so the rebuilt candidate is not the generic
    // Alt (which can never fire) and not the other physical key.
    SUBCASE("left Alt + Ctrl, Ctrl released") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Alt_L, 0, kLearnStart) == LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11Mod1Mask, kLearnStart + 100) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() ==
              std::vector<std::uint32_t>{lwf::linuxkeys::kVkCtrl, lwf::linuxkeys::kVkLeftAlt});
        // AddStateModifiers reports Mod1 as both kVkAlt and kVkLeftAlt;
        // neither may leak into the candidate as a second Alt.
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L,
                      kX11ControlMask | kX11Mod1Mask, kLearnStart + 200, false) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{lwf::linuxkeys::kVkLeftAlt});
        CHECK(Tick(tracker, kLearnStart + 200 + kModifierOnlyHoldMs) == LearnExit::Capture);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{lwf::linuxkeys::kVkLeftAlt});
    }
    SUBCASE("right Alt + Ctrl, Ctrl released") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Alt_R, 0, kLearnStart) == LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11Mod1Mask, kLearnStart + 100) ==
              LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L,
                      kX11ControlMask | kX11Mod1Mask, kLearnStart + 200, false) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{lwf::linuxkeys::kVkRightAlt});
    }
    SUBCASE("releasing the Alt ends the Alt family even though another Alt-held key is still reported") {
        // Ctrl stays held when the Alt is released: Ctrl remains.
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Alt_R, 0, kLearnStart) == LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11Mod1Mask, kLearnStart + 100) ==
              LearnExit::Ignore);
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Alt_R, kX11ControlMask | kX11Mod1Mask,
                      kLearnStart + 200, false) == LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{lwf::linuxkeys::kVkCtrl});
    }
}

TEST_CASE("learn modifier tracker: both physical keys of a family held, one released, keep the family") {
    // The mask cannot tell that the second Ctrl is still down once the
    // first is released (both are the same bit); the physical keys the
    // session saw pressed can.
    LearnModifierTracker tracker;
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_R, kX11ControlMask, kLearnStart + 100) ==
          LearnExit::Ignore);
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ControlMask, kLearnStart + 200,
                  false) == LearnExit::Ignore);
    CHECK(tracker.ModifierOnlyPending());
    CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kCtrl});
    CHECK(Tick(tracker, kLearnStart + 200 + kModifierOnlyHoldMs) == LearnExit::Capture);
    // The worker resets the tracker on the capture; the last Ctrl release,
    // on the reset tracker, rebuilds nothing.
    tracker.Reset();
    CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_R, kX11ControlMask, kLearnStart + 1'500,
                  false) == LearnExit::Ignore);
    CHECK_FALSE(tracker.ModifierOnlyPending());

    // Both Alts held learn both sides; releasing one keeps the other.
    LearnModifierTracker alts;
    CHECK(FeedKey(alts, lwf::linuxkeys::XK_Alt_L, 0, kLearnStart) == LearnExit::Ignore);
    CHECK(FeedKey(alts, lwf::linuxkeys::XK_Alt_R, kX11Mod1Mask, kLearnStart + 100) ==
          LearnExit::Ignore);
    CHECK(alts.HeldModifierVks() ==
          std::vector<std::uint32_t>{lwf::linuxkeys::kVkLeftAlt, lwf::linuxkeys::kVkRightAlt});
    CHECK(FeedKey(alts, lwf::linuxkeys::XK_Alt_L, kX11Mod1Mask, kLearnStart + 200, false) ==
          LearnExit::Ignore);
    CHECK(alts.HeldModifierVks() == std::vector<std::uint32_t>{lwf::linuxkeys::kVkRightAlt});
}

TEST_CASE("learn modifier tracker: a modifier held before the session joins the candidate through the state mask") {
    // The session never saw the press of a key held before learn mode
    // grabbed the keyboard; every later event reports it in its state, and
    // the captured chord is every modifier held.
    SUBCASE("Shift held before, Ctrl pressed in-session: Ctrl+Shift") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11ShiftMask, kLearnStart) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() ==
              std::vector<std::uint32_t>{HotkeyBinding::kShift, HotkeyBinding::kCtrl});
        // Ctrl released again: the pre-held Shift remains a candidate on
        // its own and learns "Shift".
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L,
                      kX11ControlMask | kX11ShiftMask, kLearnStart + 100, false) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kShift});
        CHECK(Tick(tracker, kLearnStart + 100 + kModifierOnlyHoldMs) == LearnExit::Capture);
        Binding learned;
        learned.role = BindingRole::PushToTalk;
        learned.keys = tracker.HeldModifierVks();
        CHECK(HotkeyBinding::Serialize(learned) == "Shift");
    }
    SUBCASE("Alt held before, Ctrl pressed in-session: Ctrl+Leftalt") {
        // The mask has no Alt side, so the family takes kVkLeftAlt - the
        // code the chord synthesis derives from Mod1 for either Alt.
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L, kX11Mod1Mask, kLearnStart) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() ==
              std::vector<std::uint32_t>{HotkeyBinding::kCtrl, lwf::linuxkeys::kVkLeftAlt});
    }
    SUBCASE("a modifier held before the session alone starts no candidate") {
        // Only a press starts a candidate: a pre-held key plus a non-modifier
        // release keeps the session idle.
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, kKeyK, kX11ControlMask, kLearnStart, false) == LearnExit::Ignore);
        CHECK_FALSE(tracker.ModifierOnlyPending());
        CHECK(Tick(tracker, kLearnStart + kModifierOnlyHoldMs) == LearnExit::Ignore);
    }
    SUBCASE("lock bits in the state never join the candidate") {
        LearnModifierTracker tracker;
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L,
                      kX11LockMask | kX11Mod2Mask | kX11ShiftMask, kLearnStart) ==
              LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() ==
              std::vector<std::uint32_t>{HotkeyBinding::kShift, HotkeyBinding::kCtrl});
        CHECK(FeedKey(tracker, lwf::linuxkeys::XK_Control_L,
                      kX11LockMask | kX11Mod2Mask | kX11ControlMask | kX11ShiftMask,
                      kLearnStart + 100, false) == LearnExit::Ignore);
        CHECK(tracker.HeldModifierVks() == std::vector<std::uint32_t>{HotkeyBinding::kShift});
    }
}

TEST_CASE("a learned modifier-only binding survives serialize, parse and the grab plan") {
    for (const LearnedChord& chord : LearnedChords()) {
        INFO(chord.label);
        const Binding learned = LearnModifierOnly(chord.keysyms);
        // The listener publishes the serialized learned binding, and the
        // daemon stores that string as hotkey_ptt.
        CHECK(learned.label == chord.label);

        // Next start / reload parses it back to the same keys - what the
        // tracker matches on and the grab plan resolves - and the canonical
        // label survives parse -> serialize. (Parse keeps token order while
        // Serialize sorts the names, so the keys are compared as sets.
        // Binding::label itself is not compared: pre-existing core
        // behaviour, HotkeyBinding::Parse lower-cases its label ("ctrl")
        // while Serialize canonicalizes it ("Ctrl"); nothing displays the
        // parsed label, so this is recorded, not changed here.)
        const auto parsed = HotkeyBinding::Parse(learned.label, BindingRole::PushToTalk);
        REQUIRE(parsed.has_value());
        const std::set<std::uint32_t> learned_keys(learned.keys.begin(), learned.keys.end());
        const std::set<std::uint32_t> parsed_keys(parsed->keys.begin(), parsed->keys.end());
        CHECK(parsed_keys == learned_keys);
        CHECK(parsed->keys.size() == learned.keys.size());
        CHECK(parsed->role == BindingRole::PushToTalk);
        CHECK(HotkeyBinding::Serialize(*parsed) == learned.label);
        CHECK_FALSE(parsed->label.empty());

        // The grab planner accepts it as a modifier-only chord: every grab
        // is a physical modifier keycode of a key in the chord, under the
        // lock combinations and the mask of the OTHER participants (its own
        // family left out), so pressing the last modifier completes the
        // chord.
        const std::vector<X11KeyGrab> grabs = PlanX11Grabs({*parsed}, false, IdentityKeycode);
        unsigned int family_masks = 0;
        std::set<std::uint32_t> expected_keycodes;
        for (const std::uint32_t vk : parsed->keys) {
            family_masks |= ModifierMaskForVk(vk);
            for (const std::uint32_t keysym : KeysymsOfVk(vk)) {
                expected_keycodes.insert(IdentityKeycode(keysym));
            }
        }
        REQUIRE(family_masks != 0);
        CHECK_FALSE(grabs.empty());
        std::set<std::uint32_t> grabbed_keycodes;
        for (const X11KeyGrab& grab : grabs) {
            CHECK(grab.keycode != 0);
            const unsigned int own = FamilyMask(grab.keycode);
            REQUIRE(own != 0);  // a modifier keycode, never a main key
            CHECK((family_masks & own) != 0);
            const unsigned int others = grab.modifiers & ~(kX11LockMask | kX11Mod2Mask);
            CHECK(others == (family_masks & ~own));
            grabbed_keycodes.insert(grab.keycode);
        }
        // Exactly the physical keys of every family in the chord are
        // grabbed (the planner resolves each VK to its keysyms), each
        // under all four lock combinations.
        CHECK(grabbed_keycodes == expected_keycodes);
        CHECK(grabs.size() == expected_keycodes.size() * 4);  // x 0, Lock, Mod2, Lock|Mod2
    }
}

// Review finding 1: the round-trip above stops at the grab plan and gave
// false assurance for the generic "Alt" - the plan accepted it while the
// event path could never match it (an Alt key's own event is its left or
// right code, never kVkAlt, and HotkeyTracker matches VKs exactly). Every
// learned chord is therefore held again on a physical keyboard model: only
// the events the plan's passive grabs deliver reach the synthesis and the
// tracker, exactly the HandlePendingEvents path, and must produce a press
// and a release.
TEST_CASE("a learned modifier-only chord fires through the real x11 event path") {
    for (const LearnedChord& chord : LearnedChords()) {
        INFO(chord.label);
        const Binding learned = LearnModifierOnly(chord.keysyms);
        CHECK(learned.label == chord.label);
        const auto parsed = HotkeyBinding::Parse(learned.label, BindingRole::PushToTalk);
        REQUIRE(parsed.has_value());
        const std::vector<X11KeyGrab> grabs = PlanX11Grabs({*parsed}, false, IdentityKeycode);
        REQUIRE_FALSE(grabs.empty());

        // The chord is held the way it was learned (keys pressed in the
        // same order) and released in either order, twice: the second cycle
        // proves the synthesis previous-state reset after the tracker's
        // chord reset.
        for (const bool release_in_reverse : {true, false}) {
            CAPTURE(release_in_reverse);
            std::vector<PhysicalKey> physical;
            for (int cycle = 0; cycle < 2; ++cycle) {
                for (const std::uint32_t keysym : chord.keysyms) {
                    physical.push_back(PhysicalKey{keysym, true});
                }
                if (release_in_reverse) {
                    for (auto it = chord.keysyms.rbegin(); it != chord.keysyms.rend(); ++it) {
                        physical.push_back(PhysicalKey{*it, false});
                    }
                } else {
                    for (const std::uint32_t keysym : chord.keysyms) {
                        physical.push_back(PhysicalKey{keysym, false});
                    }
                }
            }
            const std::vector<ObservedXEvent> delivered = DeliverThroughGrabs(grabs, physical);
            REQUIRE_FALSE(delivered.empty());

            HotkeyTracker tracker;
            tracker.SetBindings({*parsed});
            X11ModifierStateTracker synthesis;
            const auto emitted = FeedObservedXEvents(tracker, synthesis, delivered, 5'000'000);
            CHECK(JoinTypes(emitted) == "PttPress,PttRelease,PttPress,PttRelease");
        }
    }
}

// The generic Alt that part 1 first used is the counter-example: the same
// physical Alt_L hold, learned as "Alt", is accepted by the grab plan but
// never fires, because the key's own event reports kVkLeftAlt and nothing
// synthesizes kVkAlt for a lone key. Pinned so the representation cannot
// drift back to it.
TEST_CASE("a generic Alt binding never fires through the x11 event path") {
    const auto generic_alt = HotkeyBinding::Parse("Alt", BindingRole::PushToTalk);
    REQUIRE(generic_alt.has_value());
    REQUIRE(generic_alt->keys == std::vector<std::uint32_t>{lwf::linuxkeys::kVkAlt});
    const std::vector<X11KeyGrab> grabs = PlanX11Grabs({*generic_alt}, false, IdentityKeycode);
    REQUIRE_FALSE(grabs.empty());

    const std::vector<PhysicalKey> alt_l_hold = {
        {lwf::linuxkeys::XK_Alt_L, true},
        {lwf::linuxkeys::XK_Alt_L, false},
    };
    const std::vector<ObservedXEvent> delivered = DeliverThroughGrabs(grabs, alt_l_hold);
    REQUIRE(delivered.size() == 2);  // the plan does deliver the Alt_L press and release

    HotkeyTracker tracker;
    tracker.SetBindings({*generic_alt});
    X11ModifierStateTracker synthesis;
    const auto emitted = FeedObservedXEvents(tracker, synthesis, delivered, 6'000'000);
    CHECK(emitted.empty());
}

TEST_CASE("any-grab-installed is true only for a plan with a resolvable keycode (#81)") {
    // X11KeyGrab carries the binding's name too (the grab-isolation log line
    // names the chord a conflicting variant belongs to); it plays no part in
    // this predicate, so it is given empty rather than left out.
    CHECK_FALSE(LinuxHotkeyListener::AnyGrabInstalled(std::vector<X11KeyGrab>{}));
    CHECK_FALSE(LinuxHotkeyListener::AnyGrabInstalled(std::vector<X11KeyGrab>{{0, 0, ""}}));
    CHECK(LinuxHotkeyListener::AnyGrabInstalled(
        std::vector<X11KeyGrab>{{0, 0, ""}, {37, 4, ""}}));
}

// IB-81 (round 4): the daemon ends its learn session on the first loop pass
// that finds the listener not busy, so the phase the daemon reads must stay
// non-Idle from the request until the session's exit is complete - the two
// flags this type replaced were both false while the worker sat in the
// XGrabKeyboard round-trip (10/10 spurious `ended` with a 200 ms grab).

TEST_CASE("learn phase: a request is busy until the worker takes it and its session ends (#81)") {
    using Phase = LearnPhaseState::Phase;
    LearnPhaseState phase;
    CHECK(phase.phase() == Phase::Idle);
    CHECK_FALSE(phase.Busy());

    phase.Request();  // BeginLearnMode, on the daemon thread
    CHECK(phase.phase() == Phase::Requested);
    CHECK(phase.Busy());

    CHECK(phase.Begin());  // the worker's pass, before it grabs the keyboard
    CHECK(phase.phase() == Phase::Active);
    CHECK(phase.Busy());   // busy through the grab round-trip and the session

    CHECK(phase.End());    // the exit is complete: chord published, keyboard released
    CHECK(phase.phase() == Phase::Idle);
    CHECK_FALSE(phase.Busy());
}

TEST_CASE("learn phase: begin and end act only from their exact predecessor (#81)") {
    using Phase = LearnPhaseState::Phase;
    LearnPhaseState idle;
    CHECK_FALSE(idle.Begin());  // nothing to take
    CHECK_FALSE(idle.End());    // no session to end
    CHECK(idle.phase() == Phase::Idle);

    LearnPhaseState waiting;
    waiting.Request();
    CHECK_FALSE(waiting.End());  // a waiting request is not a session: an exit never drops it
    CHECK(waiting.phase() == Phase::Requested);
    CHECK(waiting.Busy());

    LearnPhaseState active;
    active.Request();
    REQUIRE(active.Begin());
    CHECK_FALSE(active.Begin());  // taken already
    CHECK(active.phase() == Phase::Active);
}

TEST_CASE("learn phase: a request made during a session's exit restarts it instead of being lost (#81)") {
    using Phase = LearnPhaseState::Phase;
    LearnPhaseState phase;
    phase.Request();
    REQUIRE(phase.Begin());
    phase.Request();          // a second learn-hotkey while the first session is ending
    CHECK_FALSE(phase.End()); // the exit must not overwrite the restart
    CHECK(phase.phase() == Phase::Requested);
    CHECK(phase.Busy());      // the daemon keeps waiting instead of publishing `ended`
    CHECK(phase.Begin());     // the worker's next pass picks the restart up
    CHECK(phase.End());
    CHECK_FALSE(phase.Busy());
}

TEST_CASE("learn phase: a worker restart forgets a stale session but keeps a waiting request (#81)") {
    using Phase = LearnPhaseState::Phase;
    LearnPhaseState stale;
    stale.Request();
    REQUIRE(stale.Begin());
    CHECK(stale.End());  // the fresh worker inherits no session
    CHECK(stale.phase() == Phase::Idle);

    LearnPhaseState waiting;
    waiting.Request();
    CHECK_FALSE(waiting.End());  // the request outlives the worker it was made to
    CHECK(waiting.phase() == Phase::Requested);
    CHECK(waiting.Begin());
}

TEST_CASE("learn phase: request, begin and end agree under two threads (#81)") {
    using Phase = LearnPhaseState::Phase;
    LearnPhaseState phase;
    constexpr int kIterations = 2000;
    std::thread requester([&] {
        for (int i = 0; i < kIterations; ++i) {
            phase.Request();
        }
    });
    std::thread worker([&] {
        for (int i = 0; i < kIterations; ++i) {
            phase.Begin();
            phase.End();
        }
    });
    requester.join();
    worker.join();
    // Every request was taken or is still waiting, and the worker's last
    // act was an exit: the phase is never left Active, and Busy agrees with
    // it.
    CHECK(phase.phase() != Phase::Active);
    CHECK(phase.Busy() == (phase.phase() == Phase::Requested));
}
