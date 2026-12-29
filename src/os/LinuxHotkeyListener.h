#pragma once

// Global hotkey listener for X11 (plan 2026-11-21, change C03).
//
// Grabs each configured chord on the root window with XGrabKey (the X11
// equivalent of the Windows keyboard hook): events for the grabbed
// combinations are delivered to this app and swallowed from the focused
// application, press and release alike. X11 delivers only the grabbed key's
// own events, so chord participants that are never the grabbed key are
// synthesized from the event's state mask (X11ModifierStateTracker below,
// P1-1) before everything is funneled through the portable HotkeyTracker,
// exactly like the Windows adapter, so double-tap hands-free, cancel-armed
// and the AltGr guard behave identically.

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IHotkeyListener.h"
#include "os/LinuxKeysym.h"

#include <algorithm>
#include <atomic>
#include <initializer_list>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// P0-3 (audit C2): pure, Xlib-free auto-repeat release filter. With X
// default auto-repeat, a held key emits a synthetic KeyRelease (fake
// release) one repeat interval (~25ms) after each repeat KeyPress; the fake
// release ended hold-to-talk and the paired repeat press toggled hands-free
// inside the double-tap window. The primary fix is
// XkbSetDetectableAutoRepeat (server suppresses fake releases).
//
// W04-4 (post-fix review): the daemon no longer APPLIES this filter on its
// event path. Each repeat press refreshed the drop window, so once a key
// was held through one repeat interval the final GENUINE release landed
// inside the window too and was dropped - hold-to-talk then recorded to the
// 30s cap on exactly the servers without detectable auto-repeat that this
// filter was the defense for. LinuxHotkeyListener::HandlePendingEvents now
// honors every KeyRelease as real: a spurious early release merely ends
// that dictation (the user re-holds), while a dropped release hangs the
// capture. The class stays as the pinned pure seam of the classic 50ms
// heuristic (tests/test_hotkey.cpp) so the trade-off stays documented and
// testable.
class X11AutoRepeatFilter {
public:
    // Real releases follow presses by human timescales (>=50ms even for
    // fast taps); fake repeat releases trail their repeat press by one
    // repeat interval (~25ms on stock X servers). 50ms separates the two.
    static constexpr std::int64_t kFakeReleaseWindowMs = 50;

    // Feed-style decision: a press records its keycode and time; a release
    // is synthetic (returns true, drop it) when the same keycode was
    // pressed less than kFakeReleaseWindowMs ago. A release at or after
    // the window is real (returns false) and consumes the recorded press.
    bool ShouldDrop(std::uint32_t key, bool is_down, std::int64_t now_ms) {
        if (is_down) {
            last_press_ms_[key] = now_ms;
            return false;
        }
        const auto it = last_press_ms_.find(key);
        if (it == last_press_ms_.end()) {
            return false;  // release without a seen press: never drop
        }
        if (now_ms - it->second < kFakeReleaseWindowMs) {
            return true;  // synthetic auto-repeat release
        }
        last_press_ms_.erase(it);
        return false;
    }

private:
    std::map<std::uint32_t, std::int64_t> last_press_ms_;
};

// P0-7 (audit H6, +UP-N3/N4): pure classification of the X connection fd's
// poll result. The listener's poll loop used to check only POLLIN, so a
// dead X socket meant an instant-return poll forever (100% CPU) and Xlib's
// default handler exit(1) with nothing in lwf.log. The bits are pinned to
// the POSIX-fixed poll() values (POLLIN 0x001, POLLERR 0x008, POLLHUP
// 0x010, POLLNVAL 0x020); LinuxHotkeyListener.cpp static_asserts the pin
// against <poll.h>. Abstract bits keep this header portable for the core
// test suite.
enum XConnectionPollBits : short {
    kXPollReadable = 0x001,  // data ready on the X connection
    kXPollError = 0x008,      // poll(2): error condition on the fd
    kXPollHangup = 0x010,     // poll(2): the X server hung up
    kXPollInvalid = 0x020,     // poll(2): the fd is not open
};

enum class XConnectionPollStatus {
    Idle,            // nothing to do this cycle
    EventsReady,     // readable: drain X events
    ConnectionLost,  // POLLERR/POLLHUP/POLLNVAL: the X connection is dead
};

inline XConnectionPollStatus ClassifyXConnectionPoll(short revents) {
    if ((revents & (kXPollError | kXPollHangup | kXPollInvalid)) != 0) {
        return XConnectionPollStatus::ConnectionLost;  // dead wins over readable
    }
    if ((revents & kXPollReadable) != 0) {
        return XConnectionPollStatus::EventsReady;
    }
    return XConnectionPollStatus::Idle;
}

