#pragma once

// Issue #85: the pure, Xlib-free rules behind press-to-capture - shared by
// the daemon (src/main.cpp), the settings TUI model and the setup flow, and
// pinned headless by tests/test_linux_hotkey_rules.cpp.
//
//  - the chord-valued config keys the settings expose (kChordKeys) and the
//    binding role each one drives;
//  - the shadowing rule that warns before a captured chord is kept;
//  - the grab-coverage rule that says whether every planned X11 grab of a
//    chord is installed, and which keys are not;
//  - the fixed vocabulary of the `test-hotkey` trigger-socket reply and its
//    parser (which refuses everything else);
//  - the daemon-side one-shot "did the chord fire" session.

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/SettingsStore.h"
#include "os/LinuxHotkeyListener.h"  // X11KeyGrab (plain struct, no Xlib)
#include "os/LinuxPlatform.h"        // LoadBindingsLinux (the effective bindings; no Xlib)

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace lwf::linuxplatform::hotkey {

// Every chord the settings expose, in menu order. hotkey_keysym and
// hotkey_code are single-key ints (the legacy X11 keysym and the Windows VK),
// not chords, and are not press-to-capturable.
inline constexpr const char* kChordKeys[] = {"hotkey_ptt", "hotkey_handsfree", "hotkey_cancel",
                                             "hotkey_command", "hotkey_paste_last"};
// The key a bare `learn-hotkey` (no argument) captures for - #81's contract.
inline constexpr const char* kDefaultChordKey = "hotkey_ptt";

inline bool IsChordKey(const std::string& key) {
    for (const char* chord_key : kChordKeys) {
        if (key == chord_key) {
            return true;
        }
    }
    return false;
}

// The `ignored` reason a `learn-hotkey <key>` request is refused with, or
// nullopt when the key is one the daemon may save a chord under. The daemon
// writes the captured chord under the key the client names, so a key outside
// kChordKeys (hotkey_keysym, stt_provider, a typo) must never start a
// session: `learn-hotkey stt_provider` would otherwise put "RightAlt" where
// a provider name is expected. The same IsChordKey list gates `test-hotkey`
// ("err: unknown key"). The reason is a fixed sentence - the client's token
// is never echoed into learn.status or the log. Pure - the daemon's
// RequestHotkeyLearn decides through it.
inline std::optional<std::string> LearnKeyRefusal(const std::string& key) {
    if (IsChordKey(key)) {
        return std::nullopt;
    }
    return std::string("unknown chord key");
}

inline std::optional<BindingRole> RoleForChordKey(const std::string& key) {
    if (key == "hotkey_ptt") {
        return BindingRole::PushToTalk;
    }
    if (key == "hotkey_handsfree") {
        return BindingRole::HandsFreeToggle;
    }
    if (key == "hotkey_cancel") {
        return BindingRole::Cancel;
    }
    if (key == "hotkey_command") {
        return BindingRole::CommandMode;
    }
    if (key == "hotkey_paste_last") {
        return BindingRole::PasteLast;
    }
    return std::nullopt;
}

// The user-facing name of a chord key for sentences and warning rows.
inline const char* ChordKeyLabel(const std::string& key) {
    if (key == "hotkey_ptt") {
        return "push-to-talk hotkey";
    }
    if (key == "hotkey_handsfree") {
        return "hands-free hotkey";
    }
    if (key == "hotkey_cancel") {
        return "cancel hotkey";
    }
    if (key == "hotkey_command") {
        return "command-mode hotkey";
    }
    if (key == "hotkey_paste_last") {
        return "paste-last hotkey";
    }
    return "hotkey";
}

// The name PlanX11Grabs stamps on every grab of a binding; the daemon builds
// the same string to ask the listener for one binding's coverage.
inline std::string BindingGrabName(const Binding& binding) {
    return std::string(ToString(binding.role)) + " (" + HotkeyBinding::Serialize(binding) + ")";
}

// --- the shadowing rule ------------------------------------------------------

// The modifier family a core VK belongs to (0 for a non-modifier). Alt, LeftAlt
// and RightAlt are one family; for modifier-only chords ChordsShadow still
// tells the two physical Alt keys apart through ChordShape::alt_sides.
inline std::uint32_t ModifierFamily(std::uint32_t vk) {
    if (vk == HotkeyBinding::kCtrl) {
        return 1;
    }
    if (vk == HotkeyBinding::kShift) {
        return 2;
    }
    if (vk == HotkeyBinding::kAlt || vk == HotkeyBinding::kLeftAlt ||
        vk == HotkeyBinding::kRightAlt) {
        return 3;
    }
    if (vk == HotkeyBinding::kWin) {
        return 4;
    }
    return 0;
}

struct ChordShape {
    std::set<std::uint32_t> main_keys;  // non-modifier VKs
    std::set<std::uint32_t> modifiers;  // modifier families
    // Modifier-only chords only: the physical Alt keys the chord uses
    // (kLeftAlt, kRightAlt; the generic kAlt stands for both). Empty for a
    // chord with a main key or without any Alt.
    std::set<std::uint32_t> alt_sides;
};

inline ChordShape ShapeOf(const Binding& binding) {
    ChordShape shape;
    const bool modifier_only = std::none_of(
        binding.keys.begin(), binding.keys.end(), [](std::uint32_t vk) {
            return ModifierFamily(vk) == 0;
        });
    for (const std::uint32_t vk : binding.keys) {
        const std::uint32_t family = ModifierFamily(vk);
        if (family != 0) {
            shape.modifiers.insert(family);
        } else {
            shape.main_keys.insert(vk);
        }
        if (modifier_only && family == 3) {
            if (vk == HotkeyBinding::kLeftAlt) {
                shape.alt_sides.insert(HotkeyBinding::kLeftAlt);
            } else if (vk == HotkeyBinding::kRightAlt) {
                shape.alt_sides.insert(HotkeyBinding::kRightAlt);
            } else {
                shape.alt_sides.insert(HotkeyBinding::kLeftAlt);
                shape.alt_sides.insert(HotkeyBinding::kRightAlt);
            }
        }
    }
    return shape;
}

// True when one chord shadows the other: the same main keys, and one chord's
// modifiers are a subset of the other's (equal chords included). The subset
// chord is complete before the superset can be, so pressing the superset
// fires the subset first and the two can never both be useful (Ctrl shadows
// Ctrl+Shift+K). Modifier-only chords compare their modifier sets the same
// way (Ctrl shadows Ctrl+Shift; Ctrl and Shift do not shadow) - with one
// exception: their Alt keys must share a side. A modifier-only chord is
// grabbed as the physical key itself and the key's own event carries its
// side, so Left Alt and Right Alt fire independently and never shadow each
// other (review round 1, major 3); a generic Alt binding matches either.
// With a main key the Alt family stays merged: the event's state mask
// synthesizes Alt and LeftAlt for either physical key, so Alt+K and
// LeftAlt+K both match.
inline bool ChordsShadow(const Binding& a, const Binding& b) {
    const ChordShape shape_a = ShapeOf(a);
    const ChordShape shape_b = ShapeOf(b);
    if (shape_a.main_keys != shape_b.main_keys) {
        return false;
    }
    if (!shape_a.alt_sides.empty() && !shape_b.alt_sides.empty()) {
        const bool shares_side = std::any_of(
            shape_a.alt_sides.begin(), shape_a.alt_sides.end(),
            [&shape_b](std::uint32_t side) { return shape_b.alt_sides.count(side) != 0; });
        if (!shares_side) {
            return false;
        }
    }
    return std::includes(shape_a.modifiers.begin(), shape_a.modifiers.end(),
                         shape_b.modifiers.begin(), shape_b.modifiers.end()) ||
           std::includes(shape_b.modifiers.begin(), shape_b.modifiers.end(),
                         shape_a.modifiers.begin(), shape_a.modifiers.end());
}

struct ChordConflict {
    std::string key;    // the OTHER binding's config key
    std::string label;  // its chord, as stored (HotkeyBinding::Serialize); render with DisplayChord
};

// The config key a binding role is saved under (RoleForChordKey's inverse).
inline std::optional<std::string> ChordKeyForRole(BindingRole role) {
    for (const char* chord_key : kChordKeys) {
        if (RoleForChordKey(chord_key) == role) {
            return std::string(chord_key);
        }
    }
    return std::nullopt;
}

// Every OTHER configured binding that `chord` (about to be saved under
// `key`) shadows or is shadowed by. The binding under `key` itself is not
// compared with the chord.
// INVARIANT: the comparison is against the EFFECTIVE bindings - what
// LoadBindingsLinux hands the listener, so an empty hotkey_ptt still counts
// through its fallback (the legacy hotkey_keysym / hotkey_code single key,
// else the code default Ctrl+Win). Reading the raw strings skipped the empty
// one, and on a fresh install that hid the most likely conflict: capturing
// the dictation key for another role (review round 1, major 2). Pure.
inline std::vector<ChordConflict> FindChordConflicts(const std::string& key, const Binding& chord,
                                                     const SettingsStore& store) {
    const std::optional<BindingRole> own_role = RoleForChordKey(key);
    std::vector<ChordConflict> conflicts;
    for (const Binding& other : lwf::linuxplatform::LoadBindingsLinux(store)) {
        if (own_role.has_value() && other.role == *own_role) {
            continue;
        }
        if (!ChordsShadow(chord, other)) {
            continue;
        }
        const std::optional<std::string> other_key = ChordKeyForRole(other.role);
        if (!other_key.has_value()) {
            continue;
        }
        conflicts.push_back(ChordConflict{*other_key, HotkeyBinding::Serialize(other)});
    }
    return conflicts;
}

// The user-facing label of a stored chord (HotkeyBinding::Serialize output
// or text typed into a settings row): every key by the name of the key the
// user pressed. The core VK goes through CoreVkToKeysym and
// KeysymDisplayName, so letters and digits read as "K" and "1" instead of
// their codes "0x4b" and "0x31", which the binding parser stores and core's
// own names spell. Next to a main key the Alt family is shown as one Alt (a
// learned Alt chord carries both the generic Alt and the left code); a
// modifier-only Alt chord keeps its side ("LeftAlt" / "RightAlt"). Modifiers
// come first, in a fixed order.
// INVARIANT: display only. config.json, learn.status, the trigger-socket
// reply and the listener's grab names keep the stored text - the settings
// editor starts from it (the parser takes "0x4b", not "K"), and an older
// build reads it back unchanged. Text that does not parse, and a code the
// Linux key table does not know, are shown as stored. Pure, Xlib-free.
inline std::string DisplayChord(const std::string& stored) {
    const std::optional<Binding> parsed = HotkeyBinding::Parse(stored, BindingRole::PushToTalk);
    if (!parsed.has_value()) {
        return stored;
    }
    const auto name_of = [](std::uint32_t vk) -> std::string {
        if (vk == HotkeyBinding::kSpace) {
            return "Space";  // the keysym's display name is a bare space
        }
        const std::uint32_t keysym = lwf::linuxkeys::CoreVkToKeysym(vk);
        if (keysym == 0) {
            // The same spelling Serialize gives an unknown code.
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "0x%x", vk);
            return buffer;
        }
        return lwf::linuxkeys::KeysymDisplayName(keysym);
    };
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    std::set<std::uint32_t> alt_sides;
    bool win = false;
    std::vector<std::string> main_keys;
    for (const std::uint32_t vk : parsed->keys) {
        switch (vk) {
            case HotkeyBinding::kCtrl:
                ctrl = true;
                break;
            case HotkeyBinding::kShift:
                shift = true;
                break;
            case HotkeyBinding::kAlt:
                alt = true;
                break;
            case HotkeyBinding::kLeftAlt:
            case HotkeyBinding::kRightAlt:
                alt = true;
                alt_sides.insert(vk);
                break;
            case HotkeyBinding::kWin:
                win = true;
                break;
            default:
                main_keys.push_back(name_of(vk));
                break;
        }
    }
    std::string label;
    const auto add = [&label](const std::string& name) {
        if (!label.empty()) {
            label += "+";
        }
        label += name;
    };
    if (ctrl) {
        add("Ctrl");
    }
    if (shift) {
        add("Shift");
    }
    if (alt) {
        if (main_keys.empty() && alt_sides.size() == 1) {
            add(*alt_sides.begin() == HotkeyBinding::kLeftAlt ? "LeftAlt" : "RightAlt");
        } else if (alt_sides.size() == 2) {
            // Both sides held: name them both. A bare "Alt" is the label of
            // the generic modifier, which either single side also matches.
            add("LeftAlt");
            add("RightAlt");
        } else {
            add("Alt");
        }
    }
    if (win) {
        add("Win");
    }
    for (const std::string& main_key : main_keys) {
        add(main_key);
    }
    return label;
}

