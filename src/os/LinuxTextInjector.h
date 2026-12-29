#pragma once

// Text injection for the Linux port (plan 2026-11-21, change C05, decision
// D4). Two paths, chosen by session type:
//
//   X11     - direct typing through the XTest extension (XSendKey-style
//             XTestFakeKeyEvent), which lands in the focused window; if a
//             character has no keycode on the current layout the whole text
//             falls back to the clipboard path.
//   Wayland - places the text on the clipboard (wl-copy, xclip, xsel — first
//             available). When automatic paste is opted in (SetWaylandAutoPaste
//             or LWF_WAYLAND_AUTO_PASTE=1), tries the XDG Desktop Portal
//             org.freedesktop.portal.RemoteDesktop backend first, then falls
//             back to ydotool. When opted out, unavailable, or denied, leaves
//             the text on the clipboard and sends a notify-send toast asking
//             the user to press Ctrl+V.
//
// On X11 the clipboard path additionally synthesizes Ctrl+V via XTest, so
// the user-visible result is the same as direct typing. Like the Windows
// adapter, the previous clipboard content is restored best-effort shortly
// after the paste - but only after reading the clipboard back and
// confirming it still holds the injected text (FR-11); on Wayland the
// restore is skipped entirely so the dictation stays on the clipboard
// until consumed, and the notification says the previous clipboard was left
// in place.
//
// FR-09 focus guard (P1-3): before either path runs, the owner of the
// focused window is resolved (_NET_ACTIVE_WINDOW/XGetInputFocus ->
// _NET_WM_PID -> /proc/<pid>/status uid) and injection is refused with
// ErrorCode::InjectBlockedElevated when that window belongs to a different
// uid (for example a root-owned editor). This UID-only check does not
// identify a sudo password prompt inside a terminal owned by the current
// user. Unresolvable windows are logged once and injection proceeds.

#include "core/ITextInjector.h"
#include "os/ActiveWindow.h"
#include "os/LinuxProcess.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

class LinuxNotifier;

class LinuxTextInjector final : public ITextInjector {
public:
    enum class Session { X11, Wayland, Headless };
    enum class WaylandPasteBackend { ClipboardOnly, RemoteDesktopPortal, Ydotool };

    // Result of one asynchronous XDG Desktop Portal call after awaiting
    // org.freedesktop.portal.Request::Response(u response, a{sv} results).
    // response_code follows the portal spec: 0 = success, 1 = cancelled by
    // user, 2 = ended/denied.
    struct PortalResponse {
        bool ok = false;
        std::uint32_t response_code = 2;
        std::string session_handle;
        std::string error;
    };

    // Persistent RemoteDesktop portal seam (issue #82). Implementations MUST
    // keep a single D-Bus connection open across CreateSession, SelectDevices,
    // Start, NotifyKeyboardKeycode, and CloseSession because xdg-desktop-portal
    // destroys the session as soon as the caller's unique bus name disconnects.
    class IRemoteDesktopPortalBackend {
    public:
        virtual ~IRemoteDesktopPortalBackend() = default;
        virtual bool Available() const = 0;
        virtual PortalResponse CreateSession(const std::string& handle_token,
                                             const std::string& session_token) = 0;
        virtual PortalResponse SelectDevices(const std::string& session_handle,
                                             const std::string& handle_token) = 0;
        virtual PortalResponse Start(const std::string& session_handle,
                                     const std::string& handle_token) = 0;
        virtual PortalResponse NotifyKeyboardKeycode(const std::string& session_handle,
                                                     int keycode, bool pressed) = 0;
        virtual void CloseSession(const std::string& session_handle) = 0;
    };

    struct WaylandPasteResult {
        bool pasted = false;
        WaylandPasteBackend backend = WaylandPasteBackend::ClipboardOnly;
        bool portal_denied = false;
        std::string detail;
    };

    LinuxTextInjector();
    ~LinuxTextInjector() override;

    LinuxTextInjector(const LinuxTextInjector&) = delete;
    LinuxTextInjector& operator=(const LinuxTextInjector&) = delete;

    void InjectText(const std::string& text) override;
    InjectionOutcome LastOutcome() const override { return last_outcome_.load(); }

    void SetInjectDelayMs(int delay_ms) { inject_delay_ms_ = delay_ms; }
    void SetNotifier(LinuxNotifier* notifier) { notifier_ = notifier; }

    // Opt-in automatic Ctrl+V on Wayland (issue #82). When never set, reads
    // LWF_WAYLAND_AUTO_PASTE from the environment (default: disabled).
    void SetWaylandAutoPaste(bool enabled) { wayland_auto_paste_.store(enabled ? 1 : 0); }
    bool WaylandAutoPasteEnabled() const;

