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

// The device-open step the worker also re-runs when every fd died and the
// poller rescans (P0-6: unplug must not kill the backend for good). P1-4:
// candidates come from the capability-filtered, naturally ordered, capped
// selection; every excluded device is logged with its reason (once per
// scan, because this runs once per scan).
std::vector<int> OpenEventDevices() {
    const EvdevDeviceSelection selection =
        SelectEvdevDevices(ListEventDevices(), EvdevDeviceIsKeyboard, kEvdevMaxDevices);
    for (const std::string& line : selection.excluded) {
        lwf::Log::Info("evdev hotkey: " + line);
    }
    std::vector<int> fds;
    for (const std::string& device : selection.accepted) {
        const int fd = ::open(device.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            fds.push_back(fd);
            lwf::Log::Info("evdev hotkey: listening on " + device);
        }
    }
    return fds;
}

}  // namespace

// P1-4 (audit H7, +UP-N6): pure device selection (see the header for the
// contract): natural ordering, injected capability probe, cap counted after
// filtering, one excluded-reason line per rejected candidate. Cap-reached
// devices are excluded without probing them.
EvdevDeviceSelection SelectEvdevDevices(std::vector<std::string> paths,
                                         const EvdevCapabilityProbe& is_keyboard,
                                         std::size_t max_devices) {
    EvdevDeviceSelection selection;
    std::sort(paths.begin(), paths.end(), NaturalLess);
    for (std::string& path : paths) {
        if (selection.accepted.size() >= max_devices) {
            selection.excluded.push_back(
                path + ": excluded: device cap reached (" +
                std::to_string(max_devices) + " keyboard devices already accepted)");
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
    }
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
// the injected scanner at most once per kEmptyRescanMs. All timing keeps
// the original 100 ms loop timeout.
EvdevDevicePoller::EvdevDevicePoller(std::vector<int> fds, ScanFn scan)
    : fds_(std::move(fds)), scan_(std::move(scan)) {}

EvdevDevicePoller::~EvdevDevicePoller() {
    for (const int fd : fds_) {
        ::close(fd);
    }
}

void EvdevDevicePoller::MaybeRescanWhenEmpty() {
    if (!fds_.empty() || !scan_) {
        return;
    }
    // A set that just emptied (last device died) waits a full second
    // before the first rescan so a flapping device cannot churn opens.
    if (NowMs() - last_rescan_ms_ < kEmptyRescanMs) {
        return;
    }
    last_rescan_ms_ = NowMs();
    std::vector<int> reopened = scan_();
    if (reopened.empty()) {
        return;
    }
    fds_ = std::move(reopened);
    lwf::Log::Info("evdev hotkey: re-opened " + std::to_string(fds_.size()) +
                   " device(s) after rescan");
}

EvdevDevicePoller::StepResult EvdevDevicePoller::StepOnce() {
    StepResult result;
    if (fds_.empty()) {
        MaybeRescanWhenEmpty();
        if (fds_.empty()) {
            // poll with no fds still sleeps the timeout, so the idle loop
            // keeps the original 100 ms cadence without spinning.
            ::poll(nullptr, 0, kPollTimeoutMs);
            result.empty = true;
            return result;
        }
    }

    std::vector<struct pollfd> poll_fds;
    poll_fds.reserve(fds_.size());
    for (const int fd : fds_) {
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        poll_fds.push_back(pfd);
    }
    const int ready = ::poll(poll_fds.data(), static_cast<nfds_t>(poll_fds.size()),
                              kPollTimeoutMs);
    if (ready <= 0) {
        result.empty = fds_.empty();
        return result;  // timeout or EINTR
    }

    std::vector<int> alive;
    alive.reserve(fds_.size());
    for (struct pollfd& pfd : poll_fds) {
        if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            // P0-6 (audit H8): the device is gone (unplug, fd revoked).
            // Log, close and drop it; re-polling a dead fd returned
            // instantly forever and burned 100% CPU.
            lwf::Log::Warning("evdev hotkey: device fd " + std::to_string(pfd.fd) +
                              " failed (POLLERR/POLLHUP/POLLNVAL); closing and "
                              "dropping it");
            ::close(pfd.fd);
            result.dropped_dead = true;
            continue;
        }
        alive.push_back(pfd.fd);
        if ((pfd.revents & POLLIN) != 0) {
            result.readable.push_back(pfd.fd);
        }
    }
    fds_ = std::move(alive);
    if (fds_.empty()) {
        // Start the rescan countdown from the moment the set emptied.
        last_rescan_ms_ = NowMs();
    }
    result.empty = fds_.empty();
    return result;
}

struct LinuxHotkeyEvdev::Impl {
    std::mutex state_mutex;  // guards bindings_, tracker_, pressed_
    std::vector<Binding> bindings;
    HotkeyTracker tracker;
    std::set<std::uint32_t> pressed;  // worker-side mirror of down keys

    std::mutex queue_mutex;
    std::deque<EngineEvent> events;

    std::atomic<bool> stop{false};
    std::atomic<bool> worker_running{false};
    std::atomic<bool> devices_open{false};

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
    std::vector<int> fds = OpenEventDevices();
    if (fds.empty()) {
        throw std::runtime_error(
            "no readable /dev/input/event* devices (Wayland hotkey needs the "
            "`input` group: sudo usermod -aG input $USER, then re-login)");
    }
    impl_->devices_open.store(true);
    impl_->stop.store(false);
    impl_->worker_running.store(true);
    impl_->worker = std::thread([this, fds = std::move(fds)]() mutable {
        RunLoop(std::move(fds));
    });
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

void LinuxHotkeyEvdev::RunLoop(std::vector<int> fds) {
    // The poller owns the fds for the lifetime of the loop: it closes dead
    // ones (P0-6) and closes the survivors when the loop exits (Stop joins
    // this thread first, so nothing else touches the set).
    EvdevDevicePoller poller(std::move(fds), [] { return OpenEventDevices(); });

    while (!impl_->stop.load()) {
        const EvdevDevicePoller::StepResult step = poller.StepOnce();
        for (const int fd : step.readable) {
            // Drain the device; sync events flush the batch.
            for (;;) {
                InputEvent event{};
                const ssize_t got = ::read(fd, &event, sizeof(event));
                if (got != static_cast<ssize_t>(sizeof(event))) {
                    break;  // EAGAIN (drained), EINTR or device gone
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
                {
                    std::lock_guard<std::mutex> lock(impl_->state_mutex);
                    if (raw.is_down) {
                        impl_->pressed.insert(vk);
                    } else {
                        impl_->pressed.erase(vk);
                    }
                    result = impl_->tracker.Feed(raw);
                }
                PushEvents(result.events);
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
