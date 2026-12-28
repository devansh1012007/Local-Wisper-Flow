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
#include <map>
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
TEST_CASE("evdev unplug synthesizes PTT release so a new device can trigger again") {
    // 0x41 = the 'A' virtual key. A bare "A" is not a parseable binding
    // token (the grammar accepts named modifiers, f-keys and hex codes),
    // so the binding is expressed in its canonical hex form.
    const auto binding =
        HotkeyBinding::Parse("0x41", BindingRole::PushToTalk);
    REQUIRE(binding.has_value());

    HotkeyTracker tracker;
    tracker.SetBindings({*binding});
    EvdevKeyState key_state;
    RawKeyEvent raw;
    raw.vk = 0x41;
    raw.injected = false;
    raw.timestamp_ms = 1'000'000;

    CHECK(key_state.KeyDown(10, raw.vk));
    raw.is_down = true;
    TrackerResult pressed = tracker.Feed(raw);
    REQUIRE(pressed.events.size() == 1);
    CHECK(pressed.events.front().type == EngineEventType::PttPress);

    const auto released_keys = key_state.ReleaseDevice(10);
    REQUIRE(released_keys.size() == 1);
    raw.is_down = false;
    TrackerResult released = tracker.Feed(raw);
    REQUIRE(released.events.size() == 1);
    CHECK(released.events.front().type == EngineEventType::PttRelease);

    // The replacement keyboard can now press the same binding normally.
    // The timestamp must move past the double-tap window first: pressing the
    // same key again inside the window is a double-tap and the tracker
    // deliberately answers that with a Toggle event, not a fresh PttPress.
    CHECK(key_state.KeyDown(11, raw.vk));
    raw.timestamp_ms += 5'000;
    raw.is_down = true;
    TrackerResult replacement_press = tracker.Feed(raw);
    REQUIRE(replacement_press.events.size() == 1);
    CHECK(replacement_press.events.front().type == EngineEventType::PttPress);
}

TEST_CASE("evdev key state synthesizes releases for a removed device") {
    EvdevKeyState state;
    constexpr std::uint32_t kCtrl = 0x11;

    CHECK(state.KeyDown(10, kCtrl));
    CHECK(state.IsDown(kCtrl));
    const auto lost = state.ReleaseDevice(10);
    REQUIRE(lost.size() == 1);
    CHECK(lost.front() == kCtrl);
    CHECK_FALSE(state.IsDown(kCtrl));

    // If two devices report the same key, removing one does not release it
    // while the other still physically holds it.
    CHECK(state.KeyDown(10, kCtrl));
    CHECK_FALSE(state.KeyDown(11, kCtrl));
    CHECK(state.ReleaseDevice(10).empty());
    CHECK(state.IsDown(kCtrl));
    CHECK(state.KeyUp(11, kCtrl));
    CHECK_FALSE(state.IsDown(kCtrl));
    CHECK_FALSE(state.KeyUp(11, kCtrl));
}

TEST_CASE("evdev SYN_DROPPED discards until SYN_REPORT then releases tracked keys") {
    using Action = EvdevSyncAction;
    CHECK(EvdevSyncActionForEvent(false, false, kEvdevSynDroppedCode) == Action::Process);
    CHECK(EvdevSyncActionForEvent(false, true, kEvdevSynDroppedCode) == Action::BeginDrop);
    CHECK(EvdevSyncActionForEvent(true, false, 0x01) == Action::Discard);
    CHECK(EvdevSyncActionForEvent(true, true, 0x01) == Action::Discard);
    CHECK(EvdevSyncActionForEvent(true, true, kEvdevSynReportCode) == Action::EndDrop);
    CHECK(EvdevSyncActionForEvent(false, true, kEvdevSynReportCode) == Action::Process);
}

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
    REQUIRE(first.dropped_devices.size() == 1);
    CHECK(first.dropped_devices[0].fd == pipefds[0]);
    CHECK(first.dropped_devices[0].path.empty());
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
    REQUIRE(result.dropped_devices.size() == 1);
    CHECK(result.dropped_devices[0].fd == read_end);
    CHECK(result.empty);
}