// P0-7: the exit code the X I/O error handler terminates with, kept
// distinctive by contract: 0 is a clean shutdown, 1/2 are main's own
// failures, 127 is a child spawn failure, 128+n are fatal signals
// (CrashHandler). A supervisor (systemd Restart=on-failure, autostart logs)
// can therefore see an X-death restart observably and tell it apart.
inline constexpr int kXIoErrorExitCode = 86;

// P1-1 (audit H1, +UP-N1/N16): X11 protocol modifier-mask bits (X.h),
// pinned here so the pure chord-synthesis seam below needs no X11 headers
// and stays portable for the core test suite.
// LinuxHotkeyListener.cpp static_asserts the pins against the real X11
// values. Lock (CapsLock) and Mod2 (NumLock) are lock states, not chord
// participants: they are deliberately NOT tracked.
constexpr unsigned int kX11ShiftMask = 0x01;
constexpr unsigned int kX11LockMask = 0x02;
constexpr unsigned int kX11ControlMask = 0x04;
constexpr unsigned int kX11Mod1Mask = 0x08;
constexpr unsigned int kX11Mod2Mask = 0x10;
constexpr unsigned int kX11Mod4Mask = 0x40;
constexpr unsigned int kX11TrackedModifierMask =
    kX11ShiftMask | kX11ControlMask | kX11Mod1Mask | kX11Mod4Mask;

// The modifier set implied by an X key event's state mask. Mod1 carries no
// left/right information, so both the generic and the left code count as
// pressed: "Alt+X" chords match either physical Alt key. (Moved here from
// LinuxHotkeyListener.cpp so the chord synthesis and the learn-mode capture
// share one mapping.)
inline void AddStateModifiers(unsigned int state, std::set<std::uint32_t>& pressed) {
    if ((state & kX11ControlMask) != 0) {
        pressed.insert(lwf::linuxkeys::kVkCtrl);
    }
    if ((state & kX11ShiftMask) != 0) {
        pressed.insert(lwf::linuxkeys::kVkShift);
    }
    if ((state & kX11Mod1Mask) != 0) {
        pressed.insert(lwf::linuxkeys::kVkAlt);
        pressed.insert(lwf::linuxkeys::kVkLeftAlt);
    }
    if ((state & kX11Mod4Mask) != 0) {
        pressed.insert(lwf::linuxkeys::kVkWin);
    }
}

// The X modifier mask a core VK participates in (0 for non-modifiers).
inline unsigned int ModifierMaskForVk(std::uint32_t vk) {
    switch (vk) {
        case lwf::linuxkeys::kVkCtrl:
            return kX11ControlMask;
        case lwf::linuxkeys::kVkShift:
            return kX11ShiftMask;
        case lwf::linuxkeys::kVkAlt:
        case lwf::linuxkeys::kVkLeftAlt:
        case lwf::linuxkeys::kVkRightAlt:
            return kX11Mod1Mask;
        case lwf::linuxkeys::kVkWin:
            return kX11Mod4Mask;
        default:
            return 0;
    }
}

// P1-1 (audit H1, +UP-N1/N16): the RawKeyEvent sequence for one X key
// event. X11 delivers only the grabbed key, so chord participants that were
// never the grabbed key would stay invisible to the portable tracker (which
// needs every binding key down) and chords - including the code-default
// Ctrl+Win PTT - never matched. This translation derives modifier
// down/up events from the delta between the previous event's state mask and
// this event's state mask:
//   - modifiers newly present synthesize a down BEFORE the event's own key
//     (a chord must be complete when the event's key press arrives);
//   - modifiers newly absent synthesize an up before the event's own key
//     (the release happened between the two events);
//   - a release event whose own key just appeared in the state (its
//     prior-state still shows the key down) synthesizes no down for that
//     key - only the release is fed;
//   - lock bits are ignored; the event's own key comes last and is omitted
//     when its keysym has no core VK (the deltas still apply).
inline std::vector<RawKeyEvent> TranslateXKeyEvent(unsigned int prev_state,
                                                  unsigned int new_state,
                                                  std::uint32_t event_vk,
                                                  bool event_is_down,
                                                  std::int64_t now_ms) {
    std::set<std::uint32_t> before;
    AddStateModifiers(prev_state & kX11TrackedModifierMask, before);
    std::set<std::uint32_t> now;
    AddStateModifiers(new_state & kX11TrackedModifierMask, now);

    std::vector<RawKeyEvent> sequence;
    const auto push = [&](std::uint32_t vk, bool is_down) {
        RawKeyEvent raw;
        raw.vk = vk;
        raw.is_down = is_down;
        raw.injected = false;  // synthesized from real X state, not injected
        raw.timestamp_ms = now_ms;
        sequence.push_back(raw);
    };
    for (const std::uint32_t vk : now) {
        if (before.count(vk) == 0 && !(vk == event_vk && !event_is_down)) {
            push(vk, true);
        }
    }
    for (const std::uint32_t vk : before) {
        if (now.count(vk) == 0) {
            push(vk, false);
        }
    }
    if (event_vk != 0) {
        push(event_vk, event_is_down);
    }
    return sequence;
}

