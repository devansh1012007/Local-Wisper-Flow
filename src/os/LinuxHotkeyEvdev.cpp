#include "os/LinuxHotkeyEvdev.h"

#include "core/Log.h"
#include "os/LinuxKeysym.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <deque>
#include <set>
#include <stdexcept>
#include <string>

// Frozen kernel ABI (linux/input.h). Declared locally instead of including
// the kernel header so the constants are pinned and visible in review.
namespace {

struct InputEvent {
    std::int64_t tv_sec;
    std::int64_t tv_usec;
    std::uint16_t type;
    std::uint16_t code;
    std::int32_t value;
};

constexpr std::uint16_t kEvSyn = 0x00;
constexpr std::uint16_t kEvKey = 0x01;

constexpr int kPollTimeoutMs = 100;

// P1-4: EVIOCGBIT(ev, len) request number, pinned locally like the constants
// above. Kernel formula (linux/input.h): _IOC(_IOC_READ=2, 'E'=0x45,
// 0x20 + ev, len) with the asm-generic bit layout every Ubuntu 24.04
// target uses (dir<<30 | size<<16 | type<<8 | nr). The tests static_assert
// the formula against the real kernel header, so ABI drift is caught there.
constexpr unsigned EvdevIocgbitRequest(unsigned ev, unsigned len) {
    return (2u << 30) | ((len & 0x3fffu) << 16) | (0x45u << 8) | ((0x20u + ev) & 0xffu);
}

// P1-4: frozen sizes for the two EVIOCGBIT probes: EV_MAX = 0x1f types (32
// bits) and KEY_MAX = 0x2ff codes (768 bits).
constexpr std::size_t kEvdevTypeBitmapBytes = 4;
constexpr std::size_t kEvdevKeyBitmapBytes = 96;

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// P1-4: natural (numeric) ordering of device node paths: digit runs compare
// numerically, everything else lexically, so event2 < event10 (the old
// lexical std::sort put event10 first and could cut event2 off the cap).
bool NaturalLess(const std::string& a, const std::string& b) {
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const bool a_digit = std::isdigit(static_cast<unsigned char>(a[i])) != 0;
        const bool b_digit = std::isdigit(static_cast<unsigned char>(b[j])) != 0;
        if (!a_digit || !b_digit) {
            if (a[i] != b[j]) {
                return static_cast<unsigned char>(a[i]) <
                       static_cast<unsigned char>(b[j]);
            }
            ++i;
            ++j;
            continue;
        }
        // Both runs start here; compare them numerically (leading zeros
        // stripped, then by length, then lexically for equal lengths).
        std::size_t a_end = i;
        std::size_t b_end = j;
        while (a_end < a.size() && std::isdigit(static_cast<unsigned char>(a[a_end])) != 0) {
            ++a_end;
        }
        while (b_end < b.size() && std::isdigit(static_cast<unsigned char>(b[b_end])) != 0) {
            ++b_end;
        }
        std::size_t a_begin = i;
        std::size_t b_begin = j;
        while (a_begin + 1 < a_end && a[a_begin] == '0') {
            ++a_begin;
        }
        while (b_begin + 1 < b_end && b[b_begin] == '0') {
            ++b_begin;
        }
        const std::size_t a_len = a_end - a_begin;
        const std::size_t b_len = b_end - b_begin;
        if (a_len != b_len) {
            return a_len < b_len;
        }
        const int run_cmp = a.compare(a_begin, a_len, b, b_begin, b_len);
        if (run_cmp != 0) {
            return run_cmp < 0;
        }
        // Equal numeric value: fewer leading zeros first keeps the order
        // total; then continue past the runs.
        if ((a_end - i) != (b_end - j)) {
            return (a_end - i) < (b_end - j);
        }
        i = a_end;
        j = b_end;
    }
    // A strict prefix sorts first ("event2" before "event2-mouse").
    return (a.size() - i) < (b.size() - j);
}

