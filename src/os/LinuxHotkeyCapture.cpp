#include "os/LinuxHotkeyCapture.h"

#include "os/LinuxHotkeyListener.h"
#include "os/LinuxKeysym.h"
#include "os/LinuxPlatform.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <string>
#include <vector>

#ifdef LWF_HAVE_X11
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <cerrno>
#include <poll.h>
#endif

namespace lwf::linuxhotkey {
namespace {

#ifdef LWF_HAVE_X11
constexpr std::uint32_t kCaptureEscapeKeysym = 0xff1b;  // XK_Escape
static_assert(kCaptureEscapeKeysym == XK_Escape, "capture escape keysym pin drifted");

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct XDisplayGuard {
    Display* display = nullptr;
    bool keyboard_grabbed = false;

    ~XDisplayGuard() {
        if (display != nullptr) {
            if (keyboard_grabbed) {
                XUngrabKeyboard(display, CurrentTime);
                XSync(display, False);
            }
            XCloseDisplay(display);
        }
    }
};
#endif

std::set<std::uint32_t> KeySet(const std::vector<std::uint32_t>& keys) {
    return std::set<std::uint32_t>(keys.begin(), keys.end());
}

struct DesktopShortcut {
    const char* label;
    std::vector<std::uint32_t> keys;
    const char* description;
};

const DesktopShortcut kKnownDesktopShortcuts[] = {
    {"Alt+Tab", {HotkeyBinding::kAlt, HotkeyBinding::kTab},
     "switches windows on most Linux desktops"},
    {"LeftAlt+Tab", {HotkeyBinding::kLeftAlt, HotkeyBinding::kTab},
     "switches windows on most Linux desktops"},
    {"Alt+F4", {HotkeyBinding::kAlt, HotkeyBinding::kF1 + 3},
     "closes the active window on most Linux desktops"},
    {"LeftAlt+F4", {HotkeyBinding::kLeftAlt, HotkeyBinding::kF1 + 3},
     "closes the active window on most Linux desktops"},
    {"Ctrl+Alt+Delete", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 0x2E},
     "opens the logout / shutdown prompt"},
    {"Ctrl+LeftAlt+Delete", {HotkeyBinding::kCtrl, HotkeyBinding::kLeftAlt, 0x2E},
     "opens the logout / shutdown prompt"},
    {"Ctrl+Alt+T", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 'T'},
     "opens a terminal on Ubuntu/GNOME"},
    {"Ctrl+LeftAlt+T", {HotkeyBinding::kCtrl, HotkeyBinding::kLeftAlt, 'T'},
     "opens a terminal on Ubuntu/GNOME"},
    {"Ctrl+Alt+L", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 'L'},
     "locks the screen on Ubuntu/GNOME"},
    {"Ctrl+LeftAlt+L", {HotkeyBinding::kCtrl, HotkeyBinding::kLeftAlt, 'L'},
     "locks the screen on Ubuntu/GNOME"},
    {"Ctrl+Shift+Q", {HotkeyBinding::kCtrl, HotkeyBinding::kShift, 'Q'},
     "closes the active window or app on several desktops"},
    {"Ctrl+Alt+Left", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 0x25},
     "switches workspace on some desktops"},
    {"Ctrl+Alt+Right", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 0x27},
     "switches workspace on some desktops"},
    {"Ctrl+Alt+Up", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 0x26},
     "switches workspace on some desktops"},
    {"Ctrl+Alt+Down", {HotkeyBinding::kCtrl, HotkeyBinding::kAlt, 0x28},
     "switches workspace on some desktops"},
};

bool ContainsRightAlt(const std::vector<std::uint32_t>& keys) {
    return std::find(keys.begin(), keys.end(), HotkeyBinding::kRightAlt) != keys.end();
}

bool EquivalentChord(const std::set<std::uint32_t>& a, const std::set<std::uint32_t>& b) {
    return !a.empty() && a == b;
}

}  // namespace

std::optional<CaptureResult> ChordCaptureState::Tick(std::int64_t now_ms) {
    if (now_ms >= deadline_ms_) {
        CaptureResult result;
        result.status = CaptureStatus::TimedOut;
        result.message = "hotkey capture timed out; nothing changed";
        return result;
    }
    return std::nullopt;
}

