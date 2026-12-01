#pragma once

// Opt-in global hotkey listener for Wayland sessions (plan 2026-11-21,
// change C04, decision D3).
//
// Wayland has no global-shortcuts portal on stock Ubuntu, so the opt-in
// backend reads keyboard events straight from /dev/input/event* — which the
// kernel only allows for the `input` group (documented in
// docs/UBUNTU_DEPS.md; `sudo usermod -aG input $USER` then re-login).
// Events are read passively (no EVIOCGRAB): the desktop keeps receiving
// them, exactly like the X11 grab does not disturb other clients. Only the
// configured chords are consumed; everything else is ignored.
//
// This is keylogger-adjacent by construction (any reader of /dev/input sees
// all keys), which is why it ships disabled (hotkey_evdev_enabled=false) and
// the docs call the privilege out loudly.

#include "core/EngineTypes.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IHotkeyListener.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// P0-6 (audit H8): testable poll-step core of the evdev loop. The loop used
// to check only POLLIN, so a dead fd (keyboard unplugged) made poll return
// instantly forever - a 100% CPU spin. This class owns the polled fd set:
// dead fds (POLLERR | POLLHUP | POLLNVAL) are closed and dropped from the
// set, and an empty set re-runs the injected scanner at most once per
// kEmptyRescanMs. The scanner returns freshly opened fds, so tests inject
// pipes and the daemon injects the /dev/input scan.
class EvdevDevicePoller {
public:
    using ScanFn = std::function<std::vector<int>()>;

    struct StepResult {
        std::vector<int> readable;  // fds with data ready to drain
        bool dropped_dead = false;   // at least one dead fd was dropped
        bool empty = false;          // the fd set is empty after this step
    };

    static constexpr int kPollTimeoutMs = 100;        // unchanged loop cadence
    static constexpr std::int64_t kEmptyRescanMs = 1000;  // rescan-when-empty

    // Takes ownership of the fds (closed on destruction or when they die).
    EvdevDevicePoller(std::vector<int> fds, ScanFn scan);
    ~EvdevDevicePoller();

    EvdevDevicePoller(const EvdevDevicePoller&) = delete;
    EvdevDevicePoller& operator=(const EvdevDevicePoller&) = delete;

    // One poll iteration with the kPollTimeoutMs timeout.
    StepResult StepOnce();

    bool IsEmpty() const { return fds_.empty(); }

private:
    void MaybeRescanWhenEmpty();

    std::vector<int> fds_;
    ScanFn scan_;
    std::int64_t last_rescan_ms_ = 0;
};

class LinuxHotkeyEvdev final : public IHotkeyListener {
public:
    LinuxHotkeyEvdev(std::vector<Binding> bindings, HotkeyTracker::Options options);
    ~LinuxHotkeyEvdev() override;

    LinuxHotkeyEvdev(const LinuxHotkeyEvdev&) = delete;
    LinuxHotkeyEvdev& operator=(const LinuxHotkeyEvdev&) = delete;

    void Start() override;
    void Stop() override;
    bool PollEvent(EngineEvent& out) override;
    void SetCancelArmed(bool armed) override;

    void UpdateBindings(std::vector<Binding> bindings);
    void SetTrackerOptions(const HotkeyTracker::Options& options);

    // True when at least one /dev/input/event* device is readable.
    static bool DevicesAvailable();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void RunLoop(std::vector<int> fds);
    void PushEvents(const std::vector<EngineEvent>& events);
};
