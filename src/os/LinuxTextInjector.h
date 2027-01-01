#pragma once

// Text injection for the Linux port (plan 2026-11-21, change C05, decision
// D4). Two paths, chosen by session type:
//
//   X11     - direct typing through the XTest extension (XSendKey-style
//             XTestFakeKeyEvent), which lands in the focused window. Literal
//             newlines always use clipboard paste so they are text, not Return.
//   Wayland - places the text on the clipboard (wl-copy, xclip, xsel — first
//             available). When automatic paste is opted in (SetWaylandAutoPaste
//             or LWF_WAYLAND_AUTO_PASTE=1), tries the XDG Desktop Portal
//             org.freedesktop.portal.RemoteDesktop backend first, then falls
//             back to ydotool. When opted out, unavailable, or denied, leaves
//             the text on the clipboard and sends a notify-send toast asking
//             the user to press Ctrl+V.
//
// On X11 the clipboard path uses Ctrl+Shift+V for recognized terminal WM_CLASS
// values and Ctrl+V elsewhere. On X11 the dictation is first placed by owning
// the CLIPBOARD selection in-process (LinuxSelectionOwner below); the previous
// text clipboard is then restored as soon as the pasting application has
// requested the selection and gone quiet (os/X11SelectionPolicy.h), and at
// the latest after the configurable clipboard_restore_delay_ms window
// (default 1500 ms), never over a copy made elsewhere. When the selection
// cannot be owned in-process the text goes through xclip as before and the
// restore is the timed readback-and-compare after that same window. On
// Wayland restore is skipped because the user pastes at an unknown time.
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
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

class LinuxNotifier;

// Issue #63 ("Linux: clipboard can be restored before a slow app has pasted"):
// the in-process owner of the X11 CLIPBOARD selection, behind an Xlib-free
// interface so the injector's restore-after-paste logic is testable without
// a display. Owning the selection in-process (instead of through an xclip
// subprocess, which answers the paste itself) makes the paste observable:
// the pasting application has to send the owner a SelectionRequest before it
// can read the text. The production implementation is os/X11SelectionOwner
// (app build with X11 only); tests install a fake through
// LinuxTextInjector::SetSelectionOwnerFactory.
struct LinuxSelectionOwner {
    virtual ~LinuxSelectionOwner() = default;

    // Snapshot of the requests counted as the paste since Own() returned.
    struct RequestStats {
        // Replies that carried the dictation's text (not the TIMESTAMP and
        // TARGETS bookkeeping) from windows other than those served during
        // the watcher grace window (x11sel::PasteRequestTracker).
        int served = 0;
        // Time of the most recent counted request; epoch when served == 0.
        // Consistent with <served>: read under one lock.
        std::chrono::steady_clock::time_point last;
    };

    // Takes the CLIPBOARD selection and starts serving <text>. Blocks for the
    // watcher grace window (x11sel::kWatcherGraceMs): requests from selection
    // watchers inspecting the new owner are served during it, and neither
    // they nor anything their windows ask later count as the paste
    // (x11sel::PasteRequestTracker). Returns false when the selection cannot
    // be owned in-process (no display, X error, text above the server's serve
    // cap, x11sel::ServeCapBytes - at most x11sel::kMaxServedBytes) or when
    // it was lost again inside the grace window (another client took it, or
    // the owner's event loop stopped) - the caller then falls back to xclip.
    virtual bool Own(const std::string& text) = 0;

    // Stops serving and releases the X resources; idempotent. If the owner
    // still held the selection, the clipboard becomes unowned.
    virtual void Release() = 0;