// P1-1: per-connection synthesis state. Owns the previous state mask and
// corrects it for the event's own modifier key: a release event's prior
// state still carries its own bit (the key was down immediately before) and
// a press event's prior state lacks it, so without the correction the next
// event's delta would synthesize a spurious transition for a key whose
// state the event itself already reported.
class X11ModifierStateTracker {
public:
    std::vector<RawKeyEvent> OnKeyEvent(unsigned int xkey_state, std::uint32_t event_vk,
                                        bool event_is_down, std::int64_t now_ms) {
        const std::vector<RawKeyEvent> sequence =
            TranslateXKeyEvent(prev_state_, xkey_state, event_vk, event_is_down, now_ms);
        prev_state_ = xkey_state & kX11TrackedModifierMask;
        const unsigned int own_mask = ModifierMaskForVk(event_vk);
        if (own_mask != 0) {
            if (event_is_down) {
                prev_state_ |= own_mask;
            } else {
                prev_state_ &= ~own_mask;
            }
        }
        return sequence;
    }

    // Called when the tracker reset a chord (REV-2: every completion,
    // drained chord or stuck-guard reset is reported as
    // TrackerResult::chord_reset - PttRelease is only the PushToTalk-visible
    // case): the tracker's knowledge of the chord's keys is gone even though
    // X may still report them down in the next event's state, so the previous
    // mask is dropped and the next event re-synthesizes every participant
    // its state shows. Without this, a second PTT cycle (hold Ctrl, tap
    // Win, tap Win again) would never match - and, before REV-2, any
    // non-PTT chord fired once and then never matched again.
    void OnChordReset() { prev_state_ = 0; }

private:
    unsigned int prev_state_ = 0;  // tracked-modifier bits of the last event
};

// P1-2 (audit H2, decision D-6): one XGrabKey entry to install.
struct X11KeyGrab {
    std::uint32_t keycode = 0;
    unsigned int modifiers = 0;
    // Human-readable binding retained through grab planning so a
    // BadAccess/BadValue can identify the shortcut that was skipped.
    std::string binding;
    // Issue #85: the keysym this variant grabs (a modifier keysym for a
    // modifier-only chord), so a conflict can be named as a key rather than
    // as a keycode, which is a per-layout number.
    std::uint32_t keysym = 0;
};

// R28-1: Stop()'s join policy, pinned as a pure seam. RunLoop exits on its
// own when the X connection dies (POLLERR/POLLHUP/POLLNVAL) and used to
// clear worker_running on the way out, so Stop()'s old early-return guard
// ("not running -> nothing to join") skipped the join - the joinable
// std::thread member then invoked std::terminate in ~thread at daemon
// shutdown, and a Start() restart move-assigned onto the still-joinable
// thread. The pinned rule: the decision to join comes from the THREAD
// OBJECT's joinability alone; worker_running only says whether the loop is
// alive and is cleared by Stop() AFTER the join, never by RunLoop. The
// worker_running parameter is kept so the old, wrong policy
// (worker_running && joinable) is spelled out and rejected by the tests.
inline bool StopShouldJoinWorker(bool worker_running, bool worker_joinable) {
    (void)worker_running;  // a self-exited worker is still an unjoined
                           // thread that must be reaped
    return worker_joinable;
}

// Resolves a keysym to the server keycode for it (0 when the layout has no
// such key); the daemon injects XKeysymToKeycode, tests inject fakes, so
// the grab plan below is a pure function of (bindings, armed).
using X11KeycodeResolver = std::function<std::uint32_t(std::uint32_t keysym)>;

