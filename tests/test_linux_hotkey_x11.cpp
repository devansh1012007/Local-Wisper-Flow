#include "os/LinuxHotkeyListener.h"

#include <doctest/doctest.h>

#include <poll.h>

#include <cstdint>
#include <string>
#include <vector>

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
// goes to tracker.Feed, and a PttRelease (the tracker's ResetChord marker)
// drops the previous-state mask so the next event re-synthesizes every
// participant its state shows. Steps are 500 ms so consecutive cycle
// presses land outside the tracker's 400 ms double-tap window (a second
// cycle inside the window legitimately emits Toggle, not PttPress).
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
            if (ContainsEngineEvent(result.events, EngineEventType::PttRelease)) {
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
