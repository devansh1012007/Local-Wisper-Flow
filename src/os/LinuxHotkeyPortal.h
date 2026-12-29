#pragma once

// Global hotkey listener for Wayland via XDG Desktop Portal GlobalShortcuts
// (issue #83).
//
// DECISION: Using org.freedesktop.portal.GlobalShortcuts lets hold-to-talk work
// on Wayland compositors (GNOME 48+, KDE Plasma, Hyprland, etc.) without `input`
// group membership (which exposes all keystrokes to every process of that user).
//
// The portal ties a GlobalShortcuts session to the D-Bus unique connection name
// that called CreateSession, so the live backend uses a persistent sd-bus
// connection when built with libsystemd (LWF_HAVE_SDBUS). On systems built
// without libsystemd-dev, PortalAvailable() returns false and LinuxPlatform
// falls back cleanly to evdev (if hotkey_evdev_enabled=true) or the trigger
// socket. No extra -dev packages are required to build on ubuntu-24.04/26.04.

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/IHotkeyListener.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace lwf::linuxportal {

// XDG Desktop Portal GlobalShortcuts v1 constants.
inline constexpr const char* kPortalBusName = "org.freedesktop.portal.Desktop";
inline constexpr const char* kPortalObjectPath = "/org/freedesktop/portal/desktop";
inline constexpr const char* kPortalGlobalShortcutsIface =
    "org.freedesktop.portal.GlobalShortcuts";
inline constexpr const char* kPortalRequestIface = "org.freedesktop.portal.Request";
inline constexpr const char* kPortalSessionIface = "org.freedesktop.portal.Session";
inline constexpr const char* kPortalPropertiesIface = "org.freedesktop.DBus.Properties";
inline constexpr const char* kPortalAppId = "io.github.devansh1012007.LocalWisperFlow";
inline constexpr std::uint32_t kMinPortalVersion = 1;

// Shortcut descriptor sent to BindShortcuts.
struct PortalShortcutSpec {
    std::string id;
    std::string description;
    std::string preferred_trigger;
};

// Maps a BindingRole to its stable portal shortcut id.
const char* ShortcutIdForRole(BindingRole role);

// Maps a portal shortcut id back to its BindingRole (nullopt if unknown).
std::optional<BindingRole> RoleFromShortcutId(const std::string& id);

// Human-readable label shown in the compositor's shortcut dialog.
const char* DescriptionForRole(BindingRole role);

// Converts a Binding to an XDG shortcuts spec preferred_trigger string
// (e.g. "CTRL+SUPER", "ALT+space"). Returns empty string if unmappable.
std::string BuildPreferredTrigger(const Binding& binding);

// Builds the deduplicated list of portal shortcut descriptors for bindings.
std::vector<PortalShortcutSpec> BuildShortcutSpecs(const std::vector<Binding>& bindings);

// Restricts a D-Bus request/session handle token to [A-Za-z0-9_].
// SECURITY: Prevents invalid or injected D-Bus object path segments.
std::string SanitizeToken(const std::string& raw);

// Builds the XDG portal request object path for a given unique bus name
// (e.g. ":1.42" -> "/org/freedesktop/portal/desktop/request/1_42/<token>").
// Returns empty string when sender or sanitized token is empty.
std::string PortalRequestPath(const std::string& unique_sender, const std::string& token);

// Parses portal version output such as "(<uint32 1>,)", "uint32 1", or "1".
std::optional<std::uint32_t> ParsePortalVersionText(const std::string& text);

// Pure state machine for the GlobalShortcuts portal session lifecycle and
// Activated/Deactivated signal translation. No D-Bus or OS dependencies.
class PortalShortcutState {
public:
    enum class Phase {
        Idle,
        Probing,
        CreatingSession,
        BindingShortcuts,
        Active,
        Failed,
        Stopped,
    };

    void Reset();
    void BeginProbe();
    bool OnVersionResult(std::uint32_t version);
    bool OnCreateSessionResponse(std::uint32_t response, const std::string& session_handle);
    bool OnBindShortcutsResponse(std::uint32_t response);

    // Translates a GlobalShortcuts Activated (activated=true) or Deactivated
    // (activated=false) signal into an EngineEvent when Active.
    // INVARIANT: PushToTalk tracks held state so duplicate presses are ignored
    // and Stop()/OnSessionClosed() can emit a synthetic PttRelease.
    std::optional<EngineEvent> OnShortcutSignal(const std::string& shortcut_id,
                                                bool activated,
                                                std::int64_t timestamp_ms);

    // Handles org.freedesktop.portal.Session.Closed. If PTT is held, emits
    // PttRelease so dictation cannot stay stuck open.
    std::optional<EngineEvent> OnSessionClosed(std::int64_t timestamp_ms);

    // Transitions to Stopped and emits PttRelease if PTT was held.
    std::optional<EngineEvent> Stop(std::int64_t timestamp_ms);

    void SetCancelArmed(bool armed);
    bool CancelArmed() const { return cancel_armed_; }
    bool PttHeld() const { return ptt_held_; }
    Phase GetPhase() const { return phase_; }
    const std::string& SessionHandle() const { return session_handle_; }
    const std::string& LastError() const { return last_error_; }

private:
    Phase phase_ = Phase::Idle;
    std::string session_handle_;
    std::string last_error_;
    bool cancel_armed_ = false;
    bool ptt_held_ = false;
};

// Abstract backend boundary so LinuxHotkeyPortal is unit-testable without a
// live Wayland compositor or D-Bus daemon.
class IPortalBackend {
public:
    struct Callbacks {
        std::function<void(const std::string& shortcut_id, bool activated, std::int64_t ts_ms)>
            on_shortcut;
        std::function<void(std::int64_t ts_ms)> on_session_closed;
    };

    virtual ~IPortalBackend() = default;

    // Checks whether the session bus exposes GlobalShortcuts with version >= 1.
    virtual bool IsAvailable() = 0;

    // Opens a persistent portal session, binds the provided shortcuts, and
    // delivers signals through callbacks until Stop() is called.
    // Returns false (setting error_out) on failure or user denial.
    virtual bool Start(const std::vector<PortalShortcutSpec>& shortcuts,
                       Callbacks callbacks,
                       std::string& session_handle_out,
                       std::string& error_out) = 0;

    // Closes the portal session and stops background signal delivery.
    virtual void Stop() = 0;
};

// Creates the native sd-bus backend when compiled with LWF_HAVE_SDBUS, or
// nullptr otherwise.
std::unique_ptr<IPortalBackend> CreateNativePortalBackend();

}  // namespace lwf::linuxportal