// P1-2 (audit H2, decision D-6 = YES): the pure XGrabKey plan for a binding
// list. The plan is the same chord logic the listener always installed -
// the non-modifier key (if any) grabbed under the chord's modifier mask,
// modifiers-only chords grabbing each participant under the mask formed by
// the others, every grab under all four lock combinations so CapsLock or
// NumLock cannot silently disable the hotkey - with one role filter:
// CANCEL-role bindings join the plan only while armed. The engine arms the
// cancel key exactly while it can act on a cancel (recording/armed); while
// idle the cancel key stays free for the user and every other application
// (Escape by default was previously swallowed system-wide for the whole
// daemon uptime).
inline std::vector<X11KeyGrab> PlanX11Grabs(const std::vector<Binding>& bindings,
                                            bool cancel_armed,
                                            const X11KeycodeResolver& keycode_of) {
    std::vector<X11KeyGrab> grabs;
    for (const Binding& binding : bindings) {
        if (binding.role == BindingRole::Cancel && !cancel_armed) {
            continue;  // D-6: idle users keep the cancel key
        }
        const std::string binding_name =
            std::string(ToString(binding.role)) + " (" + HotkeyBinding::Serialize(binding) + ")";
        unsigned int modmask = 0;
        struct ResolvedKey {
            std::uint32_t keycode = 0;
            std::uint32_t keysym = 0;
        };
        struct ModifierParticipant {
            std::uint32_t vk = 0;
            std::vector<ResolvedKey> keys;
        };
        std::vector<ResolvedKey> main_keys;
        std::vector<ModifierParticipant> modifier_keys;
        const auto keycodes_for = [&](std::initializer_list<std::uint32_t> keysyms) {
            std::vector<ResolvedKey> keys;
            for (const std::uint32_t keysym : keysyms) {
                const std::uint32_t keycode = keycode_of(keysym);
                if (keycode != 0 && std::none_of(keys.begin(), keys.end(),
                                                 [keycode](const ResolvedKey& key) {
                                                     return key.keycode == keycode;
                                                 })) {
                    keys.push_back(ResolvedKey{keycode, keysym});
                }
            }
            return keys;
        };
        for (const std::uint32_t vk : binding.keys) {
            const std::uint32_t keysym = lwf::linuxkeys::CoreVkToKeysym(vk);
            const std::uint32_t keycode = keycode_of(keysym);
            switch (vk) {
                case lwf::linuxkeys::kVkCtrl:
                    modmask |= kX11ControlMask;
                    modifier_keys.push_back(
                        {vk, keycodes_for({lwf::linuxkeys::XK_Control_L,
                                           lwf::linuxkeys::XK_Control_R})});
                    break;
                case lwf::linuxkeys::kVkShift:
                    modmask |= kX11ShiftMask;
                    modifier_keys.push_back(
                        {vk, keycodes_for({lwf::linuxkeys::XK_Shift_L,
                                           lwf::linuxkeys::XK_Shift_R})});
                    break;
                case lwf::linuxkeys::kVkAlt:
                    modmask |= kX11Mod1Mask;
                    modifier_keys.push_back(
                        {vk, keycodes_for({lwf::linuxkeys::XK_Alt_L,
                                           lwf::linuxkeys::XK_Alt_R})});
                    break;
                case lwf::linuxkeys::kVkLeftAlt:
                    modmask |= kX11Mod1Mask;
                    modifier_keys.push_back({vk, keycodes_for({lwf::linuxkeys::XK_Alt_L})});
                    break;
                case lwf::linuxkeys::kVkRightAlt:
                    modmask |= kX11Mod1Mask;
                    modifier_keys.push_back(
                        {vk, keycodes_for({lwf::linuxkeys::XK_Alt_R,
                                           lwf::linuxkeys::XK_ISO_Level3_Shift})});
                    break;
                case lwf::linuxkeys::kVkWin:
                    modmask |= kX11Mod4Mask;
                    modifier_keys.push_back(
                        {vk, keycodes_for({lwf::linuxkeys::XK_Super_L,
                                           lwf::linuxkeys::XK_Super_R})});
                    break;
                default:
                    main_keys.push_back(ResolvedKey{keycode, keysym});
                    break;
            }
        }
        const unsigned int lock_masks[] = {0, kX11LockMask, kX11Mod2Mask,
                                           kX11LockMask | kX11Mod2Mask};
        const auto add_grab = [&](std::uint32_t keycode, unsigned int mask, std::uint32_t keysym) {
            if (keycode == 0) {
                return;
            }
            for (const unsigned int lock : lock_masks) {
                grabs.push_back(X11KeyGrab{keycode, mask | lock, binding_name, keysym});
            }
        };
        if (!main_keys.empty()) {
            for (const ResolvedKey& key : main_keys) {
                add_grab(key.keycode, modmask, key.keysym);
            }
        } else {
            // Modifiers-only chord (e.g. RightAlt alone): grab each modifier
            // keycode under the mask formed by the other participants.
            for (const ModifierParticipant& modifier : modifier_keys) {
                unsigned int others = modmask;
                switch (modifier.vk) {
                    case lwf::linuxkeys::kVkCtrl:
                        others = modmask & ~kX11ControlMask;
                        break;
                    case lwf::linuxkeys::kVkShift:
                        others = modmask & ~kX11ShiftMask;
                        break;
                    case lwf::linuxkeys::kVkAlt:
                    case lwf::linuxkeys::kVkLeftAlt:
                    case lwf::linuxkeys::kVkRightAlt:
                        others = modmask & ~kX11Mod1Mask;
                        break;
                    case lwf::linuxkeys::kVkWin:
                        others = modmask & ~kX11Mod4Mask;
                        break;
                    default:
                        break;
                }
                for (const ResolvedKey& key : modifier.keys) {
                    add_grab(key.keycode, others, key.keysym);
                }
            }
        }
    }
    return grabs;
}

