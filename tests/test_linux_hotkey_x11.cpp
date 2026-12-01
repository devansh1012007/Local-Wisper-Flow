#include "os/LinuxHotkeyListener.h"

#include <doctest/doctest.h>

#include <poll.h>

// P0-7 (audit H6, +UP-N3/N4): fd-set hygiene for the X connection. The
// listener's poll loop used to check only POLLIN, so POLLERR/POLLHUP on the
// X socket meant an instant-return poll forever (100% CPU) and a lost X
// server surfaced as Xlib's default exit(1) with nothing in lwf.log. The
// classification below is the pure decision: a dead connection must break
// the loop (logged), never spin, and the fatal path exits observably.

TEST_CASE("x connection poll bits match the POSIX poll constants") {
    // The header pins its own bits (portable header, no <poll.h> include);
    // this Linux-gated test asserts the pin matches the real constants the
    // listener feeds in from poll(2), and the .cpp static_asserts it too.
    CHECK(kXPollReadable == POLLIN);
    CHECK(kXPollError == POLLERR);
    CHECK(kXPollHangup == POLLHUP);
    CHECK(kXPollInvalid == POLLNVAL);
}

TEST_CASE("x connection poll classification: idle, ready, dead") {
    CHECK(ClassifyXConnectionPoll(0) == XConnectionPollStatus::Idle);
    CHECK(ClassifyXConnectionPoll(POLLIN) == XConnectionPollStatus::EventsReady);
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLOUT) == XConnectionPollStatus::EventsReady);
    CHECK(ClassifyXConnectionPoll(POLLOUT) == XConnectionPollStatus::Idle);
    CHECK(ClassifyXConnectionPoll(POLLERR) == XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLHUP) == XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLNVAL) == XConnectionPollStatus::ConnectionLost);
}

TEST_CASE("x connection poll classification: dead wins over readable") {
    // POLLIN|POLLHUP (final bytes then hangup) still means the connection
    // is gone: classify it as lost so the loop never sits on a dead fd.
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLHUP) ==
          XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLERR) ==
          XConnectionPollStatus::ConnectionLost);
    CHECK(ClassifyXConnectionPoll(POLLIN | POLLNVAL) ==
          XConnectionPollStatus::ConnectionLost);
}

TEST_CASE("x io error exit code is distinctive and nonzero") {
    // Observability contract: 0 = clean shutdown, 1/2 = main's own
    // failures, 127 = child spawn failure, 128+n = fatal signals
    // (CrashHandler). The X I/O error exit must collide with none of them
    // so a supervisor (systemd Restart=on-failure) restarts X-death
    // observably and distinctly.
    CHECK(kXIoErrorExitCode != 0);
    CHECK(kXIoErrorExitCode != 1);
    CHECK(kXIoErrorExitCode != 2);
    CHECK(kXIoErrorExitCode != 127);
    CHECK((kXIoErrorExitCode < 128 || kXIoErrorExitCode > 192));
}
