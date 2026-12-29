#include "os/LinuxHotkeyPortalModel.h"

#include "os/LinuxKeysym.h"

#include "core/Log.h"
#include "core/SettingsStore.h"

#include <algorithm>
#include <set>

namespace lwf::linuxplatform {
namespace {

// xkb keysym name (the XKB_KEY_ prefix dropped) for the keys a chord can
// name; "" for anything else.
std::string KeyNameForVk(std::uint32_t vk) {
    if (vk >= 'A' && vk <= 'Z') {
        return std::string(1, static_cast<char>('a' + static_cast<char>(vk - 'A')));
    }
    if (vk >= '0' && vk <= '9') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= HotkeyBinding::kF1 && vk <= HotkeyBinding::kF1 + 9) {
        return "F" + std::to_string(vk - HotkeyBinding::kF1 + 1);
    }
    if (vk == 0x7B) {
        return "F11";
    }
    if (vk == 0x7C) {
        return "F12";
    }
    switch (vk) {
        case HotkeyBinding::kSpace:
            return "space";
        case HotkeyBinding::kEscape:
            return "Escape";
        case HotkeyBinding::kTab:
            return "Tab";
        case HotkeyBinding::kInsert:
            return "Insert";
        case HotkeyBinding::kCapsLock:
            return "Caps_Lock";
        case HotkeyBinding::kScrollLock:
            return "Scroll_Lock";
        case HotkeyBinding::kPause:
            return "Pause";
        default:
            return "";
    }
}

// The spec's modifier tokens; nullptr for a non-modifier.
const char* ModifierToken(std::uint32_t vk) {
    switch (vk) {
        case HotkeyBinding::kCtrl:
            return "CTRL";
        case HotkeyBinding::kShift:
            return "SHIFT";
        case HotkeyBinding::kAlt:
        case HotkeyBinding::kLeftAlt:
        case HotkeyBinding::kRightAlt:
            return "ALT";
        case HotkeyBinding::kWin:
            return "LOGO";
        default:
            return nullptr;
    }
}

bool IsQuotedValue(const std::string& document, std::size_t at, std::size_t length, char quote) {
    const bool opens = at > 0 && document[at - 1] == quote;
    const bool closes = at + length < document.size() && document[at + length] == quote;
    return opens && closes;
}

}  // namespace

std::optional<WaylandHotkeyBackend> ParseWaylandHotkeyBackend(const std::string& text) {
    if (text == "auto") {
        return WaylandHotkeyBackend::Auto;
    }
    if (text == "portal") {
        return WaylandHotkeyBackend::Portal;
    }
    if (text == "off") {
        return WaylandHotkeyBackend::Off;
    }
    return std::nullopt;
}

const char* ToString(WaylandHotkeyBackend backend) {
    switch (backend) {
        case WaylandHotkeyBackend::Auto:
            return "auto";
        case WaylandHotkeyBackend::Portal:
            return "portal";
        case WaylandHotkeyBackend::Off:
            return "off";
    }
    return "auto";
}

const char* ToString(PortalProbeResult result) {
    switch (result) {
        case PortalProbeResult::NotProbed:
            return "not-probed";
        case PortalProbeResult::Supported:
            return "supported";
        case PortalProbeResult::Unsupported:
            return "unsupported";
        case PortalProbeResult::Unavailable:
            return "unavailable";
    }
    return "unavailable";
}

bool PortalXmlExportsGlobalShortcuts(const std::string& xml) {
    if (xml.size() > kMaxPortalIntrospectionBytes) {
        return false;
    }
    const std::string name(kPortalGlobalShortcutsInterface);
    for (std::size_t at = xml.find(name); at != std::string::npos; at = xml.find(name, at + 1)) {
        if (IsQuotedValue(xml, at, name.size(), '"') || IsQuotedValue(xml, at, name.size(), '\'')) {
            return true;
        }
    }
    return false;
}

PortalProbeResult ClassifyPortalProbe(bool ok, const std::string& error_name,
                                      const std::string& introspection_xml) {
    if (ok) {
        return PortalXmlExportsGlobalShortcuts(introspection_xml) ? PortalProbeResult::Supported
                                                                  : PortalProbeResult::Unsupported;
    }
    if (error_name == kDBusErrorUnknownMethod || error_name == kDBusErrorUnknownInterface ||
        error_name == kDBusErrorUnknownObject) {
        return PortalProbeResult::Unsupported;
    }
    return PortalProbeResult::Unavailable;
}

const char* PortalShortcutId(BindingRole role) {
    switch (role) {
        case BindingRole::PushToTalk:
            return "push-to-talk";
        case BindingRole::HandsFreeToggle:
            return "hands-free-toggle";
        case BindingRole::Cancel:
            return "cancel";
        case BindingRole::CommandMode:
            return "command-mode";
        case BindingRole::PasteLast:
            return "paste-last";
    }
    return "";
}