// A failed XGrabKey request affects only that keycode/modifier variant.
// Keep the accepted variants so an optional collision cannot tear down
// unrelated PTT or toggle shortcuts. Mismatched result lengths fail closed.
inline std::vector<X11KeyGrab> FilterSuccessfulX11Grabs(
    const std::vector<X11KeyGrab>& candidates, const std::vector<bool>& installed) {
    if (candidates.size() != installed.size()) {
        return {};
    }
    std::vector<X11KeyGrab> result;
    result.reserve(candidates.size());
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        if (installed[index]) {
            result.push_back(candidates[index]);
        }
    }
    return result;
}

// UP-N2 (learn-mode lockup): what one keyboard event - or the deadline -
// does to an ACTIVE learn session. Learn mode XGrabKeyboards the whole
// keyboard, and the old exit condition was ONLY a non-modifier KeyPress:
// a hesitant user had every keystroke swallowed system-wide with no cancel
// and no timeout, and Escape itself was captured as the new binding. The
// pure decision table below restores the exits:
//   - Escape ALWAYS cancels (press or release; it never captures);
//   - reaching the deadline (learn start + kLearnModeTimeoutMs) cancels,
//     timeout winning over a capture press; the worker loop feeds the same
//     predicate "nothing pressed" so the deadline fires between events too;
//   - a non-modifier KeyPress before the deadline captures (unchanged);
//   - a modifier press never captures by itself (unchanged for this
//     single-event table): IB-81 moved the modifier-only case into
//     LearnModifierTracker below, which captures a modifier held alone
//     for kModifierOnlyHoldMs between events.
// (Ignore, not None: X11's X.h defines None as a macro, and this header is
// compiled into the Xlib TU.)
enum class LearnExit {
    Ignore,   // keep learning: releases, and modifier presses (they only start a candidate)
    Capture,  // the event's key - or the lone held modifier - completes the new binding
    Cancel,   // release the keyboard without learning anything
};

// UP-N2: the auto-cancel budget for one learn session. 10 s is far more
// than any deliberate chord needs and short enough that a swallowed
// keyboard is a nuisance, not a lockup.
inline constexpr std::int64_t kLearnModeTimeoutMs = 10'000;

// IB-81: how long a modifier must be held alone - no other key pressed -
// before learn mode captures it as a modifier-only chord ("Ctrl" by
// itself). A modifier press cannot capture at once: the user may be
// starting a chord (Ctrl+K), so the press only starts a candidate and this
// window is what tells "Ctrl" apart from "Ctrl+K". 600 ms is several times
// the natural gap between the keys of a chord and a fraction of the 10 s
// session budget. A server without detectable auto-repeat (W04-4: every
// release is honored) emits a synthetic release at its repeat delay; one
// that lands after this window still captures (maturity is checked first),
// so only a repeat delay shorter than the window can cancel the candidate.
inline constexpr std::int64_t kModifierOnlyHoldMs = 600;

inline LearnExit EvaluateLearnEvent(bool is_press, bool is_modifier, bool is_escape,
                                    std::int64_t now_ms, std::int64_t deadline_ms) {
    if (now_ms >= deadline_ms) {
        return LearnExit::Cancel;  // the timeout wins, even over a capture
    }
    if (is_escape) {
        return LearnExit::Cancel;  // Escape always exits as a cancel
    }
    if (!is_press || is_modifier) {
        return LearnExit::Ignore;  // releases and modifier-only presses
    }
    return LearnExit::Capture;
}

// IB-81: the core VK a learned modifier is stored as - exactly what the
// event path (KeysymToCoreVk in HandlePendingEvents) produces for the same
// keysym, so the binding the tracker matches on is the VK the key reports
// when it is pressed again. 0 for anything that is not a modifier keysym
// (the set IsModifierKeysym covers); every modifier keysym maps to a
// nonzero VK (pinned by test), so a modifier the listener classifies is
// always bindable.
// DECISION: Alt_L -> kVkLeftAlt ("Leftalt"), Alt_R and AltGr
// (ISO_Level3_Shift) -> kVkRightAlt ("Rightalt") - never the generic
// kVkAlt. An Alt key's own event carries its left or right code; kVkAlt is
// only synthesized from the Mod1 state bit for chords (AddStateModifiers)
// and HotkeyTracker matches VKs exactly, so a learned "Alt" could never
// fire. The physical key the user held decides the side. (The labels are
// core's canonical spellings of kVkLeftAlt / kVkRightAlt, which
// HotkeyBinding::Parse accepts back case-insensitively.)
inline std::uint32_t ModifierVkForKeysym(std::uint32_t keysym) {
    return lwf::linuxkeys::IsModifierKeysym(keysym) ? lwf::linuxkeys::KeysymToCoreVk(keysym) : 0;
}

