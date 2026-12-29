#include <doctest/doctest.h>
#include "test_env.h"

#include "os/LinuxHotkeyRules.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using lwf::linuxplatform::hotkey::ChordTestSession;
using lwf::linuxplatform::hotkey::ChordConflict;
using lwf::linuxplatform::hotkey::TestGrab;
using lwf::linuxplatform::hotkey::TestReplyKind;

Binding Chord(const char* text) {
    const auto parsed = HotkeyBinding::Parse(text, BindingRole::PushToTalk);
    REQUIRE_MESSAGE(parsed.has_value(), text);
    return *parsed;
}

std::string TempConfig(const char* tag) {
    return lwf_test::TempPath("lwf-test-hotkey-rules-") + tag;
}

// Seeds a store with the bindings a conflict test needs (SettingsStore is
// not copyable, so the store is passed in).
void SeedStore(SettingsStore& store,
               const std::vector<std::pair<std::string, std::string>>& values) {
    for (const auto& [key, value] : values) {
        store.SetString(key, value);
    }
}

}  // namespace

TEST_CASE("every chord setting maps to its binding role and nothing else does (#85)") {
    using lwf::linuxplatform::hotkey::IsChordKey;
    using lwf::linuxplatform::hotkey::RoleForChordKey;
    CHECK(IsChordKey("hotkey_ptt"));
    CHECK(IsChordKey("hotkey_handsfree"));
    CHECK(IsChordKey("hotkey_cancel"));
    CHECK(IsChordKey("hotkey_command"));
    CHECK(IsChordKey("hotkey_paste_last"));
    // The single-key ints are not chords.
    CHECK_FALSE(IsChordKey("hotkey_keysym"));
    CHECK_FALSE(IsChordKey("hotkey_code"));
    CHECK_FALSE(IsChordKey("hotkey_evdev_enabled"));
    CHECK(RoleForChordKey("hotkey_ptt") == BindingRole::PushToTalk);
    CHECK(RoleForChordKey("hotkey_handsfree") == BindingRole::HandsFreeToggle);
    CHECK(RoleForChordKey("hotkey_cancel") == BindingRole::Cancel);
    CHECK(RoleForChordKey("hotkey_command") == BindingRole::CommandMode);
    CHECK(RoleForChordKey("hotkey_paste_last") == BindingRole::PasteLast);
    CHECK_FALSE(RoleForChordKey("hotkey_keysym").has_value());
    // The plan's binding name is one definition shared with the daemon.
    const Binding chord = Chord("Ctrl+F13");
    CHECK(lwf::linuxplatform::hotkey::BindingGrabName(chord) == "PushToTalk (Ctrl+F13)");
}

TEST_CASE("the shadowing rule: same keys and a subset or superset of modifiers (#85)") {
    using lwf::linuxplatform::hotkey::ChordsShadow;
    CHECK(ChordsShadow(Chord("Ctrl+F13"), Chord("Ctrl+F13")));
    CHECK(ChordsShadow(Chord("Ctrl+F13"), Chord("Ctrl+Shift+F13")));  // subset
    CHECK(ChordsShadow(Chord("Ctrl+Shift+F13"), Chord("Ctrl+F13")));  // superset
    CHECK(ChordsShadow(Chord("F13"), Chord("Alt+F13")));               // no modifiers is a subset
    CHECK(ChordsShadow(Chord("Alt+F13"), Chord("F13")));
    // Different main keys never shadow, whatever the modifiers.
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+F13"), Chord("Ctrl+F14")));
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+F13"), Chord("Ctrl+Shift")));
    // Disjoint modifiers on the same key do not shadow.
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+F13"), Chord("Shift+F13")));
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+F13"), Chord("Alt+F13")));
    // Modifier-only chords compare their modifier sets.
    CHECK(ChordsShadow(Chord("Ctrl"), Chord("Ctrl+Shift")));
    CHECK(ChordsShadow(Chord("Ctrl+Shift"), Chord("Ctrl")));
    CHECK_FALSE(ChordsShadow(Chord("Ctrl"), Chord("Shift")));
    CHECK(ChordsShadow(Chord("Ctrl"), Chord("Ctrl")));
    // Either physical Alt is the same family.
    CHECK(ChordsShadow(Chord("LeftAlt+F13"), Chord("RightAlt+F13")));
    CHECK(ChordsShadow(Chord("Alt+F13"), Chord("RightAlt+F13")));
    CHECK(ChordsShadow(Chord("RightAlt"), Chord("RightAlt+Shift")));
    // Key order and spelling do not matter.
    CHECK(ChordsShadow(Chord("F13+Shift+Ctrl"), Chord("ctrl+f13+shift")));
    // Two main keys: the whole set must match.
    CHECK(ChordsShadow(Chord("Ctrl+F13+F14"), Chord("F13+F14")));
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+F13+F14"), Chord("Ctrl+F13")));
}

