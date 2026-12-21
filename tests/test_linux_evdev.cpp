#include "os/LinuxHotkeyEvdev.h"

#include <doctest/doctest.h>

// P1-4: the .cpp pins the kernel EVIOCGBIT request number locally (the file
// pins all kernel ABI constants for review); include the real kernel header
// here only to prove the pin matches, so ABI drift fails this compile.
#include <linux/input.h>

static_assert(EVIOCGBIT(0, 4) == ((2u << 30) | (4u << 16) | (0x45u << 8) | 0x20u),
              "pinned EVIOCGBIT(0, len) formula drifted from linux/input.h");
static_assert(EVIOCGBIT(EV_KEY, 96) == ((2u << 30) | (96u << 16) | (0x45u << 8) | 0x21u),
              "pinned EVIOCGBIT(EV_KEY, len) formula drifted from linux/input.h");

#include <chrono>
#include <cstdio>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

using EvdevDevice = EvdevDevicePoller::Device;

// utime+stime of this process in clock ticks, read from /proc/self/stat
// (fields 14 and 15 after the parenthesized command name). Used to sample
// the CPU cost of the evdev poll step over a wall-clock window.
long ReadSelfCpuTicks() {
    std::FILE* file = std::fopen("/proc/self/stat", "r");
    if (file == nullptr) {
        return -1;
    }
    char line[1024];
    const char* got = std::fgets(line, sizeof(line), file);
    std::fclose(file);
    if (got == nullptr) {
        return -1;
    }
    const std::string text(line);
    const std::size_t close_paren = text.rfind(')');
    if (close_paren == std::string::npos) {
        return -1;
    }
    // After the command name: state, ppid, pgrp, session, tty, tpgid, flags,
    // minflt, cminflt, majflt, cmajflt, utime, stime (13th and 14th tokens).
    std::size_t pos = close_paren + 1;
    long values[13] = {0};
    for (long& value : values) {
        while (pos < text.size() && text[pos] == ' ') {
            ++pos;
        }
        value = std::strtol(text.c_str() + pos, nullptr, 10);
        while (pos < text.size() && text[pos] != ' ') {
            ++pos;
        }
    }
    return values[11] + values[12];
}

long ClockTicksPerSecond() {
    const long ticks = ::sysconf(_SC_CLK_TCK);
    return ticks > 0 ? ticks : 100;
}

}  // namespace

// P0-6 (audit H8): the evdev loop used to check only POLLIN, so a dead fd
// (keyboard unplugged) made poll() return instantly forever - a 100% CPU
// spin. The poll step is extracted behind EvdevDevicePoller with an
// injectable fd set and scanner, and these cases drive it with real pipes:
// closing the write end must drop the read end from the set (closed, not
// re-polled) and must not busy-loop.
TEST_CASE("evdev poll step drops a hung-up fd and does not spin") {
    int pipefds[2];
    REQUIRE(::pipe(pipefds) == 0);
    ::close(pipefds[1]);  // simulate an unplugged device: writer gone

    int scans = 0;
    std::vector<EvdevDevicePoller::Device> devices;
    devices.push_back(EvdevDevice{pipefds[0], ""});
    EvdevDevicePoller poller(
        std::move(devices), [&scans](const std::set<std::string>&) {
            ++scans;
            return std::vector<EvdevDevicePoller::Device>{};
        });

    // The first step must notice POLLHUP, close the fd and drop it.
    const EvdevDevicePoller::StepResult first = poller.StepOnce();
    CHECK(first.dropped_dead);
    CHECK(first.empty);

    // Sample the loop for 2s of wall time. A healthy loop sleeps ~100 ms
    // per step (about 20 steps) and burns almost no CPU; a busy loop on the
    // dead fd spins poll() millions of times and burns ~100% of the window.
    // Bounds (justification): iterations < 100 = 5x the healthy count; CPU
    // < 500 ms = 25% of the 2s window, 10x above a healthy sleep loop
    // (<50 ms) and 4x below a spin (~2000 ms).
    const long ticks_before = ReadSelfCpuTicks();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    int iterations = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        (void)poller.StepOnce();
        ++iterations;
    }
    const long ticks_after = ReadSelfCpuTicks();
    if (ticks_before >= 0 && ticks_after >= ticks_before) {
        const long cpu_ms =
            (ticks_after - ticks_before) * 1000 / ClockTicksPerSecond();
        CHECK(cpu_ms < 500);
    } else {
        CHECK(false);  // /proc/self/stat sampling failed
    }
    CHECK(iterations < 100);
    CHECK(poller.IsEmpty());
    // The empty set rescans at most once per second: ~2 scans in a 2s window
    // (the first scan may land right at the window start) plus slack.
    CHECK(scans <= 3);
}