// IB-81: the VK of a modifier family that the X state mask reports but
// whose physical key the learn session never saw pressed (held before the
// keyboard was grabbed). The mask carries no side, so the family takes the
// VK ModifierVkForKeysym gives either Control key, either Shift key or
// either Super key; Mod1 takes kVkLeftAlt, the code the chord synthesis
// derives from Mod1 for either physical Alt. 0 for anything else.
inline std::uint32_t ModifierFamilyVk(unsigned int family_mask) {
    switch (family_mask) {
        case kX11ControlMask:
            return lwf::linuxkeys::kVkCtrl;
        case kX11ShiftMask:
            return lwf::linuxkeys::kVkShift;
        case kX11Mod1Mask:
            return lwf::linuxkeys::kVkLeftAlt;
        case kX11Mod4Mask:
            return lwf::linuxkeys::kVkWin;
        default:
            return 0;
    }
}

// IB-81 (learn-mode modifier-only chords): the pure, Xlib-free state of
// one learn session. EvaluateLearnEvent sees one event at a time, so a
// modifier press - which must not capture at once, the user may be starting
// a chord (Ctrl+K) - could never become a binding and a modifier-only
// hotkey was unlearnable on X11. This tracker carries the lone-modifier
// candidate between events:
//   - a modifier press starts the candidate, and a further modifier press
//     extends it (Ctrl, then Win) and restarts the hold window, so the
//     captured chord is every modifier held; a repeat press of a modifier
//     already held changes nothing (held keys auto-repeat). The candidate
//     is the physical keys the session saw pressed (their exact VKs: the
//     side of an Alt key is known from its keysym) plus every family the
//     event's state mask adds - a modifier held before the session began,
//     whose press the session never saw;
//   - the candidate is captured once the held modifiers have stayed alone
//     for kModifierOnlyHoldMs: OnTick reports it between events, and an
//     event arriving after the window reports it too, so a release after
//     the window captures instead of losing the hold to tick timing;
//   - a non-modifier KeyPress inside the window captures the chord on that
//     key (today's behaviour, decided by EvaluateLearnEvent) and drops the
//     candidate;
//   - a modifier release inside the window rebuilds the candidate from
//     what is still held - the release's state mask still carries every
//     held modifier including the released key itself, so the key's own
//     family is removed from it - and restarts the hold window when
//     anything remains (Ctrl+Shift, Ctrl released: "Shift" is still a
//     candidate); with nothing left the candidate is cancelled and the
//     session stays active until the deadline;
//   - Escape and the deadline cancel exactly as before, a matured candidate
//     notwithstanding.
// After a Capture decision ModifierOnlyPending() says which binding was
// captured: true - the lone held modifiers (HeldModifierVks()); false - the
// event's own key plus its state mask. The caller resets the tracker when
// the session ends.
class LearnModifierTracker {
public:
    // xkey_state: the event's X modifier mask (event.xkey.state) - the
    // tracked modifiers held immediately BEFORE the event, so a press
    // excludes its own key and a release still includes it. An integer in
    // the pinned kX11*Mask bits keeps the tracker Xlib-free.
    LearnExit OnEvent(bool is_press, bool is_modifier, bool is_escape, std::uint32_t keysym,
                      unsigned int xkey_state, std::int64_t now_ms, std::int64_t deadline_ms) {
        const LearnExit immediate =
            EvaluateLearnEvent(is_press, is_modifier, is_escape, now_ms, deadline_ms);
        if (immediate == LearnExit::Cancel) {
            Reset();
            return immediate;
        }
        if (HeldAloneFor(now_ms, kModifierOnlyHoldMs)) {
            return LearnExit::Capture;  // held alone long enough: the modifiers ARE the chord
        }
        if (is_modifier) {
            if (is_press) {
                held_keysyms_.insert(keysym);
            } else {
                held_keysyms_.erase(keysym);
            }
            // The families held once this event has happened: the mask
            // without the released key's own bit, plus every key the session
            // saw pressed (the mask carries no side, so it cannot tell that
            // a second key of the released family is still down).
            unsigned int held_families = xkey_state & kX11TrackedModifierMask;
            if (!is_press) {
                held_families &= ~ModifierMaskForVk(ModifierVkForKeysym(keysym));
            }
            for (const std::uint32_t held : held_keysyms_) {
                held_families |= ModifierMaskForVk(ModifierVkForKeysym(held));
            }
            Rebuild(held_families, now_ms, /*restart_window=*/!is_press);
            return LearnExit::Ignore;
        }
        if (immediate == LearnExit::Capture) {
            Reset();  // the chord ends on this key: not a modifier-only capture
        }
        return immediate;
    }

