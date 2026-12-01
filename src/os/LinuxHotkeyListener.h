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