class LinuxHotkeyPortal final : public IHotkeyListener {
public:
    explicit LinuxHotkeyPortal(std::vector<Binding> bindings,
                               std::unique_ptr<lwf::linuxportal::IPortalBackend> backend = nullptr);
    ~LinuxHotkeyPortal() override;

    // True when this build has a portal backend AND the session exposes
    // org.freedesktop.portal.GlobalShortcuts version >= 1.
    static bool PortalAvailable();

    void Start() override;
    void Stop() override;
    bool PollEvent(EngineEvent& out) override;
    void SetCancelArmed(bool armed) override;
    void UpdateBindings(std::vector<Binding> bindings) override;

    lwf::linuxportal::PortalShortcutState::Phase Phase() const;
    std::string SessionHandle() const;

private:
    struct PendingSignal {
        bool is_session_closed = false;
        std::string shortcut_id;
        bool activated = false;
        std::int64_t ts_ms = 0;
    };

    mutable std::mutex mutex_;
    std::vector<Binding> bindings_;
    std::unique_ptr<lwf::linuxportal::IPortalBackend> backend_;
    lwf::linuxportal::PortalShortcutState state_;
    std::deque<EngineEvent> events_;
    bool starting_ = false;
    std::vector<PendingSignal> pending_start_signals_;
    std::atomic<bool> running_{false};
};
