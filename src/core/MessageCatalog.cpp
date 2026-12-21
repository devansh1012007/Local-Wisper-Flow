#include "core/MessageCatalog.h"

#include <array>

namespace lwf::catalog {
namespace {

// Spec 3.4 table verbatim (message/next-step text is the spec's copy).
constexpr std::array<Entry, 15> kEntries {{
    {"E-01",
     "Light build, no speech engine",
     "No speech engine in this build. Install the full package or rebuild with LWF_BUILD_FULL=ON.",
     "doctor shows the build flag"},
    {"E-02",
     "No speech model configured",
     "No speech model yet. Dictation is unavailable.",
     "local-wisper-flow setup or model install"},
    {"E-03",
     "Model hash mismatch",
     "The model file does not match its checksum and was removed.",
     "model install again; report if it repeats"},
    {"E-04",
     "Hotkey grab fails (BadAccess)",
     "Another application owns this key.",
     "Choose a different key in setup"},
    {"E-05",
     "Wayland, no portal and no shortcut set",
     "Global shortcuts need a desktop shortcut on this session.",
     "Setup offers the GNOME shortcut command"},
    {"E-06",
     "evdev chosen, no input group",
     "evdev needs the input group. This gives keyboard read access system-wide.",
     "Confirm, or pick another backend"},
    {"E-07",
     "Injection failed, text saved",
     "Could not type into the focused app. Your text is in history (or on the clipboard).",
     "Paste manually, or --trigger paste-last"},
    {"E-08",
     "Focused window is privileged",
     "Dictation was not typed because a privileged window has focus.",
     "Click into a normal app and dictate again"},
    {"E-09",
     "No clipboard tool",
     "Install wl-clipboard (Wayland) or xclip (X11).",
     "Command shown"},
    {"E-10",
     "Microphone unavailable",
     "No microphone found.",
     "Check input device in system settings; doctor lists devices"},
    {"E-11",
     "Recording too short",
     "Recording was under 1 second and was ignored.",
     "Hold the key longer"},
    {"E-12",
     "Previous crash",
     "Local WisperFlow stopped unexpectedly last time. The report is at PATH.",
     "report to share with a maintainer"},
    {"E-13",
     "X server lost",
     "Lost the connection to the display. Reconnecting.",
     "Automatic; if it fails 5 times, doctor"},
    {"E-14",
     "Config invalid on reload",
     "config.json is invalid. Using the last working settings.",
     "Fix file or open TUI"},
    {"E-15",
     "Restart-only setting changed",
     "Saved. This change applies after a restart.",
     "autostart restart or --daemon restart"},
}};

}  // namespace

const Entry* All() {
    return kEntries.data();
}

std::size_t Count() {
    return kEntries.size();
}

std::optional<Entry> Find(const std::string& id) {
    for (const Entry& entry : kEntries) {
        if (id == entry.id) {
            return entry;
        }
    }
    return std::nullopt;
}

std::optional<Entry> For(ErrorCode code) {
    switch (code) {
        case ErrorCode::EngineUnavailable:
            return Find("E-01");
        case ErrorCode::ModelMissing:
            return Find("E-02");
        case ErrorCode::ChecksumMismatch:
            return Find("E-03");
        case ErrorCode::HookInstallFailed:
            return Find("E-04");
        case ErrorCode::InjectFailed:
            return Find("E-07");
        case ErrorCode::InjectBlockedElevated:
            return Find("E-08");
        case ErrorCode::ClipboardBusy:
            return Find("E-09");
        case ErrorCode::MicUnavailable:
        case ErrorCode::MicLost:
            return Find("E-10");
        case ErrorCode::ConfigCorrupt:
            return Find("E-14");
        // SttFailed / LlmFailed / LlmTimeout / DownloadFailed /
        // ModelLoadFailed / Unknown carry operational detail the user cannot
        // act on with a catalog next-step; callers use UserMessage(code).
        default:
            return std::nullopt;
    }
}

std::string FormatForNotification(ErrorCode code) {
    const std::optional<Entry> entry = For(code);
    if (!entry.has_value()) {
        return UserMessage(code);
    }
    return std::string(entry->message) + " Next: " + entry->next_step;
}

std::string DecodeLine(const std::string& id) {
    const std::optional<Entry> entry = Find(id);
    if (!entry.has_value()) {
        return std::string();
    }
    return std::string(entry->id) + ": " + entry->message + " Next: " + entry->next_step;
}

}  // namespace lwf::catalog