std::vector<std::string> ListEventDevices() {
    std::vector<std::string> devices;
    DIR* dir = ::opendir("/dev/input");
    if (dir == nullptr) {
        return devices;
    }
    while (const dirent* entry = ::readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.rfind("event", 0) == 0) {
            devices.push_back("/dev/input/" + name);
        }
    }
    ::closedir(dir);
    // No sort here on purpose: SelectEvdevDevices owns the ordering now and
    // sorts NATURALLY (the old lexical sort here was the event10-before-event2
    // bug, P1-4).
    return devices;
}

// P1-4 (audit H7, +UP-N6): the daemon's capability probe. A device qualifies
// only when EVIOCGBIT(0) says it carries EV_KEY AND EVIOCGBIT(EV_KEY) exposes
// at least one usable KEY_* code. Mice and touchpads also carry EV_KEY, but
// only with BTN_* button codes, so the second check filters them out.
bool EvdevDeviceIsKeyboard(const std::string& path, std::string& exclude_reason) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        exclude_reason = std::string("open failed: ") + std::strerror(errno);
        return false;
    }
    unsigned char type_bits[kEvdevTypeBitmapBytes] = {};
    if (::ioctl(fd, EvdevIocgbitRequest(0, sizeof(type_bits)), type_bits) < 0) {
        ::close(fd);
        exclude_reason = "EVIOCGBIT(0) failed: " + std::string(std::strerror(errno));
        return false;
    }
    if ((type_bits[kEvKey / 8] & (1u << (kEvKey % 8))) == 0) {
        ::close(fd);
        exclude_reason = "no EV_KEY capability";
        return false;
    }
    unsigned char key_bits[kEvdevKeyBitmapBytes] = {};
    if (::ioctl(fd, EvdevIocgbitRequest(kEvKey, sizeof(key_bits)), key_bits) < 0) {
        ::close(fd);
        exclude_reason =
            "EVIOCGBIT(EV_KEY) failed: " + std::string(std::strerror(errno));
        return false;
    }
    ::close(fd);
    if (!EvdevKeyBitsIndicateKeyboard(key_bits, sizeof(key_bits))) {
        exclude_reason = "EV_KEY has no KEY_* codes (buttons only)";
        return false;
    }
    return true;
}

// The device-open step the worker runs when it starts, when every fd died
// (P0-6: unplug must not kill the backend for good) and periodically while
// devices stay open (R10-3: hot-add pickup). P1-4: candidates come from the
// capability-filtered, naturally ordered, capped selection; every excluded
// device is logged with its reason (once per scan, because this runs once
// per scan). R10-3: paths already listened on are skipped - a second open
// of the same evdev node gives the new fd its own event queue, so every key
// would fire twice; the skip set is the hot-add dedupe.
// Issue #67: the selection also checks the active descriptor ceiling. Its
// count is incremented only after open(2) succeeds and reclaimed when the
// poller closes a dead descriptor; failed opens and replug cycles do not
// consume a process-lifetime allowance.
std::vector<EvdevDevicePoller::Device> OpenEventDevices(
    const std::set<std::string>& open_paths, std::size_t& active_opens,
    std::size_t max_active_opens) {
    const EvdevDeviceSelection selection =
        SelectEvdevDevices(ListEventDevices(), EvdevDeviceIsKeyboard, kEvdevMaxDevices,
                           active_opens, max_active_opens, open_paths);
    for (const std::string& line : selection.excluded) {
        lwf::Log::Info("evdev hotkey: " + line);
    }
    std::vector<EvdevDevicePoller::Device> devices;
    for (const std::string& device : selection.accepted) {
        if (open_paths.count(device) > 0) {
            continue;  // already listening on this node
        }
        const int fd = ::open(device.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            devices.push_back(EvdevDevicePoller::Device{fd, device});
            ++active_opens;  // only a successful, live descriptor consumes capacity
            lwf::Log::Info("evdev hotkey: listening on " + device);
        } else {
            lwf::Log::Debug("evdev hotkey: open failed for " + device + ": " +
                            std::strerror(errno));
        }
    }
    return devices;
}

}  // namespace

