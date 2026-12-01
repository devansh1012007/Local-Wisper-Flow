#include "os/LinuxHotkeyEvdev.h"

#include "core/Log.h"
#include "os/LinuxKeysym.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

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

constexpr int kMaxDevices = 8;          // keyboards rarely exceed a handful
constexpr int kPollTimeoutMs = 100;

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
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
    std::sort(devices.begin(), devices.end());
    return devices;
}

// The device-open step the worker also re-runs when every fd died and the
// poller rescans (P0-6: unplug must not kill the backend for good).
std::vector<int> OpenEventDevices() {
    std::vector<int> fds;
    for (const std::string& device : ListEventDevices()) {
        if (fds.size() >= static_cast<std::size_t>(kMaxDevices)) {
            break;
        }
        const int fd = ::open(device.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            fds.push_back(fd);
            lwf::Log::Info("evdev hotkey: listening on " + device);
        }
    }
    return fds;
}

}  // namespace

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
    for (const std::string& device : ListEventDevices()) {
        if (::access(device.c_str(), R_OK) == 0) {
            return true;
        }
    }
    return false;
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