// Issue #67 (2026-12-28): every fd closed as dead must be reported in
// StepResult::closed_dead so RunLoop can return its cumulative-budget
// slot - the replenishment that keeps replug cycles budget-neutral.
TEST_CASE("evdev poll step counts every closed dead fd for budget replenishment") {
    int dead_a[2];
    int dead_b[2];
    int live[2];
    REQUIRE(::pipe(dead_a) == 0);
    REQUIRE(::pipe(dead_b) == 0);
    REQUIRE(::pipe(live) == 0);
    ::close(dead_a[1]);  // writer gone -> POLLHUP on dead_a[0]
    ::close(dead_b[1]);
    // The live pipe stays fully open: its read end polls with no events and
    // survives the step (both descriptors kept by the poller, closed by the
    // destructor).

    std::vector<EvdevDevicePoller::Device> devices;
    devices.push_back(EvdevDevice{dead_a[0], "/dev/input/event-dead-a"});
    devices.push_back(EvdevDevice{dead_b[0], "/dev/input/event-dead-b"});
    devices.push_back(EvdevDevice{live[0], "/dev/input/event-live"});
    EvdevDevicePoller poller(
        std::move(devices),
        [](const std::set<std::string>&) {
            return std::vector<EvdevDevicePoller::Device>{};
        },
        0);  // periodic rescan disabled: this step is only about the drops
    const EvdevDevicePoller::StepResult step = poller.StepOnce();
    CHECK(step.dropped_dead);
    CHECK(step.closed_dead == 2);
    CHECK_FALSE(step.empty);  // the live pipe survived
}

