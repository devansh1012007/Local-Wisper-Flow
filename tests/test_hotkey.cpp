#include "core/HotkeyTracker.h"
#include "os/LinuxHotkeyListener.h"

#include <doctest/doctest.h>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using Role = BindingRole;

struct Step {
    std::uint32_t vk;
    bool down;
};

struct Expectation {
    std::string event_types;
    bool swallow;
};

std::vector<EngineEventType> FeedSequence(HotkeyTracker& tracker,
                                          const std::vector<Step>& steps,
                                          std::int64_t start_ms = 1'000'000) {
    std::vector<EngineEventType> emitted;
    std::int64_t now = start_ms;
    for (const Step& step : steps) {
        RawKeyEvent event;
        event.vk = step.vk;
        event.is_down = step.down;
        event.timestamp_ms = now;
        now += 10;
        const TrackerResult result = tracker.Feed(event);
        for (const EngineEvent& engine_event : result.events) {
            emitted.push_back(engine_event.type);
        }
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
            case EngineEventType::Retry: joined += "Retry"; break;
        }
    }
    return joined;
}

bool SwallowOf(HotkeyTracker& tracker, const RawKeyEvent& event) {
    return tracker.Feed(event).swallow;
}

HotkeyTracker MakeTracker() {
    HotkeyTracker tracker;
    std::vector<Binding> bindings;
    auto ptt = HotkeyBinding::Parse("Ctrl+Win", Role::PushToTalk);
    REQUIRE(ptt.has_value());
    bindings.push_back(*ptt);
    auto cancel = HotkeyBinding::Parse("Escape", Role::Cancel);
    REQUIRE(cancel.has_value());
    bindings.push_back(*cancel);
    tracker.SetBindings(bindings);
    return tracker;
}

}