std::optional<CaptureResult> ChordCaptureState::OnKeyEvent(
    bool is_press,
    std::uint32_t vk,
    bool is_modifier,
    bool is_escape,
    const std::set<std::uint32_t>& state_modifiers,
    std::int64_t now_ms) {
    if (auto timeout = Tick(now_ms)) {
        return timeout;
    }
    if (is_escape) {
        CaptureResult result;
        result.status = CaptureStatus::Cancelled;
        result.message = "hotkey capture cancelled";
        return result;
    }

    if (is_press) {
        if (is_modifier) {
            for (const std::uint32_t mod : state_modifiers) {
                pending_modifiers_.insert(mod);
                peak_modifiers_.insert(mod);
            }
            if (vk != 0) {
                pending_modifiers_.insert(vk);
                peak_modifiers_.insert(vk);
            }
            return std::nullopt;
        }
        if (vk == 0) {
            CaptureResult result;
            result.status = CaptureStatus::Error;
            result.message = "pressed key has no supported hotkey mapping";
            return result;
        }
        std::vector<std::uint32_t> keys(state_modifiers.begin(), state_modifiers.end());
        for (const std::uint32_t mod : pending_modifiers_) {
            keys.push_back(mod);
        }
        keys.push_back(vk);

        const bool has_left_alt =
            std::find(keys.begin(), keys.end(), HotkeyBinding::kLeftAlt) != keys.end();
        const bool has_right_alt =
            std::find(keys.begin(), keys.end(), HotkeyBinding::kRightAlt) != keys.end();
        if (has_left_alt || has_right_alt) {
            keys.erase(std::remove(keys.begin(), keys.end(), HotkeyBinding::kAlt), keys.end());
        }

        CaptureResult result;
        result.status = CaptureStatus::Captured;
        result.binding = FormatCapturedChord(keys);
        std::set<std::uint32_t> unique_keys;
        for (const std::uint32_t key : keys) {
            if (key != 0) {
                unique_keys.insert(key);
            }
        }
        result.keys.assign(unique_keys.begin(), unique_keys.end());
        return result;
    }

    // Key release: if the user held one or more modifiers and released one
    // without pressing a non-modifier key, commit the modifier-only chord
    // (e.g. RightAlt or Ctrl+Win).
    if (is_modifier && !peak_modifiers_.empty()) {
        // Avoid duplicating generic Alt + LeftAlt/RightAlt when only a
        // specific side modifier was explicitly pressed.
        std::vector<std::uint32_t> keys(peak_modifiers_.begin(), peak_modifiers_.end());
        const bool has_left_alt = peak_modifiers_.count(HotkeyBinding::kLeftAlt) != 0;
        const bool has_right_alt = peak_modifiers_.count(HotkeyBinding::kRightAlt) != 0;
        if (has_left_alt || has_right_alt) {
            keys.erase(std::remove(keys.begin(), keys.end(), HotkeyBinding::kAlt), keys.end());
        }
        CaptureResult result;
        result.status = CaptureStatus::Captured;
        result.binding = FormatCapturedChord(keys);
        std::set<std::uint32_t> unique_keys;
        for (const std::uint32_t key : keys) {
            if (key != 0) {
                unique_keys.insert(key);
            }
        }
        result.keys.assign(unique_keys.begin(), unique_keys.end());
        pending_modifiers_.clear();
        peak_modifiers_.clear();
        return result;
    }

    return std::nullopt;
}

std::string FormatCapturedChord(const std::vector<std::uint32_t>& keys) {
    std::set<std::uint32_t> unique;
    for (const std::uint32_t vk : keys) {
        if (vk != 0) {
            unique.insert(vk);
        }
    }
    if (unique.empty()) {
        return std::string();
    }
    Binding binding;
    binding.role = BindingRole::PushToTalk;
    binding.keys.assign(unique.begin(), unique.end());
    return HotkeyBinding::Serialize(binding);
}

std::pair<bool, std::string> TestChordSupport(const std::string& chord, BindingRole role) {
    const std::optional<Binding> parsed = HotkeyBinding::Parse(chord, role);
    if (!parsed.has_value()) {
        return {false, "unrecognized chord format: '" + chord + "'"};
    }
    for (const std::uint32_t vk : parsed->keys) {
        if (lwf::linuxkeys::CoreVkToKeysym(vk) == 0) {
            return {false, "chord contains a key unsupported on Linux X11"};
        }
    }
    return {true, HotkeyBinding::Serialize(*parsed)};
}