TEST_CASE("conflicts name every other binding the chord shadows, never itself (#85)") {
    using lwf::linuxplatform::hotkey::FindChordConflicts;
    using lwf::linuxplatform::hotkey::JoinChordConflicts;
    const std::string path = TempConfig("conflicts");
    std::remove(path.c_str());
    SettingsStore store(path);
    SeedStore(store, {{"hotkey_ptt", "Ctrl+Shift+F13"},
                      {"hotkey_cancel", "Ctrl+F13"},
                      {"hotkey_command", "F14"},
                      {"hotkey_handsfree", "Shift"}});

    // Ctrl+K for push-to-talk shadows the cancel chord (equal) and the
    // hands-free Shift? No: different main keys. Only cancel.
    const std::vector<ChordConflict> one = FindChordConflicts("hotkey_ptt", Chord("Ctrl+F13"), store);
    REQUIRE(one.size() == 1);
    CHECK(one[0].key == "hotkey_cancel");
    CHECK(one[0].label == "Ctrl+F13");
    CHECK(JoinChordConflicts(one) == "cancel hotkey (Ctrl+F13)");

    // A superset of an existing chord is a conflict the other way round -
    // and so is the cancel chord below it (Ctrl+F13 is complete before
    // Ctrl+Shift+F13): both directions of the subset relation count.
    const std::vector<ChordConflict> superset =
        FindChordConflicts("hotkey_command", Chord("Ctrl+Shift+F13"), store);
    REQUIRE(superset.size() == 2);
    CHECK(superset[0].key == "hotkey_ptt");
    CHECK(superset[1].key == "hotkey_cancel");
    CHECK(JoinChordConflicts(superset) ==
          "push-to-talk hotkey (Ctrl+F13+Shift), cancel hotkey (Ctrl+F13)");

    // The binding's own current value is never reported as a conflict with
    // itself (the cancel chord below it still is).
    for (const ChordConflict& conflict :
         FindChordConflicts("hotkey_ptt", Chord("Ctrl+F13+Shift"), store)) {
        CHECK(conflict.key != "hotkey_ptt");
    }
    CHECK(FindChordConflicts("hotkey_ptt", Chord("F24"), store).empty());

    // Several others at once, in menu order, and none for an unrelated chord.
    const std::string many_path = TempConfig("many");
    std::remove(many_path.c_str());
    SettingsStore many(many_path);
    SeedStore(many, {{"hotkey_ptt", "F13"}, {"hotkey_cancel", "Shift+F13"}, {"hotkey_command", "Alt+F13"}});
    const std::vector<ChordConflict> all = FindChordConflicts("hotkey_paste_last", Chord("F13"), many);
    REQUIRE(all.size() == 3);
    CHECK(all[0].key == "hotkey_ptt");
    CHECK(all[1].key == "hotkey_cancel");
    CHECK(all[2].key == "hotkey_command");
    CHECK(FindChordConflicts("hotkey_handsfree", Chord("F24"), many).empty());

    // An unparseable value in another key is ignored, and so is an empty one.
    const std::string junk_path = TempConfig("junk");
    std::remove(junk_path.c_str());
    SettingsStore junk(junk_path);
    SeedStore(junk, {{"hotkey_cancel", "not+a+chord+"}, {"hotkey_command", ""}});
    CHECK(FindChordConflicts("hotkey_ptt", Chord("Ctrl+F13"), junk).empty());
    std::remove(TempConfig("conflicts").c_str());
    std::remove(TempConfig("many").c_str());
    std::remove(TempConfig("junk").c_str());
}