// P1-4 (audit H7, +UP-N6): pure device selection (see the header for the
// contract): natural ordering, injected capability probe, cap counted after
// filtering, one excluded-reason line per rejected candidate. Cap-reached
// devices are excluded without probing them.
// The optional second bound is an active descriptor ceiling. The caller
// reclaims capacity on every close, so hot-unplug/replug cycles do not spend
// a process-lifetime budget.
EvdevDeviceSelection SelectEvdevDevices(
    std::vector<std::string> paths, const EvdevCapabilityProbe& is_keyboard,
    std::size_t max_devices, std::size_t active_opens,
    std::size_t max_active_opens, const std::set<std::string>& open_paths) {
    EvdevDeviceSelection selection;
    std::sort(paths.begin(), paths.end(), NaturalLess);
    std::size_t new_accepts = 0;  // N-1: budget slots consumed this scan
    for (std::string& path : paths) {
        if (selection.accepted.size() >= max_devices) {
            selection.excluded.push_back(
                path + ": excluded: device cap reached (" +
                std::to_string(max_devices) + " keyboard devices already accepted)");
            continue;
        }
        const bool already_open = open_paths.count(path) > 0;
        // N-1: checked before the probe, like the cap, so an exhausted
        // budget also stops the per-rescan probe churn; already-open
        // candidates skip this check entirely (they keep being accepted).
        if (!already_open && active_opens + new_accepts >= max_active_opens) {
            selection.excluded.push_back(
                path + ": excluded: active device-open limit reached (" +
                std::to_string(max_active_opens) +
                " live keyboard descriptors)");
            continue;
        }
        std::string reason;
        if (is_keyboard && !is_keyboard(path, reason)) {
            if (reason.empty()) {
                reason = "not a keyboard";
            }
            selection.excluded.push_back(path + ": excluded: " + reason);
            continue;
        }
        selection.accepted.push_back(std::move(path));
        if (!already_open) {
            ++new_accepts;
        }
    }
    selection.new_devices = new_accepts;
    return selection;
}

// P1-4: KEY_* codes are 1..0xFF (below BTN_MISC = 0x100, i.e. the first 32
// bytes of the EV_KEY bitmap). A non-zero byte there means the device emits
// real keyboard keys; BTN_LEFT (0x110) lives in byte 34 and never counts.
bool EvdevKeyBitsIndicateKeyboard(const unsigned char* key_bits, std::size_t bytes) {
    constexpr std::size_t kBtnMiscByte = 0x100 / 8;  // 32
    const std::size_t usable = std::min(bytes, kBtnMiscByte);
    for (std::size_t byte = 0; byte < usable; ++byte) {
        if (key_bits[byte] != 0) {
            return true;
        }
    }
    return false;
}

// P0-6 (audit H8): the poll-step core, extracted so the fd set is
// injectable. Dead fds are closed and dropped; an empty set rescans via
// the injected scanner at most once per kEmptyRescanMs; a non-empty set
// rescans periodically (kPeriodicRescanMs) to pick up hot-added devices
// without closing the live ones (R10-3). All timing keeps the original
// 100 ms loop timeout.
EvdevDevicePoller::EvdevDevicePoller(std::vector<Device> devices, ScanFn scan,
                                     std::int64_t periodic_rescan_ms)
    : devices_(std::move(devices)),
      scan_(std::move(scan)),
      periodic_rescan_ms_(periodic_rescan_ms) {
    // The caller just scanned to produce these devices (Start's open pass),
    // so the periodic hot-add countdown starts now. A poller CONSTRUCTED
    // empty keeps last_rescan_ms_ = 0 so its first empty step still rescans
    // immediately (tests and the unplug-replug path rely on that).
    if (!devices_.empty()) {
        last_rescan_ms_ = NowMs();
    }
}

EvdevDevicePoller::~EvdevDevicePoller() {
    for (const Device& device : devices_) {
        ::close(device.fd);
    }
}

// The paths currently listened on: the scanner's dedupe key. Test fakes may
// carry no path; those are never reported (an empty path is not a node).
std::set<std::string> EvdevDevicePoller::OpenDevicePaths() const {
    std::set<std::string> paths;
    for (const Device& device : devices_) {
        if (!device.path.empty()) {
            paths.insert(device.path);
        }
    }
    return paths;
}