// One line naming the conflicts ("push-to-talk hotkey (Ctrl+K)").
inline std::string JoinChordConflicts(const std::vector<ChordConflict>& conflicts) {
    std::string joined;
    for (const ChordConflict& conflict : conflicts) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += std::string(ChordKeyLabel(conflict.key)) + " (" + DisplayChord(conflict.label) +
                  ")";
    }
    return joined;
}

// --- grab coverage -----------------------------------------------------------

struct GrabCoverage {
    bool planned = false;                        // the layout resolved at least one keycode
    bool complete = false;                       // every planned variant is installed
    std::vector<std::uint32_t> missing_keysyms;  // keysyms with a variant NOT installed
};

// A planned variant is installed when an installed grab has its keycode and
// its modifier mask. Candidates with keycode 0 were never planned
// (PlanX11Grabs skips them), so an empty candidate list means the chord
// cannot be grabbed on this layout at all. Pure.
inline GrabCoverage CoverageOfGrabs(const std::vector<X11KeyGrab>& candidates,
                                    const std::vector<X11KeyGrab>& installed) {
    GrabCoverage coverage;
    std::set<std::uint32_t> missing;
    for (const X11KeyGrab& candidate : candidates) {
        if (candidate.keycode == 0) {
            continue;
        }
        coverage.planned = true;
        const bool present = std::any_of(installed.begin(), installed.end(),
                                         [&candidate](const X11KeyGrab& grab) {
                                             return grab.keycode == candidate.keycode &&
                                                    grab.modifiers == candidate.modifiers;
                                         });
        if (!present) {
            missing.insert(candidate.keysym);
        }
    }
    coverage.missing_keysyms.assign(missing.begin(), missing.end());
    coverage.complete = coverage.planned && coverage.missing_keysyms.empty();
    return coverage;
}