    // Between events: the deadline cancels (the worker loop's "nothing
    // pressed" check), a matured candidate captures, otherwise keep learning.
    LearnExit OnTick(std::int64_t now_ms, std::int64_t deadline_ms) {
        if (EvaluateLearnEvent(false, false, false, now_ms, deadline_ms) == LearnExit::Cancel) {
            Reset();
            return LearnExit::Cancel;
        }
        return HeldAloneFor(now_ms, kModifierOnlyHoldMs) ? LearnExit::Capture : LearnExit::Ignore;
    }

    // True while a lone-modifier candidate is pending, and after a
    // modifier-only Capture (until Reset) - see the class comment.
    bool ModifierOnlyPending() const { return pending_; }

    // The core VKs of the pending candidate's held modifiers, ascending (the
    // key order HotkeyBinding::Serialize expects).
    std::vector<std::uint32_t> HeldModifierVks() const {
        return std::vector<std::uint32_t>(held_.begin(), held_.end());
    }

    void Reset() {
        pending_ = false;
        held_.clear();
        held_keysyms_.clear();
        held_since_ms_ = 0;
    }

private:
    bool HeldAloneFor(std::int64_t now_ms, std::int64_t hold_ms) const {
        return pending_ && now_ms - held_since_ms_ >= hold_ms;
    }

    // Rebuilds the candidate's VKs from the physical keys the session saw
    // held (their exact VKs) plus the families only the state mask reports
    // (ModifierFamilyVk), then starts or keeps the hold window: always
    // (re)started after a release - what remains must be held alone afresh
    // - and on a press only when the candidate changed, so an auto-repeat
    // press of a held key leaves the window running. Nothing held leaves
    // no candidate.
    void Rebuild(unsigned int held_families, std::int64_t now_ms, bool restart_window) {
        std::set<std::uint32_t> rebuilt;
        for (const std::uint32_t keysym : held_keysyms_) {
            rebuilt.insert(ModifierVkForKeysym(keysym));
        }
        for (const unsigned int family :
             {kX11ControlMask, kX11ShiftMask, kX11Mod1Mask, kX11Mod4Mask}) {
            if ((held_families & family) == 0) {
                continue;
            }
            const bool represented = std::any_of(
                rebuilt.begin(), rebuilt.end(),
                [family](std::uint32_t vk) { return ModifierMaskForVk(vk) == family; });
            if (!represented) {
                rebuilt.insert(ModifierFamilyVk(family));
            }
        }
        if (rebuilt.empty()) {
            Reset();
            return;
        }
        if (!pending_ || restart_window || rebuilt != held_) {
            held_since_ms_ = now_ms;
        }
        held_ = std::move(rebuilt);
        pending_ = true;
    }

    bool pending_ = false;
    std::set<std::uint32_t> held_;  // core VKs of the candidate's held modifiers
    // The physical modifier keysyms still down that the session saw pressed
    // (learn mode holds the whole keyboard, so every press arrives).
    std::set<std::uint32_t> held_keysyms_;
    std::int64_t held_since_ms_ = 0;
};

// IB-81 (round 4): the ONE cross-thread state of learn mode. The daemon
// loop ends its learn session on the first pass that finds the listener not
// busy (LearnBusy feeds LearnSession::Poll), so "busy" must hold without a
// gap from the request until the session's exit is complete. Two flags
// could not: the worker consumed learn_requested, then blocked in the
// XGrabKeyboard round-trip, and only then set learn_active - a daemon pass
// inside that window read both false and published `ended` for a session
// that was starting (reproduced 10/10 with a 200 ms grab).
// INVARIANT: Request() is the only unconditional store; every other
// transition is a compare-exchange from its exact predecessor. The phase
// is therefore never read Idle between a request and the session's exit,
// and a request that arrives DURING an exit (a second learn-hotkey
// restarts the session) is not overwritten: End() leaves it Requested for
// the worker's next pass.
// DECISION: one phase over the two-atomic ordering ("set learn_active
// before the grab"). That ordering closes the grab window but is correct
// only if the store lands before the request is consumed (a load-then-
// exchange peek) - an ordering discipline a later edit can break, whereas
// the single variable makes the guarantee a property of the type.
class LearnPhaseState {
public:
    enum class Phase { Idle, Requested, Active };