void EvdevDevicePoller::MaybeRescanWhenEmpty() {
    if (!devices_.empty() || !scan_) {
        return;
    }
    // A set that just emptied (last device died) waits a full second
    // before the first rescan so a flapping device cannot churn opens.
    if (NowMs() - last_rescan_ms_ < kEmptyRescanMs) {
        return;
    }
    last_rescan_ms_ = NowMs();
    const std::vector<Device> reopened = scan_(std::set<std::string>{});
    if (reopened.empty()) {
        return;
    }
    devices_ = std::move(reopened);
    lwf::Log::Info("evdev hotkey: re-opened " + std::to_string(devices_.size()) +
                   " device(s) after rescan");
}

// R10-3: the hot-add half of the rescan policy. A keyboard plugged in after
// Start stayed invisible forever while other devices lived (the scan above
// only fired on a COMPLETELY empty set, and no udev monitor exists). Every
// periodic_rescan_ms_ the worker asks the scanner for devices whose paths
// are not open yet and appends them; devices already polled are never
// closed, so the rescan cannot interrupt an active listener. The empty-set
// case stays with MaybeRescanWhenEmpty (different cadence and semantics).
void EvdevDevicePoller::MaybeRescanPeriodically() {
    if (devices_.empty() || !scan_) {
        return;
    }
    if (periodic_rescan_ms_ <= 0) {
        return;  // disabled (tests pinning the pre-R10-3 behavior)
    }
    if (NowMs() - last_rescan_ms_ < periodic_rescan_ms_) {
        return;
    }
    last_rescan_ms_ = NowMs();
    const std::vector<Device> added = scan_(OpenDevicePaths());
    if (added.empty()) {
        return;
    }
    devices_.insert(devices_.end(), added.begin(), added.end());
    lwf::Log::Info("evdev hotkey: picked up " + std::to_string(added.size()) +
                   " hot-added device(s) in the periodic rescan");
}

EvdevDevicePoller::StepResult EvdevDevicePoller::StepOnce() {
    StepResult result;
    if (devices_.empty()) {
        MaybeRescanWhenEmpty();
        if (devices_.empty()) {
            ::poll(nullptr, 0, kPollTimeoutMs);
            result.empty = true;
            return result;
        }
    } else {
        MaybeRescanPeriodically();
    }

    std::vector<struct pollfd> poll_fds;
    poll_fds.reserve(devices_.size());
    for (const Device& device : devices_) {
        struct pollfd pfd{};
        pfd.fd = device.fd;
        pfd.events = POLLIN;
        poll_fds.push_back(pfd);
    }
    const int ready = ::poll(poll_fds.data(), static_cast<nfds_t>(poll_fds.size()),
                             kPollTimeoutMs);
    if (ready <= 0) {
        result.empty = devices_.empty();
        return result;
    }

    std::vector<Device> alive;
    alive.reserve(devices_.size());
    for (std::size_t i = 0; i < poll_fds.size(); ++i) {
        struct pollfd& pfd = poll_fds[i];
        if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            lwf::Log::Warning("evdev hotkey: device fd " + std::to_string(pfd.fd) +
                              " failed (POLLERR/POLLHUP/POLLNVAL); closing and " +
                              "dropping it");
            result.dropped_devices.push_back(devices_[i]);
            ::close(pfd.fd);
            result.dropped_dead = true;
            // Issue #67: each closed fd returns one device-open budget slot
            // (see EvdevReplenishCumulativeOpens) so replug cycles stay
            // budget-neutral.
            ++result.closed_dead;
            continue;
        }
        alive.push_back(devices_[i]);
        if ((pfd.revents & POLLIN) != 0) {
            result.readable.push_back(pfd.fd);
        }
    }
    devices_ = std::move(alive);
    if (devices_.empty()) {
        last_rescan_ms_ = NowMs();
    }
    result.empty = devices_.empty();
    return result;
}

struct LinuxHotkeyEvdev::Impl {
    std::mutex state_mutex;  // guards bindings_, tracker_, and key state
    std::vector<Binding> bindings;
    HotkeyTracker tracker;
    EvdevKeyState key_state;

    std::mutex queue_mutex;
    std::deque<EngineEvent> events;
    bool has_learned = false;
    std::string learned_binding;