TEST_CASE("evdev replenishment arithmetic returns closed slots and floors at zero") {
    // Pure pins for EvdevReplenishCumulativeOpens (Issue #67): a closed fd
    // returns its slot; the floor is 0.
    CHECK(EvdevReplenishCumulativeOpens(256, 1) == 255);
    CHECK(EvdevReplenishCumulativeOpens(255, 1) == 254);
    CHECK(EvdevReplenishCumulativeOpens(4, 3) == 1);
    // More closes than outstanding budget (a Stop/Start reset raced dying
    // devices): clamped, never wrapped.
    CHECK(EvdevReplenishCumulativeOpens(2, 5) == 0);
    CHECK(EvdevReplenishCumulativeOpens(0, 0) == 0);
    // The replug cycle is budget-neutral: 1 open then 1 close.
    std::size_t budget = 0;
    budget += 1;  // an accepted new device (its open then succeeded)
    budget = EvdevReplenishCumulativeOpens(budget, 1);  // the fd later dies
    CHECK(budget == 0);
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

// Issue #67: the optional selection bound represents LIVE descriptors,
// and a slot becomes available again as soon as the poller closes an fd.
TEST_CASE("evdev selection enforces live descriptor limit and accepts after a release") {
    int probes = 0;
    EvdevCapabilityProbe counting = [&probes](const std::string&, std::string&) {
        ++probes;
        return true;
    };
    constexpr std::size_t kLimit = 3;
    const std::vector<std::string> nodes = {
        "/dev/input/event0", "/dev/input/event1", "/dev/input/event2",
        "/dev/input/event3", "/dev/input/event4"};

    const EvdevDeviceSelection first =
        SelectEvdevDevices(nodes, counting, kEvdevMaxDevices, 0, kLimit);
    REQUIRE(first.accepted.size() == 3);
    CHECK(first.new_devices == 3);
    REQUIRE(first.excluded.size() == 2);
    CHECK(first.excluded[0].find("active device-open limit reached") != std::string::npos);
    CHECK(probes == 3);  // rejected nodes do not consume a capability probe

    // The three already-open paths remain selected at the limit, while
    // additional event nodes are excluded until one of those fds is closed.
    const std::set<std::string> open_paths = {
        "/dev/input/event0", "/dev/input/event1", "/dev/input/event2"};
    const EvdevDeviceSelection full =
        SelectEvdevDevices(nodes, counting, kEvdevMaxDevices, 3, kLimit, open_paths);
    REQUIRE(full.accepted.size() == 3);
    CHECK(full.new_devices == 0);

    // Once event1 is unplugged and its fd is closed, the live count falls to
    // two; event3 is eligible immediately on the next scan. The unplugged
    // node is gone from the scan list - a rescan only sees the devices that
    // still exist, so the candidates are event0, event2, event3, event4.
    const EvdevDeviceSelection reclaimed =
        SelectEvdevDevices({"/dev/input/event0", "/dev/input/event2",
                             "/dev/input/event3", "/dev/input/event4"},
                           counting, kEvdevMaxDevices, 2, kLimit,
                           {"/dev/input/event0", "/dev/input/event2"});
    REQUIRE(reclaimed.accepted.size() == 3);
    CHECK(reclaimed.accepted[2] == "/dev/input/event3");
    CHECK(reclaimed.new_devices == 1);
}

TEST_CASE("evdev replug cycles do not consume a lifetime open budget") {
    constexpr std::size_t kLimit = 4;
    std::size_t active_opens = 0;
    for (std::size_t cycle = 0; cycle < 100; ++cycle) {
        const std::string node = "/dev/input/event" + std::to_string(cycle);
        const EvdevDeviceSelection selection =
            SelectEvdevDevices({node}, AlwaysKeyboard, kEvdevMaxDevices,
                               active_opens, kLimit);
        REQUIRE(selection.accepted.size() == 1);
        REQUIRE(selection.excluded.empty());
        CHECK(selection.new_devices == 1);
        ++active_opens;  // successful open
        CHECK(active_opens <= kLimit);
        --active_opens;  // poller closes it on unplug
    }
    CHECK(active_opens == 0);
    CHECK(kEvdevMaxActiveDeviceOpens == kEvdevMaxDevices);
}

// The scanner harness shares the production active-open selection policy
// and the production reclaim rule; pipes stand in for /dev/input
// descriptors so unplug/drop/replug can be exercised on CI without access to
// a real input device.
struct ActiveScanHarness {
    std::size_t active_opens = 0;
    std::size_t max_active_opens = 0;
    std::set<std::string> plugged;
    std::map<std::string, int> read_end_for_path;
    std::map<std::string, int> write_end_for_path;
    std::vector<std::string> active_exclusions;
    std::vector<std::set<std::string>> open_paths_seen;

    std::vector<EvdevDevicePoller::Device> Scan(const std::set<std::string>& open_paths) {
        open_paths_seen.push_back(open_paths);
        const std::vector<std::string> paths(plugged.begin(), plugged.end());
        const EvdevDeviceSelection selection =
            SelectEvdevDevices(paths, AlwaysKeyboard, kEvdevMaxDevices,
                               active_opens, max_active_opens, open_paths);
        for (const std::string& line : selection.excluded) {
            if (line.find("active device-open limit") != std::string::npos) {
                active_exclusions.push_back(line);
            }
        }
        std::vector<EvdevDevicePoller::Device> devices;
        for (const std::string& path : selection.accepted) {
            if (open_paths.count(path) > 0) {
                continue;
            }
            int read_end = -1;
            const auto existing = read_end_for_path.find(path);
            if (existing != read_end_for_path.end()) {
                read_end = existing->second;
            } else {
                int pipefds[2];
                if (::pipe(pipefds) != 0) {
                    continue;
                }
                read_end_for_path[path] = pipefds[0];
                write_end_for_path[path] = pipefds[1];
                read_end = pipefds[0];
            }
            devices.push_back(EvdevDevice{read_end, path});
            ++active_opens;  // only a successful pipe/fd open consumes capacity
        }
        return devices;
    }

    void Unplug(const std::string& path) {
        plugged.erase(path);
        const auto write_end = write_end_for_path.find(path);
        REQUIRE(write_end != write_end_for_path.end());
        ::close(write_end->second);
        write_end_for_path.erase(write_end);
    }

    // Mirrors LinuxHotkeyEvdev::RunLoop after the issue #67 merge: the
    // worker returns slots by the StepResult::closed_dead count through
    // EvdevReplenishCumulativeOpens, while the per-device key release walks
    // dropped_devices - so the count and the list must agree on every step,
    // and a step can never return more slots than are outstanding.
    void Reclaim(const EvdevDevicePoller::StepResult& step) {
        REQUIRE(step.closed_dead == step.dropped_devices.size());
        REQUIRE(active_opens >= step.closed_dead);
        active_opens = EvdevReplenishCumulativeOpens(active_opens, step.closed_dead);
    }

    void CloseWriteEnds() {
        for (const auto& entry : write_end_for_path) {
            ::close(entry.second);
        }
        write_end_for_path.clear();
    }
};

TEST_CASE("evdev hotplug scan reclaims capacity after unplug and keeps surviving devices active") {
    ActiveScanHarness harness;
    harness.max_active_opens = 4;

    int initial[2];
    REQUIRE(::pipe(initial) == 0);
    harness.plugged.insert("/dev/input/event0");
    harness.read_end_for_path["/dev/input/event0"] = initial[0];
    harness.write_end_for_path["/dev/input/event0"] = initial[1];
    harness.active_opens = 1;

    std::vector<EvdevDevicePoller::Device> devices = {
        EvdevDevice{initial[0], "/dev/input/event0"}};
    EvdevDevicePoller poller(
        std::move(devices),
        [&harness](const std::set<std::string>& open_paths) {
            return harness.Scan(open_paths);
        },
        150);

    auto wait_for_seen_path = [&](const std::string& path) {
        int steps = 0;
        while (harness.open_paths_seen.empty() ||
               harness.open_paths_seen.back().count(path) == 0) {
            REQUIRE(steps++ < 50);
            const auto step = poller.StepOnce();
            CHECK_FALSE(step.dropped_dead);
            harness.Reclaim(step);
        }
    };
    auto drain_until_readable = [&](const std::string& path) {
        const char byte = 'x';
        REQUIRE(::write(harness.write_end_for_path[path], &byte, 1) == 1);
        bool readable = false;
        int steps = 0;
        while (!readable) {
            REQUIRE(steps++ < 50);
            const auto step = poller.StepOnce();
            harness.Reclaim(step);
            for (const int fd : step.readable) {
                readable = readable || fd == harness.read_end_for_path[path];
            }
        }
        char drained = 0;
        REQUIRE(::read(harness.read_end_for_path[path], &drained, 1) == 1);
    };

    // Three hot-added nodes fill the live-descriptor budget alongside event0.
    harness.plugged.insert("/dev/input/event1");
    harness.plugged.insert("/dev/input/event2");
    harness.plugged.insert("/dev/input/event3");
    wait_for_seen_path("/dev/input/event1");
    wait_for_seen_path("/dev/input/event2");
    wait_for_seen_path("/dev/input/event3");
    CHECK(harness.active_opens == 4);

    // A fifth node is rejected while all four descriptors remain open.
    harness.plugged.insert("/dev/input/event4");
    int steps = 0;
    while (harness.active_exclusions.empty()) {
        REQUIRE(steps++ < 50);
        const auto step = poller.StepOnce();
        harness.Reclaim(step);
    }
    CHECK(harness.active_exclusions.back().find("/dev/input/event4") !=
          std::string::npos);
    CHECK(harness.active_opens == 4);

    // Remove event1. The poller identifies and closes its fd; the harness
    // reclaims the slot exactly at that point, and a later rescan can open a
    // completely new event node without restarting the listener.
    harness.Unplug("/dev/input/event1");
    const auto unplugged = poller.StepOnce();
    REQUIRE(unplugged.dropped_devices.size() == 1);
    CHECK(unplugged.dropped_devices.front().path == "/dev/input/event1");
    harness.Reclaim(unplugged);
    CHECK(harness.active_opens == 3);
    harness.plugged.erase("/dev/input/event4");  // it was never opened
    harness.plugged.insert("/dev/input/event5");
    wait_for_seen_path("/dev/input/event5");
    CHECK(harness.active_opens == 4);

    // Every surviving keyboard still produces readable data after the replug.
    drain_until_readable("/dev/input/event0");
    drain_until_readable("/dev/input/event2");
    drain_until_readable("/dev/input/event3");
    drain_until_readable("/dev/input/event5");

    harness.CloseWriteEnds();
}