TEST_CASE("evdev poll step drops an invalid fd") {
    int pipefds[2];
    REQUIRE(::pipe(pipefds) == 0);
    const int read_end = pipefds[0];
    ::close(pipefds[1]);
    ::close(read_end);  // the fd number is now invalid: poll says POLLNVAL
    EvdevDevicePoller poller({EvdevDevice{read_end, ""}},
                             [](const std::set<std::string>&) {
                                 return std::vector<EvdevDevicePoller::Device>{};
                             });
    const EvdevDevicePoller::StepResult result = poller.StepOnce();
    CHECK(result.dropped_dead);
    CHECK(result.empty);
}

TEST_CASE("evdev poll step rescans devices after the set emptied") {
    int pipefds[2];
    REQUIRE(::pipe(pipefds) == 0);

    // A poller whose set is empty picks the scanner's devices back up (the
    // scan runs on the first empty step and this step then polls the
    // refilled set), and a device with pending data surfaces as readable on
    // the next step.
    std::vector<EvdevDevicePoller::Device> replacement;
    replacement.push_back(EvdevDevice{pipefds[0], "/dev/input/event0"});
    EvdevDevicePoller poller(std::vector<EvdevDevicePoller::Device>{},
                             [&replacement](const std::set<std::string>&) {
                                 return replacement;
                             });

    const EvdevDevicePoller::StepResult refilled = poller.StepOnce();
    CHECK_FALSE(refilled.empty);  // the scan refilled the set within the step
    CHECK_FALSE(refilled.dropped_dead);
    CHECK(refilled.readable.empty());  // no data yet, only the rescan happened
    CHECK_FALSE(poller.IsEmpty());

    const char byte = 'x';
    REQUIRE(::write(pipefds[1], &byte, 1) == 1);

    const EvdevDevicePoller::StepResult readable = poller.StepOnce();
    REQUIRE(readable.readable.size() == 1);
    CHECK(readable.readable[0] == pipefds[0]);
    CHECK_FALSE(readable.dropped_dead);

    ::close(pipefds[1]);
}

