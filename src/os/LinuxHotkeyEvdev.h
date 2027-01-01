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
#include <limits>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// P0-6 (audit H8): testable poll-step core of the evdev loop. The loop used
// to check only POLLIN, so a dead fd (keyboard unplugged) made poll return
// instantly forever - a 100% CPU spin. This class owns the polled fd set:
// dead fds (POLLERR | POLLHUP | POLLNVAL) are closed and dropped from the
// set, an empty set re-runs the injected scanner at most once per
// kEmptyRescanMs, and a NON-empty set also re-runs the scanner periodically
// (kPeriodicRescanMs, R10-3) so a keyboard hot-plugged while others stay
// open is picked up without touching the live devices. The scanner is
// handed the paths currently open and returns freshly opened devices NOT
// among them (path dedupe: a second open of the same node would duplicate
// every key event), so tests inject pipes and the daemon injects the
// /dev/input scan.
// EV_SYN report codes pinned from linux/input-event-codes.h.
constexpr std::uint16_t kEvdevSynReportCode = 0x00;
constexpr std::uint16_t kEvdevSynDroppedCode = 0x03;

enum class EvdevSyncAction { Process, BeginDrop, Discard, EndDrop };

class EvdevKeyState {
public:
    // Returns true when this is the first device to report the key down.
    bool KeyDown(int fd, std::uint32_t vk) {
        const bool new_for_device = keys_by_device_[fd].insert(vk).second;
        return new_for_device && pressed_.insert(vk).second;
    }

    // Returns true when no device still holds the key and the tracker should
    // receive its release.
    bool KeyUp(int fd, std::uint32_t vk) {
        const auto found = keys_by_device_.find(fd);
        if (found == keys_by_device_.end() || found->second.erase(vk) == 0) {
            return false;
        }
        if (found->second.empty()) {
            keys_by_device_.erase(found);
        }
        for (const auto& device : keys_by_device_) {
            if (device.second.count(vk) != 0) {
                return false;
            }
        }
        return pressed_.erase(vk) != 0;
    }

    // Returns keys that become globally released when a device disappears or
    // its event stream is resynchronized after SYN_DROPPED.
    std::vector<std::uint32_t> ReleaseDevice(int fd) {
        std::vector<std::uint32_t> released;
        const auto found = keys_by_device_.find(fd);
        if (found == keys_by_device_.end()) {
            return released;
        }
        for (const std::uint32_t vk : found->second) {
            bool held_elsewhere = false;
            for (const auto& device : keys_by_device_) {
                if (device.first != fd && device.second.count(vk) != 0) {
                    held_elsewhere = true;
                    break;
                }
            }
            if (!held_elsewhere && pressed_.erase(vk) != 0) {
                released.push_back(vk);
            }
        }
        keys_by_device_.erase(found);
        return released;
    }

    bool IsDown(std::uint32_t vk) const { return pressed_.count(vk) != 0; }

private:
    std::map<int, std::set<std::uint32_t>> keys_by_device_;
    std::set<std::uint32_t> pressed_;
};


// After SYN_DROPPED the kernel requires consumers to ignore input until the
// next SYN_REPORT. EndDrop tells the worker to synthesize releases for keys
// attributed to that device before accepting another key event.
inline EvdevSyncAction EvdevSyncActionForEvent(bool currently_dropping,
                                                bool is_sync_event,
                                                std::uint16_t sync_code) {
    if (!currently_dropping) {
        return is_sync_event && sync_code == kEvdevSynDroppedCode
                   ? EvdevSyncAction::BeginDrop
                   : EvdevSyncAction::Process;
    }
    return is_sync_event && sync_code == kEvdevSynReportCode
               ? EvdevSyncAction::EndDrop
               : EvdevSyncAction::Discard;
}

class EvdevDevicePoller {
public:
    // R10-3: one open device - its fd plus the /dev/input path it was opened
    // from. The path is the hot-add dedupe key. Tests may leave it empty (a
    // pathless device is never reported as open); the daemon always sets it.
    struct Device {
        int fd = -1;
        std::string path;
    };