    virtual RequestStats RequestsServed() const = 0;
    // False once a SelectionClear arrived for the clipboard (another client
    // took the selection), the owner's event loop stopped, or the owner was
    // released.
    virtual bool OwnershipHeld() const = 0;
    // True when the selection was taken away by another client (a copy made
    // elsewhere), as opposed to lost by releasing the owner.
    virtual bool LostToAnotherClient() const = 0;
};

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
    void SetClipboardRestoreDelayMs(int delay_ms) {
        restore_delay_ms_.store(delay_ms < 250 ? 250 : (delay_ms > 10000 ? 10000 : delay_ms));
    }
    int ClipboardRestoreDelayMs() const { return restore_delay_ms_.load(); }
    // Automatically clear the clipboard before copying dictated text (default: true).
    // When true, stalled/unlaunchable format inspection or non-text clipboard contents
    // (e.g. screenshots or copied files) are cleared instead of blocking dictation.
    void SetAutoClearClipboard(bool enabled) { auto_clear_clipboard_.store(enabled); }
    bool AutoClearClipboard() const { return auto_clear_clipboard_.load(); }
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

    // Issue #87: per-dictation delivery options for the target window,
    // resolved by the daemon from the active window's AppProfile.
    struct InjectionOptions {
        // The profile's paste chord, in the Windows injector's vocabulary
        // (ctrl, shift, alt, v - e.g. "ctrl+shift+v"). Empty, or a chord
        // with a token the injector cannot press, keeps the injector's own
        // default: Ctrl+Shift+V for terminal window classes, Ctrl+V
        // elsewhere. "insert" is not part of the Linux vocabulary: the
        // dictation is placed in the CLIPBOARD selection only, and
        // Shift+Insert pastes the PRIMARY selection in xterm-like terminals.
        std::string paste_chord;
        // Replace line breaks with spaces before delivery, so the text is one
        // line - typed on X11, never a line break a terminal would run or an
        // app would treat as Enter.
        bool join_lines = false;
    };
    // Replaces the options source. Consulted once per InjectText on the
    // injecting thread; an empty source keeps the defaults.
    void SetInjectionOptionsProvider(std::function<InjectionOptions()> provider);

    // Xlib-free paste-chord decisions, exposed for tests. ParsePasteChord
    // mirrors the Windows injector's token vocabulary
    // (os/WindowsTextInjector.cpp) minus "insert" (see InjectionOptions).
    struct ParsedPasteChord {
        bool empty = false;
        bool ctrl = false;
        bool shift = false;
        bool alt = false;
        bool unknown_token = false;
    };
    static ParsedPasteChord ParsePasteChord(const std::string& chord);
    // The chord actually pressed for <requested>: itself when it parses, else
    // the terminal-aware default.
    static std::string ResolvePasteChord(const std::string& requested, bool focused_is_terminal);

    // Test seam for the clipboard restore (P1-6, FR-11): with async=false
    // the restore decision runs inline inside InjectText (no background
    // thread, no settling delay) so its readback/compare is deterministic
    // in unit tests. Production keeps the default (async) path.
    void SetRestoreAsync(bool async) { restore_async_ = async; }

    // Test seam for the paste-observed restore (issue #63): the loop reads
    // the time and sleeps between its polls through this pair. Production
    // keeps the default (the steady clock and real sleeps); tests install a
    // fake whose every sleep advances the time by exactly its length, so a
    // delay of seconds costs no wall time and the restore moment is pinned
    // to the millisecond.
    struct RestoreClock {
        std::function<std::chrono::steady_clock::time_point()> now = [] {
            return std::chrono::steady_clock::now();
        };
        std::function<void(std::chrono::milliseconds)> sleep_for = [](std::chrono::milliseconds d) {
            std::this_thread::sleep_for(d);
        };
    };
    void SetRestoreClock(RestoreClock clock) { restore_clock_ = std::move(clock); }

    // Test seam for the in-process X11 clipboard path (issue #63): replaces
    // the factory that creates the CLIPBOARD selection owner. The default
    // creates X11SelectionOwner (os/X11SelectionOwner.h) in builds with X11
    // and is empty without it (the xclip path then runs unchanged, as in
    // lwf_tests).
    using SelectionOwnerFactory = std::function<std::shared_ptr<LinuxSelectionOwner>()>;
    void SetSelectionOwnerFactory(SelectionOwnerFactory factory);

    // Session detection honoring the LWF_INJECT_MODE override (x11/wayland/
    // clipboard) so behavior is testable and users can force a path.
    static Session DetectSession();

    // Keysym for one Unicode codepoint as used by the typing path: control
    // characters map to their X keysyms (Return, Tab), Latin-1 passes
    // through, everything else becomes the 0x01000000|cp keysym.
    static std::uint32_t CharToKeysym(std::uint32_t codepoint);

    // Newlines must be pasted as text, never emitted as Return key presses.
    static bool RequiresClipboardPaste(const std::string& text);
    static bool IsTerminalWindowClass(const std::string& window_class);

    // Clipboard target lists are exposed by wl-paste --list-types and
    // xclip -o -t TARGETS. Unknown/rich/file/image targets are treated as
    // non-text so a dictation copy cannot destroy them.
    static bool HasNonTextClipboardTargets(const std::string& targets);
    static bool HasPlainTextClipboardTarget(const std::string& targets);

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
    void InjectViaClipboard(const std::string& text, const std::string& requested_chord);
    WaylandPasteResult PasteOnWayland();
    WaylandPasteResult PasteViaRemoteDesktopPortal();
    WaylandPasteResult PasteViaYdotool();
    void ClosePortalSession();
    // Presses the profile chord, or the terminal-aware default without a
    // usable one; records the chord pressed for the manual-paste hint.
    bool PasteViaXTest(const std::string& requested_chord);
    // Finishes a restore thread left over from an earlier dictation.
    void JoinPendingRestore();
    // Restore dispatcher: the in-process owner gets the paste-observed
    // restore, the xclip/wl-copy fallback the timed readback-and-compare.
    void ScheduleRestore(const std::shared_ptr<LinuxSelectionOwner>& owner,
                         const std::string& saved, const std::string& injected);
    void RestoreClipboardLater(const std::string& saved, const std::string& injected);
    bool RestoreClipboardIfOurs(const std::string& saved, const std::string& injected);
    // The paste-observed restore; when the owner reports the selection lost
    // it waits for the configured delay and runs RestoreClipboardIfOurs.
    bool RestoreAfterPasteObserved(const std::shared_ptr<LinuxSelectionOwner>& owner,
                                   const std::string& saved, const std::string& injected);

    struct Impl;
    Impl* impl_;  // X11 state; opaque so this header stays X11-free
    LinuxNotifier* notifier_ = nullptr;
    lwf::process::Runner runner_;
    std::function<FocusedWindowOwner()> focus_probe_;
    std::unique_ptr<IRemoteDesktopPortalBackend> portal_backend_;
    std::string active_portal_session_;
    std::atomic<std::uint64_t> portal_seq_{0};
    std::thread restore_thread_;
    SelectionOwnerFactory selection_owner_factory_;
    RestoreClock restore_clock_;
    // Owner of the current (or, after a restore, last) in-process placement.
    // Replaced on every injection; a still-serving owner keeps the
    // dictation available when there was no previous text to restore.
    std::shared_ptr<LinuxSelectionOwner> clipboard_owner_;
    // P1-5: SetInjectDelayMs runs on the main thread (SIGHUP reload)
    // while the engine thread's Inject path reads it - atomic so the
    // reload never tears the read.
    std::atomic<int> inject_delay_ms_{0};
    std::atomic<int> wayland_auto_paste_{-1};  // -1: consult LWF_WAYLAND_AUTO_PASTE
    std::atomic<int> restore_delay_ms_{1500};
    std::atomic<bool> auto_clear_clipboard_{true};
    std::atomic<InjectionOutcome> last_outcome_{InjectionOutcome::Delivered};
    bool restore_async_ = true;
    bool focus_unknown_logged_ = false;
    std::function<InjectionOptions()> options_provider_;
    // The chord the last clipboard placement pressed (or told the user to
    // press); drives the manual-paste hint.
    std::string last_paste_chord_;
};