    EvdevLearnPhase learn_phase;
    bool learn_active = false;
    std::int64_t learn_deadline_ms = 0;
    EvdevLearnTracker learn_tracker;

    std::atomic<bool> stop{false};
    std::atomic<bool> worker_running{false};
    std::atomic<bool> devices_open{false};

    // Worker-thread-only set: ignore input from a device until SYN_REPORT
    // after it signals SYN_DROPPED.
    std::set<int> sync_dropped_devices;

    // Active descriptor count, not lifetime opens. Incremented only after
    // successful open and decremented for every fd dropped by the poller.
    std::size_t active_device_opens = 0;

    std::thread worker;
};

LinuxHotkeyEvdev::LinuxHotkeyEvdev(std::vector<Binding> bindings,
                                   HotkeyTracker::Options options)
    : impl_(new Impl) {
    impl_->bindings = std::move(bindings);
    impl_->tracker.SetOptions(options);
}

LinuxHotkeyEvdev::~LinuxHotkeyEvdev() {
    Stop();
}

bool LinuxHotkeyEvdev::DevicesAvailable() {
    // P1-4: "available" means a keyboard-capable device would be selected —
    // the same capability probe the open path uses, so a box where only a
    // mouse is readable reports evdev as unavailable (Start would throw
    // anyway).
    const EvdevDeviceSelection selection =
        SelectEvdevDevices(ListEventDevices(), EvdevDeviceIsKeyboard, kEvdevMaxDevices);
    return !selection.accepted.empty();
}

void LinuxHotkeyEvdev::Start() {
    if (impl_->worker_running.load()) {
        return;  // already running
    }
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        impl_->tracker.SetBindings(impl_->bindings);
    }
    // The cap measures live fds only. Stop/Start resets the count, while
    // ordinary unplug is reclaimed by RunLoop when the poller closes that fd.
    impl_->active_device_opens = 0;
    std::vector<EvdevDevicePoller::Device> devices = OpenEventDevices(
        std::set<std::string>{}, impl_->active_device_opens,
        kEvdevMaxActiveDeviceOpens);
    if (devices.empty()) {
        throw std::runtime_error(
            "no readable /dev/input/event* devices (Wayland hotkey needs the "
            "`input` group: sudo usermod -aG input $USER, then re-login)");
    }
    impl_->devices_open.store(true);
    impl_->stop.store(false);
    impl_->worker_running.store(true);
    // R10-5: if the thread cannot be created (std::thread throws, e.g.
    // EAGAIN under thread exhaustion), the closure holding the fds is
    // destroyed WITHOUT closing them (Device has no closing destructor)
    // and worker_running/devices_open stay true, wedging every future
    // Start(). Keep the raw fd list so the failure path can close them,
    // then restore the flags and rethrow.
    std::vector<int> opened_fds;
    opened_fds.reserve(devices.size());
    for (const EvdevDevicePoller::Device& device : devices) {
        opened_fds.push_back(device.fd);
    }
    try {
        impl_->worker = std::thread([this, devices = std::move(devices)]() mutable {
            RunLoop(std::move(devices));
        });
    } catch (...) {
        for (const int fd : opened_fds) {
            ::close(fd);
        }
        impl_->worker_running.store(false);
        impl_->devices_open.store(false);
        throw;
    }
}

void LinuxHotkeyEvdev::Stop() {
    if (!impl_->worker_running.load()) {
        return;
    }
    impl_->stop.store(true);
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    impl_->worker_running.store(false);
    impl_->devices_open.store(false);
}

bool LinuxHotkeyEvdev::PollEvent(EngineEvent& out) {
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    if (impl_->events.empty()) {
        return false;
    }
    out = impl_->events.front();
    impl_->events.pop_front();
    return true;
}

void LinuxHotkeyEvdev::SetCancelArmed(bool armed) {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->tracker.SetCancelArmed(armed);
}

void LinuxHotkeyEvdev::UpdateBindings(std::vector<Binding> bindings) {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->bindings = std::move(bindings);
    impl_->tracker.SetBindings(impl_->bindings);
}

void LinuxHotkeyEvdev::SetTrackerOptions(const HotkeyTracker::Options& options) {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->tracker.SetOptions(options);
}