// R10-3: the poller used to rescan only when the fd set was COMPLETELY
// empty, so a keyboard plugged in while other keyboards stayed open was
// invisible until every device died (and no udev monitor exists). The
// periodic rescan asks the scanner for devices whose paths are not open
// yet and adds them without closing the live ones - observable here with
// real pipes: the scanner is invoked while the set is non-empty, it is
// handed exactly the open paths (the dedupe contract), the hot-added fd
// joins the polled set, and the original device keeps working.
TEST_CASE("evdev poll step picks up a hot-added keyboard while another is open") {
    int keyboard_a[2];
    int keyboard_b[2];
    REQUIRE(::pipe(keyboard_a) == 0);
    REQUIRE(::pipe(keyboard_b) == 0);

    bool b_plugged = false;
    int scans = 0;
    std::vector<std::set<std::string>> open_paths_seen;

    auto scan = [&](const std::set<std::string>& open_paths) {
        ++scans;
        open_paths_seen.push_back(open_paths);
        std::vector<EvdevDevicePoller::Device> fresh;
        if (b_plugged && open_paths.count("/dev/input/event1") == 0) {
            fresh.push_back(EvdevDevice{keyboard_b[0], "/dev/input/event1"});
        }
        return fresh;
    };

    std::vector<EvdevDevicePoller::Device> initial;
    initial.push_back(EvdevDevice{keyboard_a[0], "/dev/input/event0"});
    // A short periodic interval so the test steps over it quickly; the
    // daemon keeps the kPeriodicRescanMs default (5 s).
    EvdevDevicePoller poller(std::move(initial), scan, 150);

    // Drive steps until the periodic rescan has run at least once with B
    // unplugged: it must fire while the set is NON-empty (the R10-3
    // regression was that it never did), and the scanner must be handed
    // exactly A's path as the open set. The bounds are generous: each step
    // sleeps ~100 ms, so 50 steps cover ~5 s against a 150 ms interval.
    int steps = 0;
    while (scans == 0) {
        REQUIRE(steps++ < 50);
        (void)poller.StepOnce();
    }
    REQUIRE(open_paths_seen.back() == std::set<std::string>{"/dev/input/event0"});
    CHECK_FALSE(poller.IsEmpty());

    // Hot-add B: the next periodic rescan must return it, and the poller
    // must add it to the polled set WITHOUT dropping A (never closed).
    b_plugged = true;
    const char byte = 'x';
    REQUIRE(::write(keyboard_b[1], &byte, 1) == 1);
    bool b_readable = false;
    steps = 0;
    while (!b_readable) {
        REQUIRE(steps++ < 50);
        const EvdevDevicePoller::StepResult step = poller.StepOnce();
        CHECK_FALSE(step.dropped_dead);
        for (const int fd : step.readable) {
            b_readable = b_readable || fd == keyboard_b[0];
        }
    }
    // Drain B's byte exactly like the daemon's read loop does: with the
    // byte still pending, poll() returns instantly, StepOnce stops
    // sleeping the 100 ms timeout and the TIME-based periodic rescan
    // below would starve inside a step-counted budget.
    char drained = 0;
    REQUIRE(::read(keyboard_b[0], &drained, 1) == 1);
    // The scan that picked B up saw only A open (B was new), and a later
    // scan must be told BOTH paths so B can never be opened twice (the
    // second open of an evdev node duplicates every key event).
    REQUIRE(open_paths_seen.back() == std::set<std::string>{"/dev/input/event0"});
    steps = 0;
    while (open_paths_seen.back().size() < 2) {
        REQUIRE(steps++ < 50);
        (void)poller.StepOnce();
    }
    CHECK(open_paths_seen.back() ==
          std::set<std::string>({"/dev/input/event0", "/dev/input/event1"}));

    // A survived the rescan: data on A still surfaces, and B is polled
    // exactly once (a dedupe miss would list its fd twice in one step).
    REQUIRE(::write(keyboard_a[1], &byte, 1) == 1);
    bool a_readable = false;
    steps = 0;
    while (!a_readable) {
        REQUIRE(steps++ < 50);
        const EvdevDevicePoller::StepResult step = poller.StepOnce();
        CHECK_FALSE(step.dropped_dead);
        for (const int fd : step.readable) {
            a_readable = a_readable || fd == keyboard_a[0];
        }
    }
    REQUIRE(::read(keyboard_a[0], &drained, 1) == 1);  // drain like above
    REQUIRE(::write(keyboard_b[1], &byte, 1) == 1);
    int b_read_count = 0;
    steps = 0;
    while (b_read_count == 0) {
        REQUIRE(steps++ < 50);
        const EvdevDevicePoller::StepResult step = poller.StepOnce();
        CHECK_FALSE(step.dropped_dead);
        for (const int fd : step.readable) {
            if (fd == keyboard_b[0]) {
                ++b_read_count;
            }
        }
    }
    CHECK(b_read_count == 1);

    ::close(keyboard_a[1]);
    ::close(keyboard_b[1]);
}

TEST_CASE("evdev poll step reports readable fds without dropping them") {
    int pipefds[2];
    REQUIRE(::pipe(pipefds) == 0);
    std::vector<EvdevDevicePoller::Device> devices;
    devices.push_back(EvdevDevice{pipefds[0], ""});
    EvdevDevicePoller poller(
        std::move(devices), [](const std::set<std::string>&) {
            return std::vector<EvdevDevicePoller::Device>{};
        });
    const char byte = 'x';
    REQUIRE(::write(pipefds[1], &byte, 1) == 1);
    const EvdevDevicePoller::StepResult result = poller.StepOnce();
    CHECK_FALSE(result.dropped_dead);
    REQUIRE(result.readable.size() == 1);
    CHECK_FALSE(result.empty);
    // The fd stays open and usable; the destructor closes it.
    ::close(pipefds[1]);
}

// P1-4 (audit H7, +UP-N6): the evdev backend used to open the first 8
// devices of a LEXICALLY sorted list ("event10" before "event2") with no
// capability probe at all, so mice/touchpads occupied the slots and real
// keyboards could be excluded. The selection below is pure with an injected
// capability probe: natural (numeric) device ordering, non-key devices
// filtered with a reason, and a documented cap on accepted devices.
namespace {

bool AlwaysKeyboard(const std::string&, std::string&) { return true; }

bool KeyboardOnlyForKeyboard(const std::string& path, std::string& exclude_reason) {
    if (path.find("mouse") != std::string::npos || path.find("touchpad") != std::string::npos) {
        exclude_reason = "EV_KEY has no KEY_* codes (buttons only)";
        return false;
    }
    return true;
}

}  // namespace