TEST_CASE("parser accepts known chord names and rejects unknown") {
    const auto chord = HotkeyBinding::Parse("Ctrl+Win", Role::PushToTalk);
    REQUIRE(chord.has_value());
    CHECK(chord->keys.size() == 2);
    CHECK(HotkeyBinding::Serialize(*chord) == "Ctrl+Win");

    const auto single = HotkeyBinding::Parse("RightAlt", Role::PushToTalk);
    REQUIRE(single.has_value());
    CHECK(single->keys[0] == HotkeyBinding::kRightAlt);

    const auto f13 = HotkeyBinding::Parse("F13", Role::CommandMode);
    REQUIRE(f13.has_value());
    CHECK(f13->keys[0] == HotkeyBinding::kF1 + 12);

    const auto triple = HotkeyBinding::Parse("Ctrl+Shift+Space", Role::CommandMode);
    REQUIRE(triple.has_value());
    CHECK(triple->keys.size() == 3);

    CHECK_FALSE(HotkeyBinding::Parse("NotAKey", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("Ctrl+", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("Ctrl+Ctrl", Role::PushToTalk).has_value());
}

// R05-2: the parser used to accept fNN only with size==3 (F10-F24), so
// F1-F9 never parsed - and since CanonicalName/Serialize emit "F5" for
// vk 0x74, learn-mode round-trips silently dropped the binding after a
// restart (LoadBindings skips unparseable strings).
TEST_CASE("f-key bindings parse and round-trip for F1-F24") {
    struct Case {
        const char* input;
        std::uint32_t vk;
    };
    const Case cases[] = {
        {"F1", HotkeyBinding::kF1},          {"f1", HotkeyBinding::kF1},
        {"F5", HotkeyBinding::kF1 + 4},       {"f5", HotkeyBinding::kF1 + 4},
        {"F10", HotkeyBinding::kF1 + 9},      {"F13", HotkeyBinding::kF1 + 12},
        {"F24", HotkeyBinding::kF1 + 23},
    };
    for (const Case& c : cases) {
        CAPTURE(c.input);
        const auto binding = HotkeyBinding::Parse(c.input, Role::PushToTalk);
        REQUIRE(binding.has_value());
        REQUIRE(binding->keys.size() == 1);
        CHECK(binding->keys[0] == c.vk);

        // Serialize always emits the canonical capital form...
        const std::string serialized = HotkeyBinding::Serialize(*binding);
        CHECK(serialized ==
              "F" + std::to_string(c.vk - HotkeyBinding::kF1 + 1));
        // ...and that form parses back to the same key (learn-mode round trip).
        const auto reparsed = HotkeyBinding::Parse(serialized, Role::PushToTalk);
        REQUIRE(reparsed.has_value());
        CHECK(reparsed->keys == binding->keys);
    }

    // Out-of-range and malformed f-tokens stay rejected.
    CHECK_FALSE(HotkeyBinding::Parse("F0", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("F25", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("F", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("Fx", Role::PushToTalk).has_value());
    CHECK_FALSE(HotkeyBinding::Parse("f1x", Role::PushToTalk).has_value());
}

TEST_CASE("chord fires regardless of press order and releases on any key up") {
    SUBCASE("ctrl first") {
        HotkeyTracker tracker = MakeTracker();
        const auto events = FeedSequence(tracker, {{HotkeyBinding::kCtrl, true},
                                                   {HotkeyBinding::kWin, true},
                                                   {HotkeyBinding::kWin, false},
                                                   {HotkeyBinding::kCtrl, false}});
        CHECK(JoinTypes(events) == "PttPress,PttRelease");
    }
    SUBCASE("win first") {
        HotkeyTracker tracker = MakeTracker();
        const auto events = FeedSequence(tracker, {{HotkeyBinding::kWin, true},
                                                   {HotkeyBinding::kCtrl, true},
                                                   {HotkeyBinding::kCtrl, false},
                                                   {HotkeyBinding::kWin, false}});
        CHECK(JoinTypes(events) == "PttPress,PttRelease");
    }
}

TEST_CASE("modifier released first still ends the chord") {
    HotkeyTracker tracker = MakeTracker();
    const auto events = FeedSequence(tracker, {{HotkeyBinding::kCtrl, true},
                                               {HotkeyBinding::kWin, true},
                                               {HotkeyBinding::kCtrl, false},
                                               {HotkeyBinding::kWin, false}});
    CHECK(JoinTypes(events) == "PttPress,PttRelease");
}

TEST_CASE("first chord key passes through so normal typing keeps working") {
    HotkeyTracker tracker = MakeTracker();
    CHECK_FALSE(SwallowOf(tracker, {HotkeyBinding::kCtrl, true, false, 0}));
    CHECK_FALSE(SwallowOf(tracker, {HotkeyBinding::kCtrl, false, false, 5}));
    CHECK_FALSE(SwallowOf(tracker, {HotkeyBinding::kWin, true, false, 10}));
}

TEST_CASE("win events are swallowed while the chord is in progress") {
    HotkeyTracker tracker = MakeTracker();
    (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
    CHECK(SwallowOf(tracker, {HotkeyBinding::kWin, true, false, 10}));
    CHECK(SwallowOf(tracker, {HotkeyBinding::kWin, false, false, 20}));
}

TEST_CASE("key repeats are ignored") {
    HotkeyTracker tracker = MakeTracker();
    (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
    (void)tracker.Feed({HotkeyBinding::kWin, true, false, 10});
    const auto repeat = tracker.Feed({HotkeyBinding::kWin, true, false, 20});
    CHECK(repeat.swallow);
    CHECK(repeat.events.empty());
}

TEST_CASE("two bindings sharing ctrl do not cross fire") {
    HotkeyTracker tracker;
    std::vector<Binding> bindings;
    auto ptt = HotkeyBinding::Parse("Ctrl+Win", Role::PushToTalk);
    auto command = HotkeyBinding::Parse("Ctrl+Shift+Space", Role::CommandMode);
    REQUIRE(ptt.has_value());
    REQUIRE(command.has_value());
    bindings.push_back(*ptt);
    bindings.push_back(*command);
    tracker.SetBindings(bindings);

    const auto events = FeedSequence(tracker, {{HotkeyBinding::kCtrl, true},
                                               {HotkeyBinding::kWin, true},
                                               {HotkeyBinding::kWin, false}});
    CHECK(JoinTypes(events) == "PttPress,PttRelease");

    const auto command_events = FeedSequence(tracker, {{HotkeyBinding::kShift, true},
                                                       {HotkeyBinding::kSpace, true},
                                                       {HotkeyBinding::kSpace, false},
                                                       {HotkeyBinding::kShift, false}});
    CHECK(JoinTypes(command_events) == "CommandMode");
}

TEST_CASE("double tap fires toggle inside the window and not outside") {
    SUBCASE("399 ms") {
        HotkeyTracker tracker = MakeTracker();
        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
        const auto first = tracker.Feed({HotkeyBinding::kWin, true, false, 10});
        REQUIRE(first.events.size() == 1);
        CHECK(first.events[0].type == EngineEventType::PttPress);
        (void)tracker.Feed({HotkeyBinding::kWin, false, false, 60});
        (void)tracker.Feed({HotkeyBinding::kCtrl, false, false, 70});

        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 400});
        const auto second = tracker.Feed({HotkeyBinding::kWin, true, false, 410});
        REQUIRE(second.events.size() == 1);
        CHECK(second.events[0].type == EngineEventType::Toggle);
    }
    SUBCASE("401 ms") {
        HotkeyTracker tracker = MakeTracker();
        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
        (void)tracker.Feed({HotkeyBinding::kWin, true, false, 10});
        (void)tracker.Feed({HotkeyBinding::kWin, false, false, 60});
        (void)tracker.Feed({HotkeyBinding::kCtrl, false, false, 70});

        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 500});
        const auto second = tracker.Feed({HotkeyBinding::kWin, true, false, 901});
        REQUIRE(second.events.size() == 1);
        CHECK(second.events[0].type == EngineEventType::PttPress);
    }
}

// R05-1: the second tap's press emits Toggle (hands-free starts), but the
// second key's RELEASE used to still emit PttRelease - which the engine (in
// ARMED hands-free) treats as stop-and-discard, killing hands-free before
// any speech. The release must stay suppressed while the chord still resets
// (so the next press works). tests/test_engine.cpp:193-244 masked this by
// never releasing the second tap.
TEST_CASE("double tap hands-free emits no stray ptt release after the toggle") {
    HotkeyTracker tracker = MakeTracker();
    const auto events = FeedSequence(tracker, {{HotkeyBinding::kCtrl, true},
                                               {HotkeyBinding::kWin, true},
                                               {HotkeyBinding::kWin, false},
                                               {HotkeyBinding::kCtrl, false},
                                               {HotkeyBinding::kCtrl, true},
                                               {HotkeyBinding::kWin, true},
                                               {HotkeyBinding::kWin, false},
                                               {HotkeyBinding::kCtrl, false}});
    CHECK(JoinTypes(events) == "PttPress,PttRelease,Toggle");

    // The suppressed release still reset the chord: a later tap (outside
    // the double-tap window) is a fresh PTT cycle again.
    const auto third = FeedSequence(tracker, {{HotkeyBinding::kCtrl, true},
                                              {HotkeyBinding::kWin, true},
                                              {HotkeyBinding::kWin, false},
                                              {HotkeyBinding::kCtrl, false}},
                                     1'001'000);
    CHECK(JoinTypes(third) == "PttPress,PttRelease");

    // And the suppressed release of the toggling chord reports chord_reset
    // so X11 chord synthesis forgets its previous-state mask.
    HotkeyTracker reset_tracker = MakeTracker();
    (void)FeedSequence(reset_tracker, {{HotkeyBinding::kCtrl, true},
                                        {HotkeyBinding::kWin, true},
                                        {HotkeyBinding::kWin, false},
                                        {HotkeyBinding::kCtrl, false}});
    (void)reset_tracker.Feed({HotkeyBinding::kCtrl, true, false, 1'000'400});
    const auto toggle = reset_tracker.Feed({HotkeyBinding::kWin, true, false, 1'000'410});
    REQUIRE(toggle.events.size() == 1);
    CHECK(toggle.events[0].type == EngineEventType::Toggle);
    const auto suppressed = reset_tracker.Feed({HotkeyBinding::kWin, false, false, 1'000'450});
    CHECK(suppressed.events.empty());
    CHECK(suppressed.swallow);
    CHECK(suppressed.chord_reset);
}

// R05-1 (stuck-key guard follow-up): holding the toggling chord past the
// guard must not fake a PttRelease into the ARMED hands-free session either.
TEST_CASE("stuck-key guard suppresses the force release after a toggle") {
    HotkeyTracker tracker = MakeTracker();
    HotkeyTracker::Options options;
    options.stuck_key_guard_ms = 1000;
    tracker.SetOptions(options);

    (void)FeedSequence(tracker, {{HotkeyBinding::kCtrl, true},
                                 {HotkeyBinding::kWin, true},
                                 {HotkeyBinding::kWin, false},
                                 {HotkeyBinding::kCtrl, false},
                                 {HotkeyBinding::kCtrl, true},
                                 {HotkeyBinding::kWin, true}});
    const auto early = tracker.Tick(1000);
    CHECK(early.events.empty());
    CHECK_FALSE(early.chord_reset);

    const auto late = tracker.Tick(2'000'000);
    CHECK(late.events.empty());
    CHECK(late.chord_reset);
}

// R05-3: a hotkey_handsfree binding used to map to PttPress (EventForRole)
// while only PushToTalk emitted a release - starting a PTT capture that ran
// to the 30s max and could not be stopped. The engine's Toggle handler
// starts hands-free from IDLE and stops/discards from a capturing-like
// state, so each press toggles and the release emits nothing.
TEST_CASE("hands-free binding toggles on each press and emits nothing on release") {
    HotkeyTracker tracker;
    const auto handsfree = HotkeyBinding::Parse("F9", Role::HandsFreeToggle);
    REQUIRE(handsfree.has_value());
    tracker.SetBindings({*handsfree});

    const auto press = tracker.Feed({HotkeyBinding::kF1 + 8, true, false, 0});
    REQUIRE(press.events.size() == 1);
    CHECK(press.events[0].type == EngineEventType::Toggle);
    const auto release = tracker.Feed({HotkeyBinding::kF1 + 8, false, false, 50});
    CHECK(release.events.empty());
    CHECK(release.swallow);
    CHECK(release.chord_reset);

    // Pressing again toggles the session off (second Toggle, not PttPress).
    const auto second = tracker.Feed({HotkeyBinding::kF1 + 8, true, false, 100});
    REQUIRE(second.events.size() == 1);
    CHECK(second.events[0].type == EngineEventType::Toggle);

    // The stuck-key guard never fakes a PttRelease for a hands-free chord.
    HotkeyTracker::Options options;
    options.stuck_key_guard_ms = 1000;
    tracker.SetOptions(options);
    const auto late = tracker.Tick(2'000'000);
    CHECK(late.events.empty());
    CHECK(late.chord_reset);
}

TEST_CASE("stuck chord is force released by tick") {
    HotkeyTracker tracker = MakeTracker();
    HotkeyTracker::Options options;
    options.stuck_key_guard_ms = 1000;
    tracker.SetOptions(options);

    (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
    (void)tracker.Feed({HotkeyBinding::kWin, true, false, 10});

    const auto early = tracker.Tick(500);
    CHECK(early.events.empty());
    CHECK_FALSE(early.chord_reset);

    const auto late = tracker.Tick(1500);
    REQUIRE(late.events.size() == 1);
    CHECK(late.events[0].type == EngineEventType::PttRelease);
    CHECK(late.chord_reset);

    const auto after = tracker.Feed({HotkeyBinding::kWin, false, false, 1600});
    CHECK_FALSE(after.swallow);
}

// REV-2 (P1-1 follow-up): the X11 listeners key their chord-synthesis reset
// off the result's chord_reset bit, so the bit must be set at EVERY
// ResetChord site - not only where a PttRelease event happens to be emitted.
TEST_CASE("tracker reports chord_reset at every chord reset site (REV-2)") {
    SUBCASE("fully-matched release of a PTT chord") {
        HotkeyTracker tracker = MakeTracker();
        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
        (void)tracker.Feed({HotkeyBinding::kWin, true, false, 10});
        const auto release = tracker.Feed({HotkeyBinding::kWin, false, false, 20});
        REQUIRE(release.events.size() == 1);
        CHECK(release.events[0].type == EngineEventType::PttRelease);
        CHECK(release.chord_reset);
    }

    SUBCASE("fully-matched release of a non-PTT chord emits no event but still resets") {
        HotkeyTracker tracker;
        const auto command = HotkeyBinding::Parse("Ctrl+F13", Role::CommandMode);
        REQUIRE(command.has_value());
        tracker.SetBindings({*command});
        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
        const auto press = tracker.Feed({HotkeyBinding::kF1 + 12, true, false, 10});
        REQUIRE(press.events.size() == 1);
        CHECK(press.events[0].type == EngineEventType::CommandMode);
        const auto release = tracker.Feed({HotkeyBinding::kF1 + 12, false, false, 20});
        CHECK(release.events.empty());
        CHECK(release.chord_reset);
    }

    SUBCASE("an incomplete chord draining to empty on release resets too") {
        HotkeyTracker tracker;
        const auto command = HotkeyBinding::Parse("Ctrl+F13", Role::CommandMode);
        REQUIRE(command.has_value());
        tracker.SetBindings({*command});
        (void)tracker.Feed({HotkeyBinding::kF1 + 12, true, false, 0});
        const auto release = tracker.Feed({HotkeyBinding::kF1 + 12, false, false, 10});
        CHECK(release.events.empty());
        CHECK(release.chord_reset);
    }

    SUBCASE("the stuck guard resets a non-PTT chord with no event at all") {
        HotkeyTracker tracker;
        const auto command = HotkeyBinding::Parse("Ctrl+F13", Role::CommandMode);
        REQUIRE(command.has_value());
        tracker.SetBindings({*command});
        HotkeyTracker::Options options;
        options.stuck_key_guard_ms = 1000;
        tracker.SetOptions(options);
        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});  // incomplete
        const auto early = tracker.Tick(500);
        CHECK(early.events.empty());
        CHECK_FALSE(early.chord_reset);
        const auto late = tracker.Tick(1500);
        CHECK(late.events.empty());  // non-PTT and incomplete: no PttRelease
        CHECK(late.chord_reset);
    }
}

TEST_CASE("injected events are never swallowed nor tracked") {
    HotkeyTracker tracker = MakeTracker();
    (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
    const TrackerResult injected = tracker.Feed({HotkeyBinding::kWin, true, true, 10});
    CHECK_FALSE(injected.swallow);
    CHECK(injected.events.empty());
}

TEST_CASE("altgr right alt with ctrl is not ptt when avoidance is on") {
    SUBCASE("avoidance on") {
        HotkeyTracker tracker;
        auto right_alt = HotkeyBinding::Parse("RightAlt", Role::PushToTalk);
        REQUIRE(right_alt.has_value());
        tracker.SetBindings({*right_alt});
        HotkeyTracker::Options options;
        options.avoid_altgr_conflict = true;
        tracker.SetOptions(options);

        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
        const auto result = tracker.Feed({HotkeyBinding::kRightAlt, true, false, 10});
        CHECK_FALSE(result.swallow);
        CHECK(result.events.empty());
        CHECK_FALSE(tracker.Feed({HotkeyBinding::kRightAlt, false, false, 20}).swallow);
        CHECK_FALSE(tracker.Feed({HotkeyBinding::kCtrl, false, false, 30}).swallow);

        const auto alone = tracker.Feed({HotkeyBinding::kRightAlt, true, false, 40});
        CHECK(alone.swallow);
        REQUIRE(alone.events.size() == 1);
        CHECK(alone.events[0].type == EngineEventType::PttPress);
    }
    SUBCASE("avoidance off") {
        HotkeyTracker tracker;
        auto right_alt = HotkeyBinding::Parse("RightAlt", Role::PushToTalk);
        REQUIRE(right_alt.has_value());
        tracker.SetBindings({*right_alt});
        HotkeyTracker::Options options;
        options.avoid_altgr_conflict = false;
        tracker.SetOptions(options);

        (void)tracker.Feed({HotkeyBinding::kCtrl, true, false, 0});
        const auto result = tracker.Feed({HotkeyBinding::kRightAlt, true, false, 10});
        CHECK(result.swallow);
        REQUIRE(result.events.size() == 1);
        CHECK(result.events[0].type == EngineEventType::PttPress);
    }
}

TEST_CASE("stuck-key guard always outlives the configured recording cap") {
    CHECK(HotkeyTracker::StuckKeyGuardMsForRecording(30000) == 35000);
    CHECK(HotkeyTracker::StuckKeyGuardMsForRecording(120000) == 125000);
    CHECK(HotkeyTracker::StuckKeyGuardMsForRecording(0) == 6000);
    CHECK(HotkeyTracker::StuckKeyGuardMsForRecording(
              std::numeric_limits<int>::max()) == std::numeric_limits<int>::max());
}

TEST_CASE("escape is swallowed only while cancel is armed") {
    HotkeyTracker tracker = MakeTracker();

    const auto unarmed = tracker.Feed({HotkeyBinding::kEscape, true, false, 0});
    CHECK_FALSE(unarmed.swallow);
    CHECK(unarmed.events.empty());

    tracker.SetCancelArmed(true);
    const auto armed = tracker.Feed({HotkeyBinding::kEscape, true, false, 10});
    CHECK(armed.swallow);
    REQUIRE(armed.events.size() == 1);
    CHECK(armed.events[0].type == EngineEventType::Cancel);
}

TEST_CASE("x11 auto-repeat filter drops releases inside the 50ms window") {
    X11AutoRepeatFilter filter;
    // Real press at t=0; X default auto-repeat then emits a synthetic
    // KeyRelease one repeat interval (~25ms) after each (repeat) press.
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, true, 0));
    CHECK(filter.ShouldDrop(HotkeyBinding::kWin, false, 25));
    // The paired repeat press re-arms the window for the next fake release.
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, true, 30));
    CHECK(filter.ShouldDrop(HotkeyBinding::kWin, false, 49));
}

