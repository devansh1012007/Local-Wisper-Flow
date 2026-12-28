#pragma once

// Text injection for the Linux port (plan 2026-11-21, change C05, decision
// D4). Two paths, chosen by session type:
//
//   X11     - direct typing through the XTest extension (XSendKey-style
//             XTestFakeKeyEvent), which lands in the focused window. Literal
//             newlines always use clipboard paste so they are text, not Return.
//   Wayland - no injection API exists for unfocused apps: the text is placed
//             on the clipboard (wl-copy, xclip, xsel — first available) and
//             a notify-send toast asks the user to paste.
//
// On X11 the clipboard path uses Ctrl+Shift+V for recognized terminal WM_CLASS
// values and Ctrl+V elsewhere. The previous text clipboard is restored only
// if it still contains the injected text, after the configurable
// clipboard_restore_delay_ms window (default 1500 ms); on Wayland restore is
// skipped because the user pastes at an unknown time.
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
#include <string>
#include <thread>

class LinuxNotifier;

class LinuxTextInjector final : public ITextInjector {
public:
    enum class Session { X11, Wayland, Headless };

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
    void SetNotifier(LinuxNotifier* notifier) { notifier_ = notifier; }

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
    bool PasteViaXTest();
    void RestoreClipboardLater(const std::string& saved, const std::string& injected);
    bool RestoreClipboardIfOurs(const std::string& saved, const std::string& injected);

    struct Impl;
    Impl* impl_;  // X11 state; opaque so this header stays X11-free
    LinuxNotifier* notifier_ = nullptr;
    lwf::process::Runner runner_;
    std::function<FocusedWindowOwner()> focus_probe_;
    std::thread restore_thread_;
    // P1-5: SetInjectDelayMs runs on the main thread (SIGHUP reload)
    // while the engine thread's Inject path reads it - atomic so the
    // reload never tears the read.
    std::atomic<int> inject_delay_ms_{0};
    std::atomic<int> restore_delay_ms_{1500};
    std::atomic<InjectionOutcome> last_outcome_{InjectionOutcome::Delivered};
    bool restore_async_ = true;
    bool focus_unknown_logged_ = false;
    bool last_paste_target_terminal_ = false;
};