void LinuxHotkeyEvdev::BeginLearnMode() {
    impl_->learn_phase.Request();
}

bool LinuxHotkeyEvdev::TryTakeLearnedBinding(std::string& out) {
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    if (!impl_->has_learned) {
        return false;
    }
    impl_->has_learned = false;
    out = impl_->learned_binding;
    return true;
}

bool LinuxHotkeyEvdev::LearnBusy() const {
    return impl_ != nullptr && impl_->learn_phase.Busy();
}

bool LinuxHotkeyEvdev::WorkerAlive() const {
    return impl_ != nullptr && impl_->worker_running.load();
}

void LinuxHotkeyEvdev::RunLoop(std::vector<EvdevDevicePoller::Device> devices) {
    // The poller owns the fds and identifies any that die. Per-device key
    // ownership lets us synthesize key-up events for only the lost keyboard,
    // so a missing release cannot leave the tracker stuck in CAPTURING.
    EvdevDevicePoller poller(
        std::move(devices),
        [this](const std::set<std::string>& open_paths) {
            return OpenEventDevices(open_paths, impl_->active_device_opens,
                                    kEvdevMaxActiveDeviceOpens);
        });

    const auto release_device_keys = [this](int fd) {
        std::vector<EngineEvent> generated;
        {
            std::lock_guard<std::mutex> lock(impl_->state_mutex);
            const std::vector<std::uint32_t> released = impl_->key_state.ReleaseDevice(fd);
            for (const std::uint32_t vk : released) {
                RawKeyEvent release;
                release.vk = vk;
                release.is_down = false;
                release.injected = false;
                release.timestamp_ms = NowMs();
                TrackerResult result = impl_->tracker.Feed(release);
                generated.insert(generated.end(), result.events.begin(), result.events.end());
            }
        }
        impl_->sync_dropped_devices.erase(fd);
        PushEvents(generated);
    };

    impl_->learn_active = false;
    impl_->learn_phase.End();
    impl_->learn_tracker.Reset();

    const auto finish_learn_capture = [this]() {
        const std::string label = impl_->learn_tracker.CapturedLabel();
        impl_->learn_tracker.Reset();
        impl_->learn_active = false;
        if (!label.empty()) {
            {
                std::lock_guard<std::mutex> lock(impl_->queue_mutex);
                impl_->learned_binding = label;
                impl_->has_learned = true;
            }
            lwf::Log::Info("evdev hotkey: learned binding " + label);
        }
        impl_->learn_phase.End();
    };

    const auto finish_learn_cancel = [this](const char* reason) {
        impl_->learn_tracker.Reset();
        impl_->learn_active = false;
        lwf::Log::Info(std::string("evdev hotkey: learn mode ") + reason);
        impl_->learn_phase.End();
    };

    while (!impl_->stop.load()) {
        if (impl_->learn_phase.Begin()) {
            impl_->learn_active = true;
            impl_->learn_deadline_ms = NowMs() + kEvdevLearnTimeoutMs;
            impl_->learn_tracker.Reset();
            lwf::Log::Info("evdev hotkey: learn mode active (press the new hotkey; Escape cancels)");
        }

        const EvdevDevicePoller::StepResult step = poller.StepOnce();
        // Issue #67: return one device-open slot for every fd this step
        // closed as dead (POLLERR/POLLHUP/POLLNVAL). The ceiling counts live
        // descriptors only, so a replug cycle (open -> dies -> fd closed ->
        // replug -> open) is budget-neutral and a long-running daemon with
        // repeated dock/Bluetooth reconnects keeps picking up new keyboards;
        // only a live fd holds its slot. EvdevReplenishCumulativeOpens floors
        // at 0. This is the ONE accounting point for closed fds: the loop
        // below must not decrement again (closed_dead == dropped_devices
        // size, see StepResult). The worker thread is the sole writer of
        // active_device_opens between Start and Stop (Start resets it before
        // the worker exists, Stop joins the worker before returning), so
        // this decrement races nothing.
        impl_->active_device_opens = EvdevReplenishCumulativeOpens(
            impl_->active_device_opens, step.closed_dead);
        for (const EvdevDevicePoller::Device& dropped : step.dropped_devices) {
            // Closing an evdev node loses any key-up not yet read. Convert
            // every key still attributed to this fd into a release.
            release_device_keys(dropped.fd);
        }

        for (const int fd : step.readable) {
            // Drain the device; sync events flush the batch. After
            // SYN_DROPPED, discard everything through SYN_REPORT and release
            // the keys this fd had previously reported down.
            for (;;) {
                InputEvent event{};
                const ssize_t got = ::read(fd, &event, sizeof(event));
                if (got != static_cast<ssize_t>(sizeof(event))) {
                    break;  // EAGAIN (drained), EINTR or device gone
                }

                const bool currently_dropping =
                    impl_->sync_dropped_devices.count(fd) != 0;
                const EvdevSyncAction sync_action = EvdevSyncActionForEvent(
                    currently_dropping, event.type == kEvSyn, event.code);
                if (sync_action == EvdevSyncAction::BeginDrop) {
                    impl_->sync_dropped_devices.insert(fd);
                    lwf::Log::Warning("evdev hotkey: SYN_DROPPED on fd " +
                                      std::to_string(fd) +
                                      "; discarding events until SYN_REPORT");
                    continue;
                }
                if (sync_action == EvdevSyncAction::Discard) {
                    continue;
                }
                if (sync_action == EvdevSyncAction::EndDrop) {
                    release_device_keys(fd);
                    continue;
                }
                if (event.type != kEvKey) {
                    continue;
                }
                if (event.value != 0 && event.value != 1) {
                    continue;  // 2 = autorepeat
                }

                const std::uint32_t keysym = lwf::linuxkeys::EvdevCodeToKeysym(event.code);
                const std::uint32_t vk = lwf::linuxkeys::KeysymToCoreVk(keysym);
                if (vk == 0) {
                    continue;
                }

                RawKeyEvent raw;
                raw.vk = vk;
                raw.is_down = event.value == 1;
                raw.injected = false;
                raw.timestamp_ms = NowMs();

                TrackerResult result;
                bool feed_tracker = false;
                {
                    std::lock_guard<std::mutex> lock(impl_->state_mutex);
                    feed_tracker = raw.is_down
                                       ? impl_->key_state.KeyDown(fd, vk)
                                       : impl_->key_state.KeyUp(fd, vk);
                    if (feed_tracker && !impl_->learn_active) {
                        result = impl_->tracker.Feed(raw);
                    }
                }
                if (impl_->learn_active && feed_tracker) {
                    const EvdevLearnExit exit_action = impl_->learn_tracker.OnEvent(
                        raw.is_down, vk, raw.timestamp_ms, impl_->learn_deadline_ms);
                    if (exit_action == EvdevLearnExit::Capture) {
                        finish_learn_capture();
                    } else if (exit_action == EvdevLearnExit::Cancel) {
                        finish_learn_cancel(vk == 0x1B ? "cancelled by Escape" : "timed out");
                    }
                    continue;
                }
                if (feed_tracker) {
                    PushEvents(result.events);
                }
            }
        }

        if (impl_->learn_active) {
            const EvdevLearnExit tick_exit =
                impl_->learn_tracker.OnTick(NowMs(), impl_->learn_deadline_ms);
            if (tick_exit == EvdevLearnExit::Capture) {
                finish_learn_capture();
            } else if (tick_exit == EvdevLearnExit::Cancel) {
                finish_learn_cancel("timed out after 10 s");
            }
        }
        if (step.readable.empty()) {
            std::vector<EngineEvent> ticked;
            {
                std::lock_guard<std::mutex> lock(impl_->state_mutex);
                ticked = impl_->tracker.Tick(NowMs()).events;
            }
            PushEvents(ticked);
        }
        impl_->devices_open.store(!poller.IsEmpty());
    }
}

void LinuxHotkeyEvdev::PushEvents(const std::vector<EngineEvent>& events) {
    if (events.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    for (const EngineEvent& event : events) {
        impl_->events.push_back(event);
        if (impl_->events.size() > 64) {
            impl_->events.pop_front();
        }
    }
}