// The user-facing key list of a coverage ("Super_L+Super_R").
inline std::string JoinMissingKeys(const std::vector<std::uint32_t>& missing_keysyms) {
    std::string joined;
    for (const std::uint32_t keysym : missing_keysyms) {
        if (!joined.empty()) {
            joined += "+";
        }
        joined += lwf::linuxkeys::KeysymDisplayName(keysym);
    }
    return joined;
}

inline constexpr const char* kTestCommand = "test-hotkey";

// --- the fixed test-reply vocabulary ------------------------------------------

enum class TestReplyKind { Testing, Fired, Waiting, NotSeen };
enum class TestGrab { Grabbed, Conflict, NotGrabbed };

struct TestReply {
    TestReplyKind kind = TestReplyKind::Waiting;
    TestGrab grab = TestGrab::Grabbed;  // Testing only
    std::string conflict_keys;          // Testing + Conflict only
    int seconds_left = 0;               // Waiting only
};

// Daemon side. `conflict_keys` must be non-empty for Conflict.
inline std::string FormatTestingReply(TestGrab grab, const std::string& conflict_keys) {
    switch (grab) {
        case TestGrab::Grabbed:
            return "ok: testing grabbed";
        case TestGrab::Conflict:
            return "ok: testing conflict " + conflict_keys;
        case TestGrab::NotGrabbed:
            return "ok: testing notgrabbed";
    }
    return "err: unknown command";
}

