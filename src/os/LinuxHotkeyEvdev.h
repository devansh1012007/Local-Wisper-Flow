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
        bool dropped_dead = false;   // at least one dead fd was dropped
        bool empty = false;          // the fd set is empty after this step
        // Issue #67 (2026-12-28): how many dead fds this step CLOSED (one
        // per POLLERR/POLLHUP/POLLNVAL drop). The daemon replenishes the
        // cumulative device-open budget by this count - a closed fd returns
        // its slot, so replug cycles are budget-neutral.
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

// N-1 (review 2026-12-21): cumulative bound on device-fd opens per listener
// session. The per-scan cap above bounds SIMULTANEOUS devices, but the
// periodic hot-add rescan (kPeriodicRescanMs, R10-3) re-runs the selection
// forever, so the per-scan cap alone does not bound how many NEW device fds
// a long-running daemon may open over its uptime (pathological hot-add and
// flapping churn). 16x the simultaneous cap = 256 opens: far above any
// legitimate replug pattern (a replug usually gets a fresh /dev/input/eventN
// node and costs exactly one open; a reused minor is equally safe - it is
// absent from open_paths once its fd dropped, so it just consumes one slot),
// while hard-bounding the churn. The counter counts accepted candidates that
// would open a new fd (conservative: a failed open still consumed its slot)
// and is reset at each Start() - see LinuxHotkeyEvdev::Start for why the
// bound is per listening session rather than forever.
// Issue #67 (2026-12-28): the budget is now OUTSTANDING opens, not lifetime
// opens: every fd closed as dead (POLLERR/POLLHUP/POLLNVAL) returns its
// slot via EvdevReplenishCumulativeOpens, so a legitimate replug cycle
// (open -> dies -> fd closed -> replug -> open) is budget-neutral and a
// dock/Bluetooth user reconnecting for months keeps working. Only opens
// that never close still consume (a failed open() consumes its slot
// permanently; a live fd holds its slot while open). The bound therefore
// caps unreplenished churn, and kEvdevMaxDevices stays the hard
// concurrency bound.
constexpr std::size_t kEvdevMaxCumulativeDeviceOpens = kEvdevMaxDevices * 16;

// Issue #67: replenishment arithmetic (pure; pinned by tests). Each fd
// closed as dead returns one slot to the cumulative budget; the floor is 0
// (the counter can be below the closed count only if a Stop/Start raced a
// dying device, and Start resets the counter anyway).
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
    // N-1 (review 2026-12-21): how many of the accepted devices would open a
    // NEW fd (path not in the selection's open_paths input). The caller adds
    // this to its cumulative open counter after each scan; it is the
    // counter's per-scan delta.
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
// N-1 (review 2026-12-21): the selection also enforces the CUMULATIVE
// device-open bound across rescans. cumulative_opens is the caller's
// running count of accepted new-device opens for the current listening
// session (precondition: <= max_cumulative_opens); a candidate whose path
// is NOT in open_paths is excluded with an explicit cumulative reason once
// that budget is spent, checked before the probe (like the cap) so an
// exhausted budget also stops the per-rescan probe churn. Candidates
// already in open_paths never consume cumulative budget (their fd is
// already open; re-listing them opens nothing) and keep being accepted, so
// already-open devices keep working when the bound is hit. The defaults
// preserve the pre-N-1 behavior exactly (no cumulative bound, per-scan cap
// only); the daemon passes kEvdevMaxCumulativeDeviceOpens as the bound.
EvdevDeviceSelection SelectEvdevDevices(
    std::vector<std::string> paths,
    const EvdevCapabilityProbe& is_keyboard,
    std::size_t max_devices,
    std::size_t cumulative_opens = 0,
    std::size_t max_cumulative_opens = std::numeric_limits<std::size_t>::max(),
    const std::set<std::string>& open_paths = {});

// P1-4: true when a device's EV_KEY bitmap contains at least one code in
// the KEY_* range (1..0xFF, below BTN_MISC = 0x100). Mice/touchpads also
// carry EV_KEY, but only with BTN_* button codes (BTN_LEFT = 0x110), which
// must not qualify them as keyboards.
bool EvdevKeyBitsIndicateKeyboard(const unsigned char* key_bits, std::size_t bytes);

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

    void RunLoop(std::vector<EvdevDevicePoller::Device> devices);
    void PushEvents(const std::vector<EngineEvent>& events);
};