TEST_CASE("x11 auto-repeat filter passes releases at or after 50ms") {
    X11AutoRepeatFilter filter;
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, true, 0));
    // A release 50ms or more after the press is a real release and must
    // reach the tracker (boundary: the window is strictly less than 50ms).
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, false, 50));
    // The real release consumed the press: later releases pass too.
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, false, 200));
}

TEST_CASE("x11 auto-repeat filter keys the decision by keycode") {
    X11AutoRepeatFilter filter;
    CHECK_FALSE(filter.ShouldDrop(38, true, 0));
    // A different key's release is never compared against key 38's press.
    CHECK_FALSE(filter.ShouldDrop(50, false, 20));
    CHECK(filter.ShouldDrop(38, false, 20));
}

TEST_CASE("x11 auto-repeat filter never drops a release without a press") {
    X11AutoRepeatFilter filter;
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, false, 0));
    CHECK_FALSE(filter.ShouldDrop(HotkeyBinding::kWin, false, 10));
}

TEST_CASE("load bindings derives ptt from legacy hotkey code") {
    SettingsStore store((std::filesystem::path("/tmp") / "lwf_bind_test.json").string());
    store.SetInt("hotkey_code", 165);
    const std::vector<Binding> bindings = LoadBindings(store);
    REQUIRE_FALSE(bindings.empty());
    CHECK(bindings[0].role == Role::PushToTalk);
    CHECK(bindings[0].keys.size() == 1);
    CHECK(bindings[0].keys[0] == HotkeyBinding::kRightAlt);

    store.SetString("hotkey_ptt", "Ctrl+Win");
    store.SetString("hotkey_command", "F13");
    const std::vector<Binding> expanded = LoadBindings(store);
    REQUIRE(expanded.size() == 3);
    CHECK(expanded[0].role == Role::PushToTalk);
    CHECK(expanded[0].keys.size() == 2);
    CHECK(expanded[1].role == Role::Cancel);
    CHECK(expanded[2].role == Role::CommandMode);
}

// R05-2: what learn-mode writes via Serialize ("F5") must load back as the
// same binding after a restart - before the parser fix the stored string
// was silently dropped and the PTT role came back empty.
TEST_CASE("load bindings keeps a stored f-key ptt binding across a restart") {
    SettingsStore store((std::filesystem::path("/tmp") / "lwf_bind_fkey_test.json").string());
    store.SetString("hotkey_ptt", "F5");
    const std::vector<Binding> bindings = LoadBindings(store);
    REQUIRE(bindings.size() == 2);  // F5 PTT + the default Escape cancel
    CHECK(bindings[0].role == Role::PushToTalk);
    REQUIRE(bindings[0].keys.size() == 1);
    CHECK(bindings[0].keys[0] == HotkeyBinding::kF1 + 4);
    CHECK(HotkeyBinding::Serialize(bindings[0]) == "F5");
    CHECK(bindings[1].role == Role::Cancel);
}