    // Injectable RemoteDesktop portal backend for tests; production installs
    // the native persistent sd-bus backend when built with LWF_HAVE_SDBUS.
    // Closes any currently active session before swapping backends.
    void SetPortalBackend(std::unique_ptr<IRemoteDesktopPortalBackend> backend);

    // Subprocess indirection for tests; defaults to the real runner.
    void SetRunner(lwf::process::Runner runner);

    // Focused-window privilege probe for tests (P1-3, FR-09): replaces the
    // real X11/_NET_WM_PID resolver (os/ActiveWindow.cpp) so the focus guard
    // is unit-testable without a display.
    void SetFocusedWindowProbe(std::function<FocusedWindowOwner()> probe);

    // Test seam for the clipboard restore (P1-6, FR-11): with async=false
    // the restore decision runs inline inside InjectText (no background
    // thread, no settling delay) so its readback/compare is deterministic
    // in unit tests. Production keeps the default (async) path.
    void SetRestoreAsync(bool async) { restore_async_ = async; }

    // Session detection honoring the LWF_INJECT_MODE override (x11/wayland/
    // clipboard) so behavior is testable and users can force a path.
    static Session DetectSession();

    // Keysym for one Unicode codepoint as used by the typing path: control
    // characters map to their X keysyms (Return, Tab), Latin-1 passes
    // through, everything else becomes the 0x01000000|cp keysym.
    static std::uint32_t CharToKeysym(std::uint32_t codepoint);

    // First available clipboard helper for the session, or nullptr-name.
    static std::string ChooseClipboardTool(Session session);

    // Pure seams for Wayland automatic paste (issue #82):
    //   1. XDG Desktop Portal org.freedesktop.portal.RemoteDesktop (persistent D-Bus)
    //   2. ydotool fallback (evdev KEY_LEFTCTRL=29, KEY_V=47)
    //   3. ClipboardOnly (with diagnostic guidance; also used on explicit denial)
    static constexpr int kEvdevLeftCtrl = 29;
    static constexpr int kEvdevKeyV = 47;
    static bool ParseWaylandAutoPasteEnv(const char* value);
    static WaylandPasteBackend ChooseWaylandPasteBackend(bool portal_available,
                                                         bool ydotool_available);
    static bool IsValidPortalSessionHandle(const std::string& path);
    static bool IsPortalResponseDenied(std::uint32_t response_code);
    static bool IsPortalPermissionDenied(const PortalResponse& response);
    static lwf::process::Command BuildYdotoolPasteCommand();

    // XKB core modifier bits which can turn ordinary text into shortcuts.
    // Shift is included because a still-held Shift also changes typed text;
    // LockMask/Mod2 (Caps/Num lock) are intentionally excluded.
    static constexpr std::uint32_t kTypingUnsafeModifierMask =
        (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7);
    static constexpr int kModifierReleaseTimeoutMs = 500;
    static bool HasUnsafeModifiersDown(std::uint32_t depressed_mods);

private:
    bool InjectViaTyping(const std::string& text);
    void InjectViaClipboard(const std::string& text);
    WaylandPasteResult PasteOnWayland();
    WaylandPasteResult PasteViaRemoteDesktopPortal();
    WaylandPasteResult PasteViaYdotool();
    void ClosePortalSession();
    bool PasteViaXTest();
    void RestoreClipboardLater(const std::string& saved, const std::string& injected);
    bool RestoreClipboardIfOurs(const std::string& saved, const std::string& injected);

    struct Impl;
    Impl* impl_;  // X11 state; opaque so this header stays X11-free
    LinuxNotifier* notifier_ = nullptr;
    lwf::process::Runner runner_;
    std::function<FocusedWindowOwner()> focus_probe_;
    std::unique_ptr<IRemoteDesktopPortalBackend> portal_backend_;
    std::string active_portal_session_;
    std::atomic<std::uint64_t> portal_seq_{0};
    std::thread restore_thread_;
    // P1-5: SetInjectDelayMs runs on the main thread (SIGHUP reload)
    // while the engine thread's Inject path reads it - atomic so the
    // reload never tears the read.
    std::atomic<int> inject_delay_ms_{0};
    std::atomic<int> wayland_auto_paste_{-1};  // -1: consult LWF_WAYLAND_AUTO_PASTE
    std::atomic<InjectionOutcome> last_outcome_{InjectionOutcome::Delivered};
    bool restore_async_ = true;
    bool focus_unknown_logged_ = false;
};