    // R10-3: "scan now": open and return every keyboard-capable device whose
    // path is NOT in open_device_paths (an empty set means "everything is
    // new", which is what the empty-set rescan passes). The poller takes
    // ownership of the returned fds.
    using ScanFn =
        std::function<std::vector<Device>(const std::set<std::string>& open_device_paths)>;

    struct StepResult {
        std::vector<int> readable;  // fds with data ready to drain
        std::vector<Device> dropped_devices;  // closed fds, including their path
        bool dropped_dead = false;   // at least one dead fd was dropped
        bool empty = false;          // the fd set is empty after this step
        // Issue #67 (2026-12-28): how many dead fds this step CLOSED (one
        // per POLLERR/POLLHUP/POLLNVAL drop). The daemon replenishes the
        // device-open budget (kEvdevMaxActiveDeviceOpens) by this count - a
        // closed fd returns its slot, so replug cycles are budget-neutral.
        // INVARIANT: produced by the same branch as every dropped_devices
        // entry, so it always equals dropped_devices.size().
        std::size_t closed_dead = 0;
    };

    static constexpr int kPollTimeoutMs = 100;        // unchanged loop cadence
    static constexpr std::int64_t kEmptyRescanMs = 1000;  // rescan-when-empty
    // R10-3: hot-add pickup while devices stay open. No udev monitor exists
    // (no new deps allowed), so the worker re-scans /dev/input on this
    // interval; each pass only opens paths not already listened on.
    static constexpr std::int64_t kPeriodicRescanMs = 5000;

    // Takes ownership of the devices (fds closed on destruction or when
    // they die). periodic_rescan_ms is the hot-add interval; tests inject a
    // short one, the daemon keeps the kPeriodicRescanMs default.
    EvdevDevicePoller(std::vector<Device> devices, ScanFn scan,
                      std::int64_t periodic_rescan_ms = kPeriodicRescanMs);
    ~EvdevDevicePoller();

    EvdevDevicePoller(const EvdevDevicePoller&) = delete;
    EvdevDevicePoller& operator=(const EvdevDevicePoller&) = delete;

    // One poll iteration with the kPollTimeoutMs timeout.
    StepResult StepOnce();

    bool IsEmpty() const { return devices_.empty(); }

private:
    void MaybeRescanWhenEmpty();
    // R10-3: periodic hot-add rescan while the set is non-empty.
    void MaybeRescanPeriodically();
    std::set<std::string> OpenDevicePaths() const;

    std::vector<Device> devices_;
    ScanFn scan_;
    std::int64_t last_rescan_ms_ = 0;
    std::int64_t periodic_rescan_ms_ = kPeriodicRescanMs;
};

// P1-4 (audit H7, +UP-N6): the documented cap on simultaneously polled
// evdev devices (was 8; raised and documented - mice/touchpads no longer
// burn slots because non-key devices are filtered before the cap).
constexpr std::size_t kEvdevMaxDevices = 16;

// N-1 follow-up (issue #67): this is an ACTIVE descriptor ceiling, not a
// lifetime-open budget. OpenEventDevices increments it only for successful
// opens and the poller reports each closed/dead descriptor
// (StepResult::closed_dead) so the worker returns exactly that many slots
// through EvdevReplenishCumulativeOpens on the step that closed them.
// Replugging a keyboard therefore frees/reuses capacity rather than
// exhausting the listener over time: a replug cycle (open -> dies -> fd
// closed -> replug -> open) is budget-neutral, and only a live fd holds a
// slot. kEvdevMaxDevices stays the hard concurrency bound.
constexpr std::size_t kEvdevMaxActiveDeviceOpens = kEvdevMaxDevices;

// Issue #67: replenishment arithmetic (pure; pinned by tests). Each fd
// closed as dead returns one slot to the device-open budget (the active
// descriptor count above); the floor is 0 (the counter can be below the
// closed count only if a Stop/Start raced a dying device, and Start resets
// the counter anyway).
inline std::size_t EvdevReplenishCumulativeOpens(std::size_t cumulative_opens,
                                                 std::size_t closed_dead) {
    return cumulative_opens >= closed_dead ? cumulative_opens - closed_dead : 0;
}

