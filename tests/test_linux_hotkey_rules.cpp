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

// Review round 1, major 1: the daemon saves a captured chord under whatever
// config key the client names, so `learn-hotkey hotkey_keysym` (or any
// other token) must be refused before a session starts - nothing may reach
// config.json. The gate is the same IsChordKey list test-hotkey uses.
TEST_CASE("a learn request for a key that is not a chord setting is refused (#85)") {
    using lwf::linuxplatform::hotkey::LearnKeyRefusal;
    for (const char* key : lwf::linuxplatform::hotkey::kChordKeys) {
        INFO(key);
        CHECK_FALSE(LearnKeyRefusal(key).has_value());
    }
    for (const char* key : {"hotkey_keysym", "hotkey_code", "stt_provider", "hotkey_pt",
                            "hotkey_bogus", "HOTKEY_PTT", " hotkey_ptt", "hotkey_ptt ", "",
                            "whisper_model_path", "hotkey_evdev_enabled"}) {
        INFO(key);
        const std::optional<std::string> refusal = LearnKeyRefusal(key);
        REQUIRE(refusal.has_value());
        // A fixed reason: never the client's token echoed back.
        CHECK(*refusal == "unknown chord key");
    }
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
    // Either physical Alt is the same family next to a main key (the sides
    // of a modifier-only chord are the next test case).
    CHECK(ChordsShadow(Chord("LeftAlt+F13"), Chord("RightAlt+F13")));
    CHECK(ChordsShadow(Chord("Alt+F13"), Chord("RightAlt+F13")));
    CHECK(ChordsShadow(Chord("RightAlt"), Chord("RightAlt+Shift")));
    // Key order and spelling do not matter.
    CHECK(ChordsShadow(Chord("F13+Shift+Ctrl"), Chord("ctrl+f13+shift")));
    // Two main keys: the whole set must match.
    CHECK(ChordsShadow(Chord("Ctrl+F13+F14"), Chord("F13+F14")));
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+F13+F14"), Chord("Ctrl+F13")));
}

