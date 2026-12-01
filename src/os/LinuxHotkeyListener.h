#pragma once

// Global hotkey listener for X11 (plan 2026-11-21, change C03).
//
// Grabs each configured chord on the root window with XGrabKey (the X11
// equivalent of the Windows keyboard hook): events for the grabbed
// combinations are delivered to this app and swallowed from the focused
// application, press and release alike. Key state comes from the event's
// modifier mask, so chords like Ctrl+D work even though only the final key
// is grabbed. Everything is funneled through the portable HotkeyTracker,
// exactly like the Windows adapter, so double-tap hands-free, cancel-armed
// and the AltGr guard behave identically.

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IHotkeyListener.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// P0-3 (audit C2): pure, Xlib-free auto-repeat release filter. With X
// default auto-repeat, a held key emits a synthetic KeyRelease (fake
// release) one repeat interval (~25ms) after each repeat KeyPress; the fake
// release ended hold-to-talk and the paired repeat press toggled hands-free
// inside the double-tap window. The primary fix is
// XkbSetDetectableAutoRepeat (server suppresses fake releases); this filter
// is the defense in depth for servers without that support: a KeyRelease
// arriving less than kFakeReleaseWindowMs after the same keycode's KeyPress
// is treated as a repeat's fake release and dropped. Header-only and
// portable so the core test suite drives it directly.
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

    // True when an X server is reachable (DISPLAY set and connects).
    static bool DisplayAvailable();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void RunLoop();
    void HandlePendingEvents(void* display);
    void HandleLearnEvent(void* display, const void* event, std::uint32_t keysym);
    void PushEvents(const std::vector<EngineEvent>& events);
};