// P1-4: capability probe for one /dev/input path. Returns true for devices
// that emit keyboard keys; on false, exclude_reason receives a short human
// reason for the log. The daemon passes the EVIOCGBIT probe; tests pass
// fakes, which keeps the selection below pure.
using EvdevCapabilityProbe =
    std::function<bool(const std::string& path, std::string& exclude_reason)>;

// P1-4: the result of the pure device selection: the accepted devices (in
// natural order, capped) plus one log line per excluded device naming the
// path and the reason.
struct EvdevDeviceSelection {
    std::vector<std::string> accepted;
    std::vector<std::string> excluded;  // "<path>: <reason>"
    // How many accepted paths are not already open. The scanner uses this
    // as an upper bound for one pass; the live counter advances only after
    // each actual successful open.
    std::size_t new_devices = 0;
};

// P1-4 (audit H7, +UP-N6): pure device selection. The old scan sorted the
// /dev/input listing LEXICALLY (event10 before event2) and opened the
// first kMaxDevices entries with no capability probe, so mice and
// touchpads occupied slots and real keyboards could be cut off. This
// selection: (1) natural (numeric) ordering by the event<N> suffix, (2)
// each device passes the injected capability probe (EV_KEY plus at least
// one KEY_* code on real hardware), (3) at most max_devices are accepted,
// counted after filtering, and (4) every excluded device is reported with
// its reason (cap-reached devices are excluded without probing).
//
// N-1 follow-up (issue #67): the optional second bound is an ACTIVE
// descriptor ceiling. The caller supplies its currently open fd count and
// reclaims one slot for every fd the poller closes. A fresh eventN node after
// an unplug is therefore eligible again; the counter never grows with daemon
// uptime. Already-open paths continue to be accepted without consuming slots.
EvdevDeviceSelection SelectEvdevDevices(
    std::vector<std::string> paths,
    const EvdevCapabilityProbe& is_keyboard,
    std::size_t max_devices,
    std::size_t active_opens = 0,
    std::size_t max_active_opens = std::numeric_limits<std::size_t>::max(),
    const std::set<std::string>& open_paths = {});

// P1-4: true when a device's EV_KEY bitmap contains at least one code in
// the KEY_* range (1..0xFF, below BTN_MISC = 0x100). Mice/touchpads also
// carry EV_KEY, but only with BTN_* button codes (BTN_LEFT = 0x110), which
// must not qualify them as keyboards.
bool EvdevKeyBitsIndicateKeyboard(const unsigned char* key_bits, std::size_t bytes);

// Pure evdev learn-mode state machine (Wayland/evdev parity with X11 learn mode).
// Supports both regular chords (e.g. Ctrl+Space, Ctrl+Shift+F9, F9) and
// modifier-only holds (e.g. RightAlt, LeftWin/Super held alone for 600 ms).
constexpr std::int64_t kEvdevLearnTimeoutMs = 10000;
constexpr std::int64_t kEvdevModifierOnlyHoldMs = 600;

enum class EvdevLearnExit { Ignore, Capture, Cancel };

class EvdevLearnPhase {
public:
    enum class Phase { Idle, Requested, Active };

    void Request() { phase_.store(Phase::Requested); }

    bool Begin() {
        Phase expected = Phase::Requested;
        return phase_.compare_exchange_strong(expected, Phase::Active);
    }

    bool End() {
        Phase expected = Phase::Active;
        return phase_.compare_exchange_strong(expected, Phase::Idle);
    }

    bool Busy() const { return phase_.load() != Phase::Idle; }
    Phase phase() const { return phase_.load(); }

private:
    std::atomic<Phase> phase_{Phase::Idle};
};

