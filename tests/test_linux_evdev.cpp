#include "os/LinuxHotkeyEvdev.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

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
    std::vector<int> fds;
    fds.push_back(pipefds[0]);
    EvdevDevicePoller poller(std::move(fds),
                             [&scans] { ++scans; return std::vector<int>{}; });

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
    EvdevDevicePoller poller({read_end}, [] { return std::vector<int>{}; });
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
    std::vector<int> replacement;
    replacement.push_back(pipefds[0]);
    EvdevDevicePoller poller(std::vector<int>{}, [&replacement] { return replacement; });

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

TEST_CASE("evdev poll step reports readable fds without dropping them") {
    int pipefds[2];
    REQUIRE(::pipe(pipefds) == 0);
    std::vector<int> fds;
    fds.push_back(pipefds[0]);
    EvdevDevicePoller poller(std::move(fds), [] { return std::vector<int>{}; });
    const char byte = 'x';
    REQUIRE(::write(pipefds[1], &byte, 1) == 1);
    const EvdevDevicePoller::StepResult result = poller.StepOnce();
    CHECK_FALSE(result.dropped_dead);
    REQUIRE(result.readable.size() == 1);
    CHECK_FALSE(result.empty);
    // The fd stays open and usable; the destructor closes it.
    ::close(pipefds[1]);
}