    // The requester (daemon thread, BeginLearnMode): a learn request is
    // waiting for the worker. A request during a live session restarts it.
    void Request() { phase_.store(Phase::Requested); }

    // The worker, once per loop pass: takes the waiting request as the
    // session it is about to start (the caller then grabs the keyboard).
    // False when there was no request to take.
    bool Begin() {
        Phase expected = Phase::Requested;
        return phase_.compare_exchange_strong(expected, Phase::Active);
    }

    // The session's exit is complete (capture, cancel, a refused grab, or a
    // worker restart that cuts a session): back to Idle. False when a new
    // request arrived meanwhile - it stays Requested for the next pass.
    bool End() {
        Phase expected = Phase::Active;
        return phase_.compare_exchange_strong(expected, Phase::Idle);
    }

    // True while the listener still owes an outcome: a request is waiting
    // for the worker or its session is active.
    bool Busy() const { return phase_.load() != Phase::Idle; }
    Phase phase() const { return phase_.load(); }

private:
    std::atomic<Phase> phase_{Phase::Idle};
};

class LinuxHotkeyListener final : public IHotkeyListener {
public:
    LinuxHotkeyListener(std::vector<Binding> bindings, HotkeyTracker::Options options);
    ~LinuxHotkeyListener() override;

    LinuxHotkeyListener(const LinuxHotkeyListener&) = delete;
    LinuxHotkeyListener& operator=(const LinuxHotkeyListener&) = delete;

    void Start() override;
    void Stop() override;
    bool PollEvent(EngineEvent& out) override;
    void SetCancelArmed(bool armed) override;

    // Live rebinding (TUI saves / SIGHUP reload) and hotkey learning, mirroring
    // the Windows adapter surface.
    void UpdateBindings(std::vector<Binding> bindings);
    void SetTrackerOptions(const HotkeyTracker::Options& options);
    void BeginLearnMode();
    bool TryTakeLearnedBinding(std::string& out);
    bool HookInstalled() const;
    // Issue #81: whether at least one chord is grabbed - refreshed on every
    // re-grab. NOT a liveness signal (a daemon started with an unparseable
    // hotkey_ptt installs zero grabs); use WorkerAlive for that.
    template <class Grabs>
    static bool AnyGrabInstalled(const Grabs& grabs) {
        return std::any_of(grabs.begin(), grabs.end(),
                           [](const auto& grab) { return grab.keycode != 0; });
    }
    // True from the moment the worker's X connection is open until its loop
    // exits (a lost connection, a failed restart). Learn mode needs this,
    // not HookInstalled: the keyboard grab works with zero chord grabs.
    bool WorkerAlive() const;
    // True from a learn request until its session's exit is complete (the
    // chord, if any, is published and the keyboard released). The daemon
    // ends its learn session on the first pass that sees this false (and
    // takes a chord first - sampled BEFORE the take, so "not busy" means
    // the take is final). One atomic phase (LearnPhaseState) is behind it:
    // the two flags it replaced were both false while the worker sat in
    // the XGrabKeyboard round-trip.
    bool LearnBusy() const;

    // Issue #85: the grab state of one binding, for the "Test Chord" row.
    // Fills `planned` with every variant PlanX11Grabs wanted for the binding
    // named `binding_name` ("Role (label)") and `installed` with the grabs
    // the worker currently holds (the last install or re-grab), under the
    // worker's lock; the pure CoverageOfGrabs (os/LinuxHotkeyRules.h) turns
    // them into "grabbed / conflicts on <key> / not grabbed".
    // A re-grab the worker was asked for but has not run yet (UpdateBindings
    // and SetCancelArmed only request one) is waited for - bounded, about a
    // second - so the answer describes the current bindings, never the
    // previous plan. False when the worker holds no grab state (never
    // started, stopped, or the X connection died).
    bool GrabsFor(const std::string& binding_name, std::vector<X11KeyGrab>& planned,
                  std::vector<X11KeyGrab>& installed) const;

    // True when an X server is reachable (DISPLAY set and connects).
    static bool DisplayAvailable();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void RunLoop();
    void HandlePendingEvents(void* display);
    void HandleLearnEvent(void* display, const void* event, std::uint32_t keysym);
    // IB-81: the capture exit shared by the chord path (the event's key) and
    // the modifier-only path (the lone held modifiers) - ungrab + synthesis
    // reset + publish the learned binding.
    void CaptureLearnedBinding(void* display, std::vector<std::uint32_t> keys);
    // UP-N2: the cancel exit (Escape/timeout) - ungrab + synthesis reset + log.
    void CancelLearnMode(void* display, const char* log_line);
    void PushEvents(const std::vector<EngineEvent>& events);
};