class EvdevLearnTracker {
public:
    static bool IsModifierVk(std::uint32_t vk) {
        switch (vk) {
            case 0x10:  // Shift
            case 0x11:  // Ctrl
            case 0x12:  // Alt
            case 0x5B:  // LeftWin / Super_L
            case 0x5C:  // RightWin / Super_R
            case 0xA0:  // LeftShift
            case 0xA1:  // RightShift
            case 0xA2:  // LeftCtrl
            case 0xA3:  // RightCtrl
            case 0xA4:  // LeftAlt
            case 0xA5:  // RightAlt
                return true;
            default:
                return false;
        }
    }

    EvdevLearnExit OnEvent(bool is_down, std::uint32_t vk, std::int64_t now_ms,
                           std::int64_t deadline_ms) {
        if (now_ms >= deadline_ms) {
            Reset();
            return EvdevLearnExit::Cancel;
        }
        if (is_down && vk == 0x1B) {  // Escape cancels immediately
            Reset();
            return EvdevLearnExit::Cancel;
        }
        if (HeldAloneFor(now_ms, kEvdevModifierOnlyHoldMs)) {
            captured_vks_.assign(held_mods_.begin(), held_mods_.end());
            return EvdevLearnExit::Capture;
        }
        if (IsModifierVk(vk)) {
            const std::set<std::uint32_t> before = held_mods_;
            if (is_down) {
                held_mods_.insert(vk);
            } else {
                held_mods_.erase(vk);
            }
            if (held_mods_.empty()) {
                Reset();
            } else if (!pending_mod_only_ || !is_down || held_mods_ != before) {
                held_since_ms_ = now_ms;
                pending_mod_only_ = true;
            }
            return EvdevLearnExit::Ignore;
        }
        if (!is_down) {
            return EvdevLearnExit::Ignore;
        }
        // Non-modifier key press: capture held modifiers + this key immediately.
        std::set<std::uint32_t> vks = held_mods_;
        vks.insert(vk);
        captured_vks_.assign(vks.begin(), vks.end());
        pending_mod_only_ = false;
        held_mods_.clear();
        held_since_ms_ = 0;
        return EvdevLearnExit::Capture;
    }

    EvdevLearnExit OnTick(std::int64_t now_ms, std::int64_t deadline_ms) {
        if (now_ms >= deadline_ms) {
            Reset();
            return EvdevLearnExit::Cancel;
        }
        if (HeldAloneFor(now_ms, kEvdevModifierOnlyHoldMs)) {
            captured_vks_.assign(held_mods_.begin(), held_mods_.end());
            return EvdevLearnExit::Capture;
        }
        return EvdevLearnExit::Ignore;
    }

    const std::vector<std::uint32_t>& CapturedVks() const { return captured_vks_; }

    std::string CapturedLabel() const {
        if (captured_vks_.empty()) {
            return {};
        }
        Binding binding;
        binding.role = BindingRole::PushToTalk;
        binding.keys = captured_vks_;
        return HotkeyBinding::Serialize(binding);
    }

    void Reset() {
        pending_mod_only_ = false;
        held_mods_.clear();
        captured_vks_.clear();
        held_since_ms_ = 0;
    }

private:
    bool HeldAloneFor(std::int64_t now_ms, std::int64_t hold_ms) const {
        return pending_mod_only_ && !held_mods_.empty() && (now_ms - held_since_ms_ >= hold_ms);
    }

    bool pending_mod_only_ = false;
    std::set<std::uint32_t> held_mods_;
    std::vector<std::uint32_t> captured_vks_;
    std::int64_t held_since_ms_ = 0;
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

    // Wayland/evdev daemon learn mode (parity with LinuxHotkeyListener).
    void BeginLearnMode();
    bool TryTakeLearnedBinding(std::string& out);
    bool LearnBusy() const;
    bool WorkerAlive() const;

    // True when at least one /dev/input/event* device is readable.
    static bool DevicesAvailable();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void RunLoop(std::vector<EvdevDevicePoller::Device> devices);
    void PushEvents(const std::vector<EngineEvent>& events);
};