TEST_CASE("evdev selection orders devices naturally, not lexically") {
    // Lexical order puts event10 before event2 (and would cut event2 from
    // the cap when >= 9 devices exist); natural order is numeric.
    const EvdevDeviceSelection selection =
        SelectEvdevDevices({"/dev/input/event10", "/dev/input/event2", "/dev/input/event1",
                            "/dev/input/event0"},
                           AlwaysKeyboard, kEvdevMaxDevices);
    REQUIRE(selection.accepted.size() == 4);
    CHECK(selection.accepted[0] == "/dev/input/event0");
    CHECK(selection.accepted[1] == "/dev/input/event1");
    CHECK(selection.accepted[2] == "/dev/input/event2");
    CHECK(selection.accepted[3] == "/dev/input/event10");
    CHECK(selection.excluded.empty());
}

TEST_CASE("evdev selection filters non-key devices with an excluding reason") {
    const EvdevDeviceSelection selection = SelectEvdevDevices(
        {"/dev/input/event0-mouse", "/dev/input/event1", "/dev/input/event2-touchpad"},
        KeyboardOnlyForKeyboard, kEvdevMaxDevices);
    REQUIRE(selection.accepted.size() == 1);
    CHECK(selection.accepted[0] == "/dev/input/event1");
    // One log line per excluded device, naming the path and the reason.
    REQUIRE(selection.excluded.size() == 2);
    CHECK(selection.excluded[0].find("/dev/input/event0-mouse") != std::string::npos);
    CHECK(selection.excluded[0].find("KEY_*") != std::string::npos);
    CHECK(selection.excluded[1].find("/dev/input/event2-touchpad") != std::string::npos);
}

TEST_CASE("evdev selection caps accepted devices at the documented limit") {
    // The cap must cut in natural order and count only ACCEPTED devices
    // (non-key devices never consume cap slots).
    std::vector<std::string> paths;
    for (int i = 0; i < 20; ++i) {
        paths.push_back("/dev/input/event" + std::to_string(i));
    }
    const EvdevDeviceSelection selection =
        SelectEvdevDevices(paths, AlwaysKeyboard, kEvdevMaxDevices);
    CHECK(kEvdevMaxDevices == 16);  // documented constant (was 8)
    REQUIRE(selection.accepted.size() == 16);
    CHECK(selection.accepted.front() == "/dev/input/event0");
    CHECK(selection.accepted.back() == "/dev/input/event15");
    REQUIRE(selection.excluded.size() == 4);
    for (const std::string& line : selection.excluded) {
        CHECK(line.find("cap") != std::string::npos);
    }
    CHECK(selection.excluded.back().find("/dev/input/event19") != std::string::npos);
}

TEST_CASE("evdev selection cap does not count filtered-out devices") {
    std::vector<std::string> paths;
    for (int i = 0; i < 18; ++i) {
        paths.push_back("/dev/input/event" + std::to_string(i) + (i % 2 ? "" : "-mouse"));
    }
    const EvdevDeviceSelection selection =
        SelectEvdevDevices(paths, KeyboardOnlyForKeyboard, kEvdevMaxDevices);
    // 9 keyboards (odd numbers) all fit although 18 devices were listed.
    REQUIRE(selection.accepted.size() == 9);
    CHECK(selection.accepted[0] == "/dev/input/event1");
    CHECK(selection.excluded.size() == 9);
}

TEST_CASE("evdev KEY bitmap test accepts KEY_* and rejects button-only devices") {
    // KEY_* codes live below BTN_MISC (0x100 = byte 32): a keyboard sets
    // bits in bytes 0..15; a mouse/touchpad's EV_KEY bitmap holds only
    // BTN_* button codes (BTN_LEFT = 0x110 = byte 34).
    unsigned char keyboard_bits[96] = {};
    keyboard_bits[KEY_A >> 3] |= static_cast<unsigned char>(1u << (KEY_A & 7));
    CHECK(EvdevKeyBitsIndicateKeyboard(keyboard_bits, sizeof(keyboard_bits)));

    unsigned char mouse_bits[96] = {};
    const int btn_left = 0x110;  // BTN_LEFT (frozen ABI)
    mouse_bits[btn_left >> 3] |= static_cast<unsigned char>(1u << (btn_left & 7));
    CHECK_FALSE(EvdevKeyBitsIndicateKeyboard(mouse_bits, sizeof(mouse_bits)));

    unsigned char empty_bits[96] = {};
    CHECK_FALSE(EvdevKeyBitsIndicateKeyboard(empty_bits, sizeof(empty_bits)));
}
