#pragma once

// Linux StatusNotifierItem (org.kde.StatusNotifierItem) tray indicator for
// daemon state (issue #84).
//
// Design:
//   - The state mapping, icon/tooltip model, menu model, and action dispatch
//     live here as pure, D-Bus-free code so they are unit-testable on every
//     Linux build (headless/CI included) without a desktop session.
//   - The optional D-Bus backend in LinuxTray.cpp compiles under LWF_HAVE_DBUS
//     (libdbus-1). When libdbus-1, DBUS_SESSION_BUS_ADDRESS, or
//     org.kde.StatusNotifierWatcher is absent, Start() returns false and the
//     daemon continues running silently with zero desktop dependencies.
//   - Privacy: only high-level daemon state and short error labels cross the
//     tray surface. Transcripts never enter this interface.

#include "core/DictationFSM.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lwf::linuxtray {

// Protocol constants for org.kde.StatusNotifierItem + com.canonical.dbusmenu.
inline constexpr const char* kSniBusPrefix = "org.kde.StatusNotifierItem-";
inline constexpr const char* kSniObjectPath = "/StatusNotifierItem";
inline constexpr const char* kSniInterface = "org.kde.StatusNotifierItem";
inline constexpr const char* kSniWatcherService = "org.kde.StatusNotifierWatcher";
inline constexpr const char* kSniWatcherPath = "/StatusNotifierWatcher";
inline constexpr const char* kSniWatcherInterface = "org.kde.StatusNotifierWatcher";
inline constexpr const char* kDbusMenuPath = "/MenuBar";
inline constexpr const char* kDbusMenuInterface = "com.canonical.dbusmenu";
inline constexpr const char* kDbusPropertiesInterface = "org.freedesktop.DBus.Properties";

// Stable menu item IDs shared between menu layout construction and click handling.
inline constexpr int kMenuIdRoot = 0;
inline constexpr int kMenuIdStatus = 1;
inline constexpr int kMenuIdTogglePause = 2;
inline constexpr int kMenuIdOpenSettings = 3;
inline constexpr int kMenuIdSeparator = 4;
inline constexpr int kMenuIdQuit = 5;
inline constexpr int kMenuIdRestart = 6;
inline constexpr int kMenuIdSleep = 7;

enum class LinuxTrayState {
    Idle,
    Listening,
    Transcribing,
    Error,
    Paused,
    Sleeping,
};

enum class LinuxTrayAction {
    None,
    TogglePause,
    OpenSettings,
    Sleep,
    Restart,
    Quit,
};

// Pure projection of daemon FSM state + pause/error flags onto tray state.
// Precedence: explicit error > paused (when not actively finishing a session)
// > active listening/transcribing > idle.
inline LinuxTrayState MapFsmStateToTrayState(State fsm_state, bool dictation_enabled,
                                             bool has_error, bool is_sleeping = false) {
    if (has_error) {
        return LinuxTrayState::Error;
    }
    switch (fsm_state) {
        case State::ARMED:
        case State::CAPTURING:
            return LinuxTrayState::Listening;
        case State::TRANSCRIBING:
        case State::POSTPROCESSING:
        case State::EMITTING:
            return LinuxTrayState::Transcribing;
        case State::IDLE:
            if (is_sleeping) {
                return LinuxTrayState::Sleeping;
            }
            return dictation_enabled ? LinuxTrayState::Idle : LinuxTrayState::Paused;
    }
    return LinuxTrayState::Idle;
}

inline const char* ToString(LinuxTrayState state) {
    switch (state) {
        case LinuxTrayState::Idle:
            return "idle";
        case LinuxTrayState::Listening:
            return "listening";
        case LinuxTrayState::Transcribing:
            return "transcribing";
        case LinuxTrayState::Error:
            return "error";
        case LinuxTrayState::Paused:
            return "paused";
        case LinuxTrayState::Sleeping:
            return "sleeping";
    }
    return "idle";
}

struct LinuxTraySnapshot {
    LinuxTrayState state = LinuxTrayState::Idle;
    bool dictation_enabled = true;
    std::string icon_name;
    std::string sni_status;  // "Active" or "NeedsAttention"
    std::string title;
    std::string tooltip_title;
    std::string tooltip_body;

    bool operator==(const LinuxTraySnapshot& other) const {
        return state == other.state &&
               dictation_enabled == other.dictation_enabled &&
               icon_name == other.icon_name &&
               sni_status == other.sni_status &&
               title == other.title &&
               tooltip_title == other.tooltip_title &&
               tooltip_body == other.tooltip_body;
    }

    bool operator!=(const LinuxTraySnapshot& other) const {
        return !(*this == other);
    }
};

// Builds the StatusNotifierItem display snapshot for the given state.
// `detail` is an optional short status/error phrase (never transcript text).
LinuxTraySnapshot BuildTraySnapshot(LinuxTrayState state, bool dictation_enabled,
                                    const std::string& detail = "");

struct LinuxTrayMenuItem {
    int id = 0;
    std::string label;
    bool enabled = true;
    bool visible = true;
    bool separator = false;
};

// Builds the flat menu model served over com.canonical.dbusmenu.
std::vector<LinuxTrayMenuItem> BuildTrayMenu(LinuxTrayState state, bool dictation_enabled);

// Maps a com.canonical.dbusmenu `clicked` event item id to a daemon action.
LinuxTrayAction ResolveTrayMenuAction(int menu_item_id);

// Classifies an incoming D-Bus (interface, method) pair on the SNI object path.
enum class SniMethodKind {
    Unknown,
    Activate,
    ContextMenu,
    PropertiesGet,
    PropertiesGetAll,
    MenuGetLayout,
    MenuGetGroupProperties,
    MenuGetProperty,
    MenuEvent,
};

SniMethodKind ClassifySniMethod(std::string_view interface_name, std::string_view method_name);

class LinuxTray {
public:
    LinuxTray();
    ~LinuxTray();

    LinuxTray(const LinuxTray&) = delete;
    LinuxTray& operator=(const LinuxTray&) = delete;

    // Attempts to register a StatusNotifierItem on the session D-Bus.
    // Returns false and degrades silently when libdbus-1 is not built in,
    // DBUS_SESSION_BUS_ADDRESS is unset, or no StatusNotifierWatcher exists.
    bool Start();

    // Idempotent shutdown of the D-Bus worker thread and connection.
    void Stop();

    bool IsRunning() const;

    // Updates the displayed state; returns true if the snapshot changed.
    // Thread-safe; emits D-Bus change signals only on actual transitions.
    bool UpdateState(LinuxTrayState state, bool dictation_enabled,
                     const std::string& detail = "");

    // Pops the next pending user action from the tray menu (FIFO).
    // Thread-safe; intended to be drained from the daemon's main loop.
    bool PollAction(LinuxTrayAction& out);

    // Enqueues an action (used by the D-Bus callback and unit tests).
    void EnqueueAction(LinuxTrayAction action);

    LinuxTraySnapshot CurrentSnapshot() const;
    std::uint32_t MenuRevision() const;

    // True when compiled with LWF_HAVE_DBUS and DBUS_SESSION_BUS_ADDRESS is set.
    static bool DbusAvailable();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lwf::linuxtray