std::string PortalShortcutDescription(BindingRole role) {
    switch (role) {
        case BindingRole::PushToTalk:
            return "Hold to talk (Local WisperFlow)";
        case BindingRole::HandsFreeToggle:
            return "Toggle hands-free dictation";
        case BindingRole::Cancel:
            return "Cancel the current dictation";
        case BindingRole::CommandMode:
            return "Start a spoken command";
        case BindingRole::PasteLast:
            return "Paste the last dictation";
    }
    return "";
}

std::string PreferredTriggerForKeys(const std::vector<std::uint32_t>& keys) {
    std::set<std::string> modifiers;
    std::string key;
    for (const std::uint32_t vk : keys) {
        const char* modifier = ModifierToken(vk);
        if (modifier != nullptr) {
            modifiers.insert(modifier);
            continue;
        }
        const std::string name = KeyNameForVk(vk);
        if (name.empty() || !key.empty()) {
            return "";  // an unnamed key, or a second non-modifier key
        }
        key = name;
    }
    if (key.empty()) {
        return "";  // modifier-only: the spec's grammar needs a key identifier
    }
    // Fixed modifier order (the spec's own list) so one chord has one string.
    std::string trigger;
    for (const char* token : {"CTRL", "ALT", "SHIFT", "NUM", "LOGO"}) {
        if (modifiers.count(token) != 0) {
            trigger += std::string(trigger.empty() ? "" : "+") + token;
        }
    }
    return trigger.empty() ? key : trigger + "+" + key;
}

std::vector<PortalShortcut> ShortcutsForBindings(const std::vector<Binding>& bindings) {
    std::vector<PortalShortcut> shortcuts;
    for (const Binding& binding : bindings) {
        if (binding.keys.empty()) {
            continue;
        }
        PortalShortcut shortcut;
        shortcut.id = PortalShortcutId(binding.role);
        shortcut.description = PortalShortcutDescription(binding.role);
        shortcut.preferred_trigger = PreferredTriggerForKeys(binding.keys);
        shortcut.role = binding.role;
        shortcut.keys = binding.keys;
        shortcuts.push_back(std::move(shortcut));
    }
    return shortcuts;
}

bool SameShortcutSet(const std::vector<PortalShortcut>& a, const std::vector<PortalShortcut>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].description != b[i].description ||
            a[i].preferred_trigger != b[i].preferred_trigger || a[i].role != b[i].role ||
            a[i].keys != b[i].keys) {
            return false;
        }
    }
    return true;
}

const char* ToString(HotkeyBackendToken token) {
    switch (token) {
        case HotkeyBackendToken::X11:
            return "x11";
        case HotkeyBackendToken::Portal:
            return "portal";
        case HotkeyBackendToken::PortalUnsupported:
            return "portal-unsupported";
        case HotkeyBackendToken::Evdev:
            return "evdev";
        case HotkeyBackendToken::None:
            return "none";
    }
    return "none";
}

HotkeyBackendPlan PlanHotkeyBackend(bool x11_session, bool wayland_session,
                                    WaylandHotkeyBackend wayland, PortalProbeResult portal,
                                    bool evdev_enabled, bool x11_built) {
    HotkeyBackendPlan plan;
    plan.try_evdev = evdev_enabled;
    if (x11_session) {
        plan.try_x11 = x11_built;
        plan.token = x11_built ? HotkeyBackendToken::X11
                               : (evdev_enabled ? HotkeyBackendToken::Evdev : HotkeyBackendToken::None);
        return plan;
    }
    if (wayland_session && wayland != WaylandHotkeyBackend::Off) {
        if (portal == PortalProbeResult::Supported) {
            plan.try_portal = true;
            plan.token = HotkeyBackendToken::Portal;
            return plan;
        }
        if (portal == PortalProbeResult::Unsupported) {
            plan.token = HotkeyBackendToken::PortalUnsupported;
            return plan;
        }
    }
    plan.token = evdev_enabled ? HotkeyBackendToken::Evdev : HotkeyBackendToken::None;
    return plan;
}

// The config value with the documented fallback: Auto when unset, and Auto
// with one Warning when the value is not one of auto|portal|off.
WaylandHotkeyBackend WaylandHotkeyBackendFromSettings(const SettingsStore& settings) {
    const std::string raw = settings.GetString(kWaylandHotkeyBackendKey);
    const std::optional<WaylandHotkeyBackend> parsed = ParseWaylandHotkeyBackend(raw);
    if (parsed.has_value()) {
        return *parsed;
    }
    if (!raw.empty()) {
        lwf::Log::Warning(std::string(kWaylandHotkeyBackendKey) + " value '" + raw +
                          "' is not one of auto, portal, off; using auto");
    }
    return WaylandHotkeyBackend::Auto;
}

}  // namespace lwf::linuxplatform