std::vector<ConflictWarning> DetectConflicts(const std::string& chord,
                                             BindingRole target_role,
                                             const SettingsStore& settings) {
    std::vector<ConflictWarning> warnings;
    const std::optional<Binding> candidate = HotkeyBinding::Parse(chord, target_role);
    if (!candidate.has_value()) {
        return warnings;
    }
    const std::set<std::uint32_t> candidate_keys = KeySet(candidate->keys);

    // 1. Check against other configured bindings.
    const std::vector<Binding> existing = lwf::linuxplatform::LoadBindingsLinux(settings);
    for (const Binding& other : existing) {
        if (other.role == target_role) {
            continue;
        }
        if (EquivalentChord(candidate_keys, KeySet(other.keys))) {
            ConflictWarning warning;
            warning.kind = ConflictKind::ExistingBinding;
            warning.message = "conflicts with existing " + std::string(ToString(other.role)) +
                              " binding (" + HotkeyBinding::Serialize(other) + ")";
            warnings.push_back(std::move(warning));
        }
    }

    // 2. Check AltGr / RightAlt conflict.
    if (ContainsRightAlt(candidate->keys)) {
        ConflictWarning warning;
        warning.kind = ConflictKind::AltGr;
        if (settings.GetBool("avoid_altgr_conflict")) {
            warning.message =
                "uses RightAlt (AltGr); avoid_altgr_conflict is enabled - non-US layouts "
                "use RightAlt for special characters";
        } else {
            warning.message =
                "uses RightAlt (AltGr), which may conflict with special-character input "
                "on non-US keyboard layouts";
        }
        warnings.push_back(std::move(warning));
    }

    // 3. Check well-known Linux desktop shortcuts.
    for (const DesktopShortcut& shortcut : kKnownDesktopShortcuts) {
        if (EquivalentChord(candidate_keys, KeySet(shortcut.keys))) {
            ConflictWarning warning;
            warning.kind = ConflictKind::DesktopShortcut;
            warning.message = std::string(shortcut.label) + " " + shortcut.description +
                              "; grabbing it may override your desktop shortcut";
            warnings.push_back(std::move(warning));
            break;
        }
    }

    return warnings;
}

std::optional<BindingRole> BindingRoleForKey(const std::string& key) {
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

bool IsCaptureHotkeyKey(const std::string& key) {
    return BindingRoleForKey(key).has_value();
}

bool CanCaptureChord() {
#ifdef LWF_HAVE_X11
    return LinuxHotkeyListener::DisplayAvailable();
#else
    return false;
#endif
}

CaptureResult CaptureNextChord(std::int64_t timeout_ms) {
#ifdef LWF_HAVE_X11
    XDisplayGuard guard;
    guard.display = XOpenDisplay(nullptr);
    if (guard.display == nullptr) {
        CaptureResult result;
        result.status = CaptureStatus::Unavailable;
        result.message = "no X11 display available; type the hotkey chord instead";
        return result;
    }

    const Window root = DefaultRootWindow(guard.display);
    const int grab_result = XGrabKeyboard(guard.display, root, False, GrabModeAsync,
                                          GrabModeAsync, CurrentTime);
    if (grab_result != GrabSuccess) {
        CaptureResult result;
        result.status = CaptureStatus::Unavailable;
        result.message = "could not grab the keyboard for hotkey capture; type the chord instead";
        return result;
    }
    guard.keyboard_grabbed = true;
    XSync(guard.display, False);

    const std::int64_t deadline = NowMs() + std::max<std::int64_t>(timeout_ms, 100);
    ChordCaptureState state(deadline);
    const int fd = XConnectionNumber(guard.display);

    for (;;) {
        if (auto timeout = state.Tick(NowMs())) {
            return *timeout;
        }
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int ready = ::poll(&pfd, 1, 50);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            CaptureResult result;
            result.status = CaptureStatus::Error;
            result.message = "poll failed while capturing hotkey";
            return result;
        }
        if (ready == 0) {
            continue;
        }
        const XConnectionPollStatus poll_status = ClassifyXConnectionPoll(pfd.revents);
        if (poll_status == XConnectionPollStatus::ConnectionLost) {
            CaptureResult result;
            result.status = CaptureStatus::Unavailable;
            result.message = "X11 connection lost during hotkey capture";
            return result;
        }
        while (XPending(guard.display) > 0) {
            XEvent event{};
            XNextEvent(guard.display, &event);
            if (event.type != KeyPress && event.type != KeyRelease) {
                continue;
            }
            const std::uint32_t keysym =
                static_cast<std::uint32_t>(XLookupKeysym(&event.xkey, 0));
            const std::uint32_t vk = lwf::linuxkeys::KeysymToCoreVk(keysym);
            const bool is_mod = lwf::linuxkeys::IsModifierKeysym(keysym);
            const bool is_escape = keysym == kCaptureEscapeKeysym;

            std::set<std::uint32_t> state_mods;
            AddStateModifiers(event.xkey.state, state_mods);
            // If this event's own modifier is a specific side key, prefer the
            // specific VK over the generic Alt alias from Mod1Mask.
            if (vk == HotkeyBinding::kRightAlt || vk == HotkeyBinding::kLeftAlt) {
                state_mods.erase(HotkeyBinding::kAlt);
            }

            if (auto done = state.OnKeyEvent(event.type == KeyPress, vk, is_mod, is_escape,
                                             state_mods, NowMs())) {
                return *done;
            }
        }
    }
#else
    (void)timeout_ms;
    CaptureResult result;
    result.status = CaptureStatus::Unavailable;
    result.message = "hotkey capture is unavailable in this build (no X11); type the chord instead";
    return result;
#endif
}

}  // namespace lwf::linuxhotkey