// Review round 1, major 3: a modifier-only chord is grabbed as the physical
// key itself and the key's own event carries its side (Alt_L -> LeftAlt,
// Alt_R -> RightAlt - the x11 keyboard model lists both as separate learned
// chords), so the two Alt keys fire independently and never shadow each
// other. With a main key the family stays merged: the state mask
// synthesizes Alt and LeftAlt for either physical key, so Alt+K and
// LeftAlt+K both match. A generic "Alt" binding matches either side (and
// never fires alone, see test_linux_hotkey_x11.cpp).
TEST_CASE("modifier-only chords: Left Alt and Right Alt are different keys (#85)") {
    using lwf::linuxplatform::hotkey::ChordsShadow;
    using lwf::linuxplatform::hotkey::FindChordConflicts;
    CHECK_FALSE(ChordsShadow(Chord("LeftAlt"), Chord("RightAlt")));
    CHECK_FALSE(ChordsShadow(Chord("RightAlt"), Chord("LeftAlt")));
    CHECK_FALSE(ChordsShadow(Chord("LeftAlt+Shift"), Chord("RightAlt+Shift")));
    CHECK_FALSE(ChordsShadow(Chord("Ctrl+LeftAlt"), Chord("Ctrl+RightAlt")));
    CHECK_FALSE(ChordsShadow(Chord("LeftAlt+Shift"), Chord("RightAlt")));
    // The generic Alt matches either side, in both directions.
    CHECK(ChordsShadow(Chord("Alt"), Chord("RightAlt")));
    CHECK(ChordsShadow(Chord("RightAlt"), Chord("Alt")));
    CHECK(ChordsShadow(Chord("Alt"), Chord("LeftAlt")));
    CHECK(ChordsShadow(Chord("Alt+Shift"), Chord("LeftAlt+Shift")));
    // The subset rule still holds within one side.
    CHECK(ChordsShadow(Chord("LeftAlt"), Chord("LeftAlt+Shift")));
    CHECK(ChordsShadow(Chord("Ctrl+RightAlt"), Chord("RightAlt")));
    CHECK(ChordsShadow(Chord("Ctrl+LeftAlt"), Chord("Ctrl")));  // Ctrl fires first
    CHECK_FALSE(ChordsShadow(Chord("LeftAlt"), Chord("Ctrl")));
    // With a main key the family is one: both physical Alts synthesize Alt.
    CHECK(ChordsShadow(Chord("LeftAlt+F13"), Chord("RightAlt+F13")));
    CHECK(ChordsShadow(Chord("LeftAlt+F13"), Chord("Alt+F13")));
    CHECK(ChordsShadow(Chord("Ctrl+RightAlt+F13"), Chord("Ctrl+LeftAlt+F13")));

    // The setup's recommended push-to-talk key is Right Alt: a user who
    // binds Left Alt for hands-free gets no warning, one who binds Right
    // Alt for hands-free does.
    const std::string path = TempConfig("altsides");
    std::remove(path.c_str());
    SettingsStore store(path.c_str());
    store.SetString("hotkey_ptt", "RightAlt");
    CHECK(FindChordConflicts("hotkey_handsfree", Chord("LeftAlt"), store).empty());
    CHECK(FindChordConflicts("hotkey_handsfree", Chord("LeftAlt+Shift"), store).empty());
    const std::vector<ChordConflict> conflicts =
        FindChordConflicts("hotkey_handsfree", Chord("RightAlt"), store);
    REQUIRE(conflicts.size() == 1);
    CHECK(conflicts[0].key == "hotkey_ptt");
    std::remove(path.c_str());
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
    // The line renders each chord for the user (DisplayChord: modifiers
    // first), not in the stored, alphabetically sorted spelling.
    CHECK(JoinChordConflicts(superset) ==
          "push-to-talk hotkey (Ctrl+Shift+F13), cancel hotkey (Ctrl+F13)");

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

// Review round 1, major 2: on a fresh install hotkey_ptt is empty and the
// effective push-to-talk chord comes from the legacy single key
// (LoadBindingsLinux: hotkey_keysym, else hotkey_code) - exactly what the
// listener grabbed. The conflict finder used to read the raw string and
// skip the empty one, so the most likely conflict (capturing the dictation
// key for another role) was never reported.
TEST_CASE("conflicts are checked against the effective bindings, not the raw strings (#85)") {
    using lwf::linuxplatform::hotkey::FindChordConflicts;
    const std::string path = TempConfig("effective");
    std::remove(path.c_str());

    SUBCASE("the legacy keysym is the push-to-talk chord while hotkey_ptt is empty") {
        SettingsStore store(path.c_str());
        store.SetString("hotkey_ptt", "");
        store.SetInt("hotkey_keysym", 0xffea);  // Right Alt (the packaged default)
        const std::vector<ChordConflict> conflicts =
            FindChordConflicts("hotkey_handsfree", Chord("RightAlt"), store);
        REQUIRE(conflicts.size() == 1);
        CHECK(conflicts[0].key == "hotkey_ptt");
        // The stored form (HotkeyBinding::Serialize); the display label is
        // pinned with DisplayChord below.
        CHECK(conflicts[0].label == "Rightalt");
        // An unrelated chord does not conflict with it, and the push-to-talk
        // row itself is never compared with its own binding.
        CHECK(FindChordConflicts("hotkey_handsfree", Chord("Ctrl+F13"), store).empty());
        CHECK(FindChordConflicts("hotkey_ptt", Chord("RightAlt"), store).empty());
    }
    SUBCASE("the Windows VK fallback (hotkey_code) is the chord when no keysym is set") {
        SettingsStore store(path.c_str());
        store.SetString("hotkey_ptt", "");
        store.SetInt("hotkey_keysym", 0);
        store.SetInt("hotkey_code", 165);  // VK_RMENU: Right Alt
        const std::vector<ChordConflict> conflicts =
            FindChordConflicts("hotkey_cancel", Chord("RightAlt"), store);
        REQUIRE(conflicts.size() == 1);
        CHECK(conflicts[0].key == "hotkey_ptt");
    }
    SUBCASE("with neither key set the code default (Ctrl+Win) is the chord") {
        SettingsStore store(path.c_str());
        store.SetString("hotkey_ptt", "");
        store.SetInt("hotkey_keysym", 0);
        store.SetInt("hotkey_code", 0);  // neither legacy key: the code default
        const std::vector<ChordConflict> conflicts =
            FindChordConflicts("hotkey_command", Chord("Ctrl+Win"), store);
        REQUIRE(conflicts.size() == 1);
        CHECK(conflicts[0].key == "hotkey_ptt");
        CHECK(conflicts[0].label == "Ctrl+Win");
    }
    SUBCASE("an explicit hotkey_ptt chord wins over the legacy keys (#57)") {
        SettingsStore store(path.c_str());
        store.SetString("hotkey_ptt", "Ctrl+F13");
        store.SetInt("hotkey_keysym", 0xffea);  // ignored beside an explicit chord
        // The legacy Right Alt is no longer bound: it conflicts with nothing.
        CHECK(FindChordConflicts("hotkey_handsfree", Chord("RightAlt"), store).empty());
        const std::vector<ChordConflict> conflicts =
            FindChordConflicts("hotkey_handsfree", Chord("Ctrl+Shift+F13"), store);
        REQUIRE(conflicts.size() == 1);
        CHECK(conflicts[0].key == "hotkey_ptt");
        CHECK(conflicts[0].label == "Ctrl+F13");
    }
    std::remove(path.c_str());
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

// Review round 1, major 4: the resolver used to switch on the session's
// state before looking at which chord key was asked for, so a request could
// be answered from another chord's test - "waiting" for a test of another
// role (whose chord was then NOT consumed, so testing hands-free started a
// hands-free recording), or a stale "fired"/"notseen" for a chord the user
// was never asked to press. The whole decision is AnswerChordTest, pure:
// the Xlib lookups (the chord's grab coverage) are passed in.
// Review round 1, major 5: the binding parser stores letters and digits as
// their code (Ctrl+K is "Ctrl+0x4b"), and the TUI, the conflict message and
// the setup showed exactly that. DisplayChord renders the stored form as
// the key names the user pressed - display only: config.json, learn.status
// and the socket reply keep the stored text, which is also what the editor
// starts from and what the listener names its grabs by.
TEST_CASE("a stored chord is shown by its key names, not its codes (#85)") {
    using lwf::linuxplatform::hotkey::DisplayChord;
    using lwf::linuxplatform::hotkey::JoinChordConflicts;
    CHECK(DisplayChord("Ctrl+0x4b") == "Ctrl+K");
    CHECK(DisplayChord("0x4b") == "K");
    CHECK(DisplayChord("0x31") == "1");
    CHECK(DisplayChord("0x30") == "0");
    CHECK(DisplayChord("0x41") == "A");
    CHECK(DisplayChord("Leftalt") == "LeftAlt");
    CHECK(DisplayChord("Rightalt") == "RightAlt");
    CHECK(DisplayChord("Alt") == "Alt");
    CHECK(DisplayChord("Ctrl+RightAlt") == "Ctrl+RightAlt");
    // Both Alt sides in one chord are shown as both sides, never as the
    // generic "Alt" that either single side also matches; the order is
    // fixed whatever order the stored chord lists them in.
    CHECK(DisplayChord("LeftAlt+RightAlt") == "LeftAlt+RightAlt");
    CHECK(DisplayChord("Rightalt+Leftalt") == "LeftAlt+RightAlt");
    CHECK(DisplayChord("Ctrl+LeftAlt+RightAlt") == "Ctrl+LeftAlt+RightAlt");
    CHECK(DisplayChord("LeftAlt+RightAlt+0x4b") == "LeftAlt+RightAlt+K");
    CHECK(DisplayChord("Ctrl+Shift+F13") == "Ctrl+Shift+F13");
    CHECK(DisplayChord("0x74") == "F5");  // the F-key VK is its keysym offset
    CHECK(DisplayChord("f5") == "F5");
    CHECK(DisplayChord("0xd") == "Enter");
    CHECK(DisplayChord("0x20") == "Space");
    CHECK(DisplayChord("0x2d") == "Insert");
    CHECK(DisplayChord("Super+0x4b") == "Win+K");
    CHECK(DisplayChord("escape") == "Escape");
    // An unknown code keeps its stored spelling - never a blank or a guess.
    CHECK(DisplayChord("Ctrl+0xf9") == "Ctrl+0xf9");
    CHECK(DisplayChord("0xf9") == "0xf9");
    // Text that is not a chord is returned unchanged (the caller shows what
    // it was given).
    CHECK(DisplayChord("not+a+chord") == "not+a+chord");
    CHECK(DisplayChord("") == "");
    CHECK(DisplayChord(" ") == " ");
    // A learned Alt chord carries the generic Alt and the left code (the
    // state mask synthesizes both): one Alt is shown, modifiers first.
    CHECK(DisplayChord("0x4b+Alt+Ctrl+Leftalt") == "Ctrl+Alt+K");
    CHECK(DisplayChord("0x4b+Alt") == "Alt+K");
    CHECK(DisplayChord("0x4b+Rightalt") == "Alt+K");
    // Modifier order is fixed whatever the stored order.
    CHECK(DisplayChord("0x4b+Win+Alt+Shift+Ctrl") == "Ctrl+Shift+Alt+Win+K");
    // The conflict line renders the other binding the same way.
    const std::vector<ChordConflict> conflicts = {{"hotkey_cancel", "Ctrl+0x4b"},
                                                  {"hotkey_ptt", "Rightalt"}};
    CHECK(JoinChordConflicts(conflicts) == "cancel hotkey (Ctrl+K), push-to-talk hotkey (RightAlt)");
}

TEST_CASE("the test-hotkey answer belongs to the requested chord, never to another session (#85)") {
    using Status = ChordTestSession::Status;
    using lwf::linuxplatform::hotkey::AnswerChordTest;
    using lwf::linuxplatform::hotkey::ChordTestAnswer;
    using lwf::linuxplatform::hotkey::CoverageOfGrabs;
    using lwf::linuxplatform::hotkey::GrabCoverage;
    const GrabCoverage complete = CoverageOfGrabs({{45, 0x04, "x", 0x4b}}, {{45, 0x04, "x", 0x4b}});
    REQUIRE(complete.complete);
    const GrabCoverage conflict = CoverageOfGrabs({{45, 0x04, "x", 0x4b}}, {});
    const GrabCoverage nothing_planned = CoverageOfGrabs({}, {});  // the cancel chord while idle (D-6)
    using Kind = ChordTestAnswer::Kind;

    SUBCASE("a request for another role than the armed one drops it and arms its own") {
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::PushToTalk, 1'000));
        // Esc in the TUI ended its wait; Enter on Test under hands-free.
        const ChordTestAnswer answer =
            AnswerChordTest(test, BindingRole::HandsFreeToggle, 2'000, complete);
        CHECK(answer.kind == Kind::Armed);
        CHECK(answer.reply == "ok: testing grabbed");
        CHECK(answer.grab == TestGrab::Grabbed);
        CHECK(test.armed());
        CHECK(test.role() == BindingRole::HandsFreeToggle);
        // The hands-free chord is consumed by its own test: no recording
        // starts, and the old test's chord is no longer swallowed.
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttPress, 2'100));
        REQUIRE(test.ConsumeEvent(EngineEventType::Toggle, 2'200));
    }
    SUBCASE("a terminal result of another role is never handed out") {
        for (const Status retained : {Status::Fired, Status::NotSeen}) {
            CAPTURE(static_cast<int>(retained));
            ChordTestSession test;
            REQUIRE(test.Arm(BindingRole::PushToTalk, 1'000));
            if (retained == Status::Fired) {
                REQUIRE(test.ConsumeEvent(EngineEventType::PttPress, 1'500));
            } else {
                CHECK(test.Poll(6'000) == Status::NotSeen);
            }
            const ChordTestAnswer answer =
                AnswerChordTest(test, BindingRole::CommandMode, 6'100, complete);
            CHECK(answer.kind == Kind::Armed);
            CHECK(answer.reply == "ok: testing grabbed");
            CHECK(test.role() == BindingRole::CommandMode);
            CHECK(test.armed());
        }
    }
    SUBCASE("the same role adopts the running test and reads its result once") {
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::PasteLast, 1'000));
        const ChordTestAnswer waiting =
            AnswerChordTest(test, BindingRole::PasteLast, 2'000, complete);
        CHECK(waiting.kind == Kind::Waiting);
        CHECK(waiting.reply == "ok: waiting 4");
        CHECK(test.armed());
        REQUIRE(test.ConsumeEvent(EngineEventType::PasteLast, 2'500));
        const ChordTestAnswer fired = AnswerChordTest(test, BindingRole::PasteLast, 2'600, complete);
        CHECK(fired.kind == Kind::Fired);
        CHECK(fired.reply == "ok: fired");
        CHECK_FALSE(test.armed());
        CHECK(test.Poll(2'700) == Status::Idle);  // handed out exactly once
        // The next request arms afresh.
        CHECK(AnswerChordTest(test, BindingRole::PasteLast, 2'800, complete).kind == Kind::Armed);
    }
    SUBCASE("a window that passed unpolled ends by the request, and the request arms afresh") {
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::PushToTalk, 1'000));
        const ChordTestAnswer answer =
            AnswerChordTest(test, BindingRole::PushToTalk, 6'001, complete);
        CHECK(answer.kind == Kind::NotSeen);
        CHECK(answer.reply == "ok: notseen");
        CHECK_FALSE(test.armed());
        CHECK(test.Poll(6'002) == Status::Idle);
    }
    SUBCASE("the grab state rides on a fresh arm only") {
        ChordTestSession idle_cancel;
        // The documented state of the cancel chord while idle: D-6 keeps it
        // out of the plan, so nothing is planned and the reply says not
        // grabbed - the TUI explains that it is grabbed only while
        // dictating. The session is armed all the same (the loop grabs it).
        const ChordTestAnswer cancel =
            AnswerChordTest(idle_cancel, BindingRole::Cancel, 0, nothing_planned);
        CHECK(cancel.kind == Kind::Armed);
        CHECK(cancel.reply == "ok: testing notgrabbed");
        CHECK(cancel.grab == TestGrab::NotGrabbed);
        CHECK(cancel.conflict_keys.empty());
        CHECK(idle_cancel.armed());
        CHECK(idle_cancel.role() == BindingRole::Cancel);

        ChordTestSession partial;
        const ChordTestAnswer conflicting =
            AnswerChordTest(partial, BindingRole::PushToTalk, 0, conflict);
        CHECK(conflicting.kind == Kind::Armed);
        CHECK(conflicting.grab == TestGrab::Conflict);
        CHECK(conflicting.conflict_keys == "K");
        CHECK(conflicting.reply == "ok: testing conflict K");

        ChordTestSession no_state;
        const ChordTestAnswer ungrabbed =
            AnswerChordTest(no_state, BindingRole::PushToTalk, 0, std::nullopt);
        CHECK(ungrabbed.reply == "ok: testing notgrabbed");
        CHECK(no_state.armed());
        // Every reply parses back on the client side.
        CHECK(lwf::linuxplatform::hotkey::ParseTestReply(cancel.reply).has_value());
        CHECK(lwf::linuxplatform::hotkey::ParseTestReply(conflicting.reply).has_value());
        CHECK(lwf::linuxplatform::hotkey::ParseTestReply(ungrabbed.reply).has_value());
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

// The blocker of review round 1: nothing on the daemon ended a test whose
// client stopped polling (Esc in the TUI, the TUI closing), so the cancel
// chord stayed grabbed and the tested chord was silently consumed until the
// daemon restarted. The window ends on the daemon's own clock.
TEST_CASE("a test session expires without a client and never consumes past its window (#85)") {
    using Status = ChordTestSession::Status;
    using lwf::linuxplatform::hotkey::kChordTestWindowMs;
    using lwf::linuxplatform::hotkey::ServiceChordTest;
    const std::int64_t armed_at = 1'000;
    const std::int64_t end = armed_at + kChordTestWindowMs;

    SUBCASE("the chord's own event is not consumed at or after the window") {
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::PushToTalk, armed_at));
        REQUIRE(test.ConsumeEvent(EngineEventType::PttPress, end - 1));  // inside: consumed
        ChordTestSession late;
        REQUIRE(late.Arm(BindingRole::HandsFreeToggle, armed_at));
        CHECK_FALSE(late.ConsumeEvent(EngineEventType::Toggle, end));
        CHECK_FALSE(late.ConsumeEvent(EngineEventType::Toggle, end + 1));
        CHECK_FALSE(late.ConsumeEvent(EngineEventType::PttPress, end + 2));
        // The side effects are over: the loop drops the cancel chord's grab.
        CHECK_FALSE(late.armed());
        // The result stays for the client that asks for it - once.
        CHECK(late.Poll(end + 3) == Status::NotSeen);
        CHECK_FALSE(late.armed());
        late.Disarm();
        CHECK(late.Poll(end + 4) == Status::Idle);
    }

    SUBCASE("the loop's per-pass poll ends the window with no client at all") {
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::Cancel, armed_at));
        // While the window is open the loop keeps the cancel chord grabbed.
        CHECK(ServiceChordTest(test, armed_at + 10));
        CHECK(test.armed());
        CHECK(ServiceChordTest(test, end - 1));
        // The first pass at or after the window: the grab is dropped, the
        // chord is no longer consumed, and the result waits for a client.
        CHECK_FALSE(ServiceChordTest(test, end));
        CHECK_FALSE(test.armed());
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::Cancel, end));
        CHECK(test.Poll(end + 50) == Status::NotSeen);
        CHECK_FALSE(ServiceChordTest(test, end + 50));
        // A non-cancel test never keeps the cancel chord grabbed.
        ChordTestSession ptt;
        REQUIRE(ptt.Arm(BindingRole::PushToTalk, armed_at));
        CHECK_FALSE(ServiceChordTest(ptt, armed_at + 10));
        CHECK(ptt.armed());
    }

    SUBCASE("a fired test stops acting at once, with or without a client") {
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::Cancel, armed_at));
        REQUIRE(test.ConsumeEvent(EngineEventType::Cancel, armed_at + 500));
        // Escape fired: nothing is consumed any more and the grab goes, but
        // the result is kept until the client reads it.
        CHECK_FALSE(test.armed());
        CHECK_FALSE(ServiceChordTest(test, armed_at + 501));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::Cancel, armed_at + 600));
        CHECK(test.Poll(armed_at + 700) == Status::Fired);
        CHECK(test.Poll(end + 9'999) == Status::Fired);
        test.Disarm();
        CHECK(test.Poll(end + 10'000) == Status::Idle);
        // Nothing can be armed while a result waits to be read.
        ChordTestSession waiting;
        REQUIRE(waiting.Arm(BindingRole::PasteLast, armed_at));
        CHECK_FALSE(waiting.Arm(BindingRole::CommandMode, armed_at + 1));
        waiting.Poll(end);
        CHECK_FALSE(waiting.Arm(BindingRole::CommandMode, end + 1));
        waiting.Disarm();
        REQUIRE(waiting.Arm(BindingRole::CommandMode, end + 2));
    }

    SUBCASE("the release of a consumed press is swallowed after the test ended") {
        // The client polls at 5 Hz and the resolver disarms a fired test as
        // it reads it, so a chord held longer than ~200 ms used to deliver
        // its release to the engine without the press.
        ChordTestSession test;
        REQUIRE(test.Arm(BindingRole::PushToTalk, armed_at));
        REQUIRE(test.ConsumeEvent(EngineEventType::PttPress, armed_at + 100));
        CHECK(test.Poll(armed_at + 100) == Status::Fired);
        test.Disarm();  // the client read "fired"
        CHECK(test.Poll(armed_at + 200) == Status::Idle);
        REQUIRE(test.ConsumeEvent(EngineEventType::PttRelease, armed_at + 400));
        CHECK_FALSE(test.ConsumeEvent(EngineEventType::PttRelease, armed_at + 450));
        // ... and past the window, and across a new test.
        ChordTestSession held;
        REQUIRE(held.Arm(BindingRole::PushToTalk, armed_at));
        REQUIRE(held.ConsumeEvent(EngineEventType::PttPress, end - 10));
        REQUIRE(held.Arm(BindingRole::Cancel, end + 10) == false);
        held.Disarm();
        REQUIRE(held.Arm(BindingRole::Cancel, end + 20));
        REQUIRE(held.ConsumeEvent(EngineEventType::PttRelease, end + 30));
        CHECK_FALSE(held.ConsumeEvent(EngineEventType::PttRelease, end + 40));
        // A release never swallows a later press's release: a new press
        // that passes to the engine owns the next release.
        ChordTestSession stale;
        REQUIRE(stale.Arm(BindingRole::PushToTalk, armed_at));
        REQUIRE(stale.ConsumeEvent(EngineEventType::PttPress, armed_at + 10));
        stale.Disarm();
        CHECK_FALSE(stale.ConsumeEvent(EngineEventType::PttPress, armed_at + 20));  // a real dictation
        CHECK_FALSE(stale.ConsumeEvent(EngineEventType::PttRelease, armed_at + 30));  // its release
        // The swallow is one-shot per consumed press.
        ChordTestSession other_role;
        REQUIRE(other_role.Arm(BindingRole::HandsFreeToggle, armed_at));
        REQUIRE(other_role.ConsumeEvent(EngineEventType::Toggle, armed_at + 10));
        CHECK_FALSE(other_role.ConsumeEvent(EngineEventType::PttRelease, armed_at + 20));
    }
}