inline std::string FormatWaitingReply(int seconds_left) {
    return "ok: waiting " + std::to_string(seconds_left);
}

// Client side: parses the daemon's reply to `test-hotkey <key>`. The
// vocabulary is exactly: "ok: testing grabbed", "ok: testing conflict <keys>"
// (keys non-empty, no padding), "ok: testing notgrabbed", "ok: waiting <n>"
// (n a plain non-negative decimal), "ok: fired", "ok: notseen". Anything
// else - an older daemon's "ok: ... queued", an error line, a truncated or
// padded line, trailing text - is refused: nullopt. Pure.
inline std::optional<TestReply> ParseTestReply(const std::string& reply) {
    const auto is_number = [](const std::string& text) {
        return !text.empty() &&
               std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    TestReply parsed;
    if (reply == "ok: testing grabbed") {
        parsed.kind = TestReplyKind::Testing;
        parsed.grab = TestGrab::Grabbed;
        return parsed;
    }
    if (reply == "ok: testing notgrabbed") {
        parsed.kind = TestReplyKind::Testing;
        parsed.grab = TestGrab::NotGrabbed;
        return parsed;
    }
    const std::string conflict_prefix = "ok: testing conflict ";
    if (reply.rfind(conflict_prefix, 0) == 0) {
        const std::string keys = reply.substr(conflict_prefix.size());
        if (keys.empty() || keys.front() == ' ' || keys.back() == ' ') {
            return std::nullopt;
        }
        parsed.kind = TestReplyKind::Testing;
        parsed.grab = TestGrab::Conflict;
        parsed.conflict_keys = keys;
        return parsed;
    }
    const std::string waiting_prefix = "ok: waiting ";
    if (reply.rfind(waiting_prefix, 0) == 0) {
        const std::string count = reply.substr(waiting_prefix.size());
        if (!is_number(count) || count.size() > 3) {
            return std::nullopt;
        }
        parsed.kind = TestReplyKind::Waiting;
        parsed.seconds_left = std::stoi(count);
        return parsed;
    }
    if (reply == "ok: fired") {
        parsed.kind = TestReplyKind::Fired;
        return parsed;
    }
    if (reply == "ok: notseen") {
        parsed.kind = TestReplyKind::NotSeen;
        return parsed;
    }
    return std::nullopt;
}

// --- the daemon-side one-shot test session ------------------------------------

// How long an armed test waits for the chord.
inline constexpr std::int64_t kChordTestWindowMs = 5'000;

// The binding role an engine event reports for; nullopt for an event that is
// not a chord firing (PttRelease, the trigger socket's Retry, Quit).
inline std::optional<BindingRole> RoleOfEvent(EngineEventType type) {
    switch (type) {
        case EngineEventType::PttPress:
            return BindingRole::PushToTalk;
        case EngineEventType::Toggle:
            return BindingRole::HandsFreeToggle;
        case EngineEventType::Cancel:
            return BindingRole::Cancel;
        case EngineEventType::CommandMode:
            return BindingRole::CommandMode;
        case EngineEventType::PasteLast:
            return BindingRole::PasteLast;
        case EngineEventType::PttRelease:
        case EngineEventType::Retry:
        case EngineEventType::Quit:
            return std::nullopt;
    }
    return std::nullopt;
}

// The daemon's one-shot "did the chord fire in the next N seconds" session.
// The event path feeds it every engine event BEFORE the engine sees the
// event: the first event of the armed role inside the window is consumed
// (the chord's action does not run during a test) and the session reports
// Fired; the PttRelease of a consumed PttPress is consumed too, so the
// engine never sees a release without its press.
//
// Two states, deliberately separate (review round 1, blocker):
//  - ARMED (armed()): the window is open. Only now does the session act on
//    the daemon - events of its role are consumed and the loop keeps the
//    cancel chord grabbed for the test (ServiceChordTest). The window ends
//    on the daemon's own clock, by Poll or by the next event: a test whose
//    client stopped polling (Esc in the TUI, the TUI closing) releases
//    everything within kChordTestWindowMs with nobody's help.
//  - the RESULT (Fired / NotSeen): kept after the window until the client
//    reads it (AnswerChordTest hands it out exactly once, then Disarm) or a
//    request for another role replaces it. Nothing is consumed and nothing
//    stays grabbed for a retained result - it only exists so the TUI's poll
//    after the window still reads "notseen" instead of arming a fresh test.
class ChordTestSession {
public:
    enum class Status { Idle, Waiting, Fired, NotSeen };

    // Arms a test of `role`; the window starts at `now_ms`. False when a test
    // is armed or its result waits to be read (the caller reports that
    // test's state instead - AnswerChordTest).
    bool Arm(BindingRole role, std::int64_t now_ms) {
        if (armed_ || result_.has_value()) {
            return false;
        }
        armed_ = true;
        role_ = role;
        armed_at_ms_ = now_ms;
        return true;
    }

    // The event path's hook. True when the event belongs to the armed test
    // (its role's firing event inside the window, or the release of a press
    // the test consumed): the caller must NOT post it to the engine.
    // INVARIANT: nothing is consumed at or after armed_at + kChordTestWindowMs.
    bool ConsumeEvent(EngineEventType type, std::int64_t now_ms) {
        // A press that passes to the engine owns the next release: a swallow
        // left over from a press whose release never arrived (the listener
        // was restarted under a held key) must not eat a real dictation's
        // release and keep the mic hot until the recording cap.
        if (type == EngineEventType::PttPress) {
            swallow_release_ = false;
        }
        // The release of a consumed press is swallowed even after the test
        // ended: the client polls at 5 Hz and the resolver disarms a fired
        // test as it reads it, so a chord held longer than ~200 ms would
        // otherwise deliver its release to the engine without its press.
        if (type == EngineEventType::PttRelease && swallow_release_) {
            swallow_release_ = false;
            return true;
        }
        if (!armed_) {
            return false;
        }
        if (now_ms >= armed_at_ms_ + kChordTestWindowMs) {
            armed_ = false;
            result_ = Status::NotSeen;
            return false;
        }
        const std::optional<BindingRole> role = RoleOfEvent(type);
        if (!role.has_value() || *role != role_) {
            return false;
        }
        armed_ = false;
        result_ = Status::Fired;
        swallow_release_ = type == EngineEventType::PttPress;
        return true;
    }

    // What the trigger socket reports: Idle when nothing is armed, Waiting
    // while the window is open, Fired once the chord fired, NotSeen when the
    // window passed without a match. Polling is also what ends the window:
    // the first poll at or after it stops the test's side effects (armed()
    // turns false) and keeps NotSeen for the client that reads it.
    Status Poll(std::int64_t now_ms) {
        if (result_.has_value()) {
            return *result_;
        }
        if (!armed_) {
            return Status::Idle;
        }
        if (now_ms >= armed_at_ms_ + kChordTestWindowMs) {
            armed_ = false;
            result_ = Status::NotSeen;
            return Status::NotSeen;
        }
        return Status::Waiting;
    }

    // Whole seconds left in the window (0 once it has passed, and for a test
    // that is over); negative when no test exists.
    int SecondsLeft(std::int64_t now_ms) const {
        if (result_.has_value()) {
            return 0;
        }
        if (!armed_) {
            return -1;
        }
        const std::int64_t left = armed_at_ms_ + kChordTestWindowMs - now_ms;
        return left <= 0 ? 0 : static_cast<int>((left + 999) / 1000);
    }

    // True while the window is open: events of the armed role are consumed
    // and the loop keeps the cancel chord grabbed for the test. False once
    // the chord fired, the window passed or the test was disarmed.
    bool armed() const { return armed_; }
    BindingRole role() const { return role_; }

    // Ends the test; a retained result (Fired / NotSeen) is forgotten with
    // it. The one-shot release swallow survives - see ConsumeEvent.
    void Disarm() {
        armed_ = false;
        result_.reset();
    }

private:
    bool armed_ = false;
    std::optional<Status> result_;  // Fired / NotSeen, waiting for the client
    bool swallow_release_ = false;  // the next PttRelease is a consumed press's
    BindingRole role_ = BindingRole::PushToTalk;
    std::int64_t armed_at_ms_ = 0;
};

// The daemon loop's once-per-pass step for the one-shot test, next to the
// rules so it is testable: the poll ends the window when it has passed
// (ChordTestSession::Poll) - from then on the chord is no longer consumed
// and the cancel chord is no longer kept grabbed - while the result stays
// in the session for AnswerChordTest to hand out. True while a live test of
// the cancel chord keeps its grab armed (D-6 grabs the cancel key only while
// it can act): the loop ORs this into SetCancelArmed. Pure.
inline bool ServiceChordTest(ChordTestSession& test, std::int64_t now_ms) {
    test.Poll(now_ms);
    return test.armed() && test.role() == BindingRole::Cancel;
}

// What the daemon did with one `test-hotkey <key>` request.
struct ChordTestAnswer {
    enum class Kind {
        Armed,    // a fresh test was armed for the requested role; grab is its grab state
        Waiting,  // the running test of that role continues
        Fired,    // the chord fired; the result was handed out and forgotten
        NotSeen,  // the window passed without the chord; likewise
    };
    Kind kind = Kind::Waiting;
    std::string reply;              // the wire line (ParseTestReply reads it back)
    TestGrab grab = TestGrab::Grabbed;  // Armed only
    std::string conflict_keys;          // Armed + Conflict only
};

// The whole decision behind the daemon's answer to `test-hotkey <key>`,
// except the Xlib lookups: `coverage` is the requested chord's grab coverage
// (CoverageOfGrabs of what GrabsFor returned; nullopt when the listener
// holds no grab state). The caller has already resolved the key to `role`
// and made sure the role has a binding.
// INVARIANT: the answer belongs to the requested role and to nothing else.
// A session of another role - running, or a result nobody collected - is
// dropped before anything is read from it (review round 1, major 4): the
// request arms its own test, so the chord the user is asked to press is the
// chord that is consumed. Pure (the clock is passed in).
inline ChordTestAnswer AnswerChordTest(ChordTestSession& test, BindingRole role, std::int64_t now_ms,
                                       const std::optional<GrabCoverage>& coverage) {
    using Status = ChordTestSession::Status;
    if (test.role() != role && test.Poll(now_ms) != Status::Idle) {
        test.Disarm();
    }
    switch (test.Poll(now_ms)) {
        case Status::Fired:
            test.Disarm();
            return {ChordTestAnswer::Kind::Fired, "ok: fired", TestGrab::Grabbed, std::string()};
        case Status::NotSeen:
            test.Disarm();
            return {ChordTestAnswer::Kind::NotSeen, "ok: notseen", TestGrab::Grabbed, std::string()};
        case Status::Waiting:
            return {ChordTestAnswer::Kind::Waiting, FormatWaitingReply(test.SecondsLeft(now_ms)),
                    TestGrab::Grabbed, std::string()};
        case Status::Idle:
            break;
    }
    // Nothing is armed and no result waits (Poll above ended a passed
    // window), so the arm cannot fail.
    test.Arm(role, now_ms);
    ChordTestAnswer answer;
    answer.kind = ChordTestAnswer::Kind::Armed;
    answer.grab = TestGrab::NotGrabbed;
    if (coverage.has_value()) {
        if (coverage->complete) {
            answer.grab = TestGrab::Grabbed;
        } else if (!coverage->missing_keysyms.empty()) {
            answer.grab = TestGrab::Conflict;
            answer.conflict_keys = JoinMissingKeys(coverage->missing_keysyms);
        }
    }
    answer.reply = FormatTestingReply(answer.grab, answer.conflict_keys);
    return answer;
}

}  // namespace lwf::linuxplatform::hotkey
