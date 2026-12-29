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

#include <algorithm>
#include <cstdint>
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
// and RightAlt are one family: an Alt chord shadows either physical Alt.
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
};

inline ChordShape ShapeOf(const Binding& binding) {
    ChordShape shape;
    for (const std::uint32_t vk : binding.keys) {
        const std::uint32_t family = ModifierFamily(vk);
        if (family != 0) {
            shape.modifiers.insert(family);
        } else {
            shape.main_keys.insert(vk);
        }
    }
    return shape;
}

// True when one chord shadows the other: the same main keys, and one chord's
// modifiers are a subset of the other's (equal chords included). The subset
// chord is complete before the superset can be, so pressing the superset
// fires the subset first and the two can never both be useful (Ctrl shadows
// Ctrl+Shift+K). Modifier-only chords compare their modifier sets the same
// way (Ctrl shadows Ctrl+Shift; Ctrl and Shift do not shadow).
inline bool ChordsShadow(const Binding& a, const Binding& b) {
    const ChordShape shape_a = ShapeOf(a);
    const ChordShape shape_b = ShapeOf(b);
    if (shape_a.main_keys != shape_b.main_keys) {
        return false;
    }
    return std::includes(shape_a.modifiers.begin(), shape_a.modifiers.end(),
                         shape_b.modifiers.begin(), shape_b.modifiers.end()) ||
           std::includes(shape_b.modifiers.begin(), shape_b.modifiers.end(),
                         shape_a.modifiers.begin(), shape_a.modifiers.end());
}

struct ChordConflict {
    std::string key;    // the OTHER binding's config key
    std::string label;  // its chord, as the user sees it
};

// Every OTHER configured binding that `chord` (about to be saved under
// `key`) shadows or is shadowed by. The binding under `key` itself is not
// compared with the chord. Pure.
inline std::vector<ChordConflict> FindChordConflicts(const std::string& key, const Binding& chord,
                                                     const SettingsStore& store) {
    std::vector<ChordConflict> conflicts;
    for (const char* other_key : kChordKeys) {
        if (key == other_key) {
            continue;
        }
        const std::string text = store.GetString(other_key);
        if (text.empty()) {
            continue;
        }
        const std::optional<Binding> other =
            HotkeyBinding::Parse(text, *RoleForChordKey(other_key));
        if (!other.has_value() || !ChordsShadow(chord, *other)) {
            continue;
        }
        conflicts.push_back(ChordConflict{other_key, HotkeyBinding::Serialize(*other)});
    }
    return conflicts;
}

// One line naming the conflicts ("push-to-talk hotkey (Ctrl+K)").
inline std::string JoinChordConflicts(const std::vector<ChordConflict>& conflicts) {
    std::string joined;
    for (const ChordConflict& conflict : conflicts) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += std::string(ChordKeyLabel(conflict.key)) + " (" + conflict.label + ")";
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
// event: the first event of the armed role is consumed (the chord's action
// does not run during a test) and the session reports Fired; the PttRelease
// of a consumed PttPress is consumed too, so the engine never sees a release
// without its press. Single-use: Fired and NotSeen stay until Disarm(), so
// the TUI's next poll reads the final result.
class ChordTestSession {
public:
    enum class Status { Idle, Waiting, Fired, NotSeen };

    // Arms a test of `role`; the window starts at `now_ms`. False when a test
    // is already armed (the caller reports the running test's state instead).
    bool Arm(BindingRole role, std::int64_t now_ms) {
        if (armed_) {
            return false;
        }
        armed_ = true;
        role_ = role;
        armed_at_ms_ = now_ms;
        return true;
    }

    // The event path's hook. True when the event belongs to the armed test
    // (its role's firing event, or the release of a consumed press): the
    // caller must NOT post it to the engine.
    bool ConsumeEvent(EngineEventType type, std::int64_t) {
        if (!armed_) {
            return false;
        }
        if (fired_) {
            if (type == EngineEventType::PttRelease && consumed_press_) {
                consumed_press_ = false;
                return true;
            }
            return false;
        }
        const std::optional<BindingRole> role = RoleOfEvent(type);
        if (!role.has_value() || *role != role_) {
            return false;
        }
        fired_ = true;
        consumed_press_ = type == EngineEventType::PttPress;
        return true;
    }

    // What the trigger socket reports: Idle when nothing is armed, Waiting
    // while the window is open, Fired once the chord fired, NotSeen when the
    // window passed without a match.
    Status Poll(std::int64_t now_ms) const {
        if (!armed_) {
            return Status::Idle;
        }
        if (fired_) {
            return Status::Fired;
        }
        if (now_ms >= armed_at_ms_ + kChordTestWindowMs) {
            return Status::NotSeen;
        }
        return Status::Waiting;
    }

    // Whole seconds left in the window (0 once it has passed); negative
    // when nothing is armed.
    int SecondsLeft(std::int64_t now_ms) const {
        if (!armed_) {
            return -1;
        }
        const std::int64_t left = armed_at_ms_ + kChordTestWindowMs - now_ms;
        return left <= 0 ? 0 : static_cast<int>((left + 999) / 1000);
    }

    bool armed() const { return armed_; }
    BindingRole role() const { return role_; }

    void Disarm() {
        armed_ = false;
        fired_ = false;
        consumed_press_ = false;
    }

private:
    bool armed_ = false;
    bool fired_ = false;
    bool consumed_press_ = false;
    BindingRole role_ = BindingRole::PushToTalk;
    std::int64_t armed_at_ms_ = 0;
};

}  // namespace lwf::linuxplatform::hotkey