TEST_CASE("grab coverage: complete, conflicting keys, or nothing planned (#85)") {
    using lwf::linuxplatform::hotkey::CoverageOfGrabs;
    using lwf::linuxplatform::hotkey::JoinMissingKeys;
    // Ctrl+K on a two-sided layout: Control_L/Control_R keycodes under
    // both lock states (the plan's four lock variants collapsed to two here).
    const std::vector<X11KeyGrab> planned = {
        {45, 0x04, "PushToTalk (Ctrl+F13)", 0xffe3},  // K under Ctrl
        {45, 0x06, "PushToTalk (Ctrl+F13)", 0xffe3},  // ... with CapsLock
        {37, 0x00, "PushToTalk (Ctrl+F13)", 0xffe3},  // Control_L alone
        {105, 0x00, "PushToTalk (Ctrl+F13)", 0xffe4}, // Control_R alone
    };
    SUBCASE("every variant installed") {
        const auto coverage = CoverageOfGrabs(planned, planned);
        CHECK(coverage.planned);
        CHECK(coverage.complete);
        CHECK(coverage.missing_keysyms.empty());
        CHECK(JoinMissingKeys(coverage.missing_keysyms).empty());
    }
    SUBCASE("one keycode owned by another client") {
        const std::vector<X11KeyGrab> installed = {planned[0], planned[1], planned[3]};
        const auto coverage = CoverageOfGrabs(planned, installed);
        CHECK(coverage.planned);
        CHECK_FALSE(coverage.complete);
        REQUIRE(coverage.missing_keysyms.size() == 1);
        CHECK(coverage.missing_keysyms[0] == 0xffe3);
        CHECK(JoinMissingKeys(coverage.missing_keysyms) == "Ctrl");
    }
    SUBCASE("a variant missing under only one lock state still conflicts") {
        const std::vector<X11KeyGrab> installed = {planned[0], planned[2], planned[3]};
        const auto coverage = CoverageOfGrabs(planned, installed);
        CHECK_FALSE(coverage.complete);
        REQUIRE(coverage.missing_keysyms.size() == 1);
    }
    SUBCASE("nothing installed") {
        const auto coverage = CoverageOfGrabs(planned, {});
        CHECK(coverage.planned);
        CHECK_FALSE(coverage.complete);
        CHECK(coverage.missing_keysyms.size() == 2);  // Ctrl and K
    }
    SUBCASE("a chord the layout cannot resolve was never planned") {
        const std::vector<X11KeyGrab> unresolved = {{0, 0x04, "x", 0x20}};
        const auto coverage = CoverageOfGrabs(unresolved, {});
        CHECK_FALSE(coverage.planned);
        CHECK_FALSE(coverage.complete);
        CHECK(coverage.missing_keysyms.empty());
        CHECK_FALSE(CoverageOfGrabs({}, {}).complete);
    }
}

TEST_CASE("the test-chord reply vocabulary is fixed and the parser refuses everything else (#85)") {
    using lwf::linuxplatform::hotkey::FormatTestingReply;
    using lwf::linuxplatform::hotkey::FormatWaitingReply;
    using lwf::linuxplatform::hotkey::ParseTestReply;
    const auto parse = [](const std::string& line) { return ParseTestReply(line); };

    SUBCASE("every word the daemon can say parses back") {
        const auto grabbed = parse(FormatTestingReply(TestGrab::Grabbed, ""));
        REQUIRE(grabbed.has_value());
        CHECK(grabbed->kind == TestReplyKind::Testing);
        CHECK(grabbed->grab == TestGrab::Grabbed);
        CHECK(grabbed->conflict_keys.empty());

        const auto conflict = parse(FormatTestingReply(TestGrab::Conflict, "Super_L+Super_R"));
        REQUIRE(conflict.has_value());
        CHECK(conflict->kind == TestReplyKind::Testing);
        CHECK(conflict->grab == TestGrab::Conflict);
        CHECK(conflict->conflict_keys == "Super_L+Super_R");

        const auto not_grabbed = parse(FormatTestingReply(TestGrab::NotGrabbed, ""));
        REQUIRE(not_grabbed.has_value());
        CHECK(not_grabbed->grab == TestGrab::NotGrabbed);

        const auto waiting = parse(FormatWaitingReply(4));
        REQUIRE(waiting.has_value());
        CHECK(waiting->kind == TestReplyKind::Waiting);
        CHECK(waiting->seconds_left == 4);
        const auto last = parse(FormatWaitingReply(0));
        REQUIRE(last.has_value());
        CHECK(last->seconds_left == 0);

        CHECK(parse("ok: fired")->kind == TestReplyKind::Fired);
        CHECK(parse("ok: notseen")->kind == TestReplyKind::NotSeen);
    }
    SUBCASE("anything outside the vocabulary is refused") {
        for (const char* line : {
                 "ok: learn-hotkey queued", "ok: test-hotkey queued", "err: unknown command",
                 "err: busy", "err: unknown key", "err: no hotkey backend", "ok:", "ok: testing",
                 "ok: testing ", "ok: testing grabbed extra", "ok: testing  grabbed",
                 "ok: testing conflict", "ok: testing conflict ", "ok: testing conflict Super_L ",
                 " ok: testing conflict Super_L", "ok: testing NotGrabbed", "ok: waiting",
                 "ok: waiting ", "ok: waiting -1", "ok: waiting 4s", "ok: waiting 4 4",
                 "ok: waiting 1234", "ok: waiting +4", "ok: fired ", " ok: fired", "ok: Fired",
                 "ok: notseen now", "", "ok: testing grabbed\n"}) {
            INFO(line);
            CHECK_FALSE(parse(line).has_value());
        }
    }
}

