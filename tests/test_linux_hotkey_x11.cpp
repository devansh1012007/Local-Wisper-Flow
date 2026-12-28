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
// same predicate between events), a non-modifier KeyPress captures, and
// modifiers alone never exit.
TEST_CASE("learn exit predicate: escape cancels, timeout cancels, key captures, modifiers never") {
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

    // Modifiers alone never exit: neither their presses nor their releases.
    CHECK(EvaluateLearnEvent(true, true, false, start + 100, deadline) == LearnExit::Ignore);
    CHECK(EvaluateLearnEvent(false, true, false, start + 100, deadline) == LearnExit::Ignore);
    CHECK(EvaluateLearnEvent(true, true, false, start + 9'999, deadline) == LearnExit::Ignore);

    // Releases of capture keys do not end the session either.
    CHECK(EvaluateLearnEvent(false, false, false, start + 100, deadline) == LearnExit::Ignore);
}