TEST_CASE("the one-shot chord test session: arm, fire or time out, consume the press (#85)") {
    using Status = ChordTestSession::Status;
    ChordTestSession test;
    CHECK(test.Poll(0) == Status::Idle);
    CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttPress, 0));
    CHECK(test.SecondsLeft(0) == -1);

    SUBCASE("the chord fires inside the window and its press is consumed") {
        REQUIRE(test.Arm(BindingRole::PushToTalk, 1'000));
        CHECK_FALSE(test.Arm(BindingRole::Cancel, 1'100));  // one test at a time
        CHECK(test.role() == BindingRole::PushToTalk);
        CHECK(test.Poll(1'100) == Status::Waiting);
        CHECK(test.SecondsLeft(1'000) == 5);
        CHECK(test.SecondsLeft(5'999) == 1);
        CHECK(test.SecondsLeft(6'000) == 0);
        // Another role's event passes through to the engine.
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::Cancel, 1'200));
        CHECK(test.Poll(1'200) == Status::Waiting);
        // The PttPress is the chord firing: consumed, the test is over.
        REQUIRE(test.ConsumeEvent(EngineEventType::PttPress, 1'300));
        CHECK(test.Poll(1'300) == Status::Fired);
        // Its release is consumed too - no release without a press.
        REQUIRE(test.ConsumeEvent(EngineEventType::PttRelease, 1'400));
        // A later press/release pair is not consumed.
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttPress, 2'000));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttRelease, 2'050));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttPress, 2'100));
        // Fired outlives the window until the daemon disarms.
        CHECK(test.Poll(60'000) == Status::Fired);
        test.Disarm();
        CHECK(test.Poll(60'000) == Status::Idle);
    }
    SUBCASE("nothing fires: the window passes and the test reports not seen") {
        REQUIRE(test.Arm(BindingRole::CommandMode, 10'000));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttPress, 11'000));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttRelease, 11'000));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::Retry, 11'000));
        CHECK(test.Poll(14'999) == Status::Waiting);
        CHECK(test.Poll(15'000) == Status::NotSeen);
        CHECK(test.Poll(90'000) == Status::NotSeen);
        CHECK(test.SecondsLeft(90'000) == 0);
        test.Disarm();
        CHECK(test.Poll(90'000) == Status::Idle);
        // A fresh test can be armed again.
        REQUIRE(test.Arm(BindingRole::CommandMode, 90'001));
    }
    SUBCASE("each role fires on its own event") {
        struct Case {
            BindingRole role;
            EngineEventType firing;
            EngineEventType other;
        };
        const Case cases[] = {
            {BindingRole::PushToTalk, EngineEventType::PttPress, EngineEventType::Toggle},
            {BindingRole::HandsFreeToggle, EngineEventType::Toggle, EngineEventType::PttPress},
            {BindingRole::Cancel, EngineEventType::Cancel, EngineEventType::CommandMode},
            {BindingRole::CommandMode, EngineEventType::CommandMode, EngineEventType::Cancel},
            {BindingRole::PasteLast, EngineEventType::PasteLast, EngineEventType::Toggle},
        };
        for (const Case& item : cases) {
            CAPTURE(static_cast<int>(item.role));
            ChordTestSession per_role;
            REQUIRE(per_role.Arm(item.role, 0));
            CHECK_FALSE(per_role.ConsumeEvent(item.other, 1));
            REQUIRE(per_role.ConsumeEvent(item.firing, 2));
            CHECK(per_role.Poll(2) == Status::Fired);
        }
    }
}
