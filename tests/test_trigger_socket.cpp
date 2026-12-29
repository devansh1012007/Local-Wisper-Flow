// Trigger socket tests (P2-7, FR-05 fallback 3): command parsing, the
// client<->server round-trip over a real Unix socket in a per-user temp
// runtime dir (LWF_HOME + XDG_RUNTIME_DIR scoped per test), and the 0600
// socket mode contract. Cross-user rejection (SO_PEERCRED) needs a second
// uid - that stays a manual VM row (T-matrix). The queue/buffer contracts
// (R15-1/R15-2/R29-3) use a raw line client so partial lines, bursts and
// idle connections can be driven deliberately.

#include "cli/TriggerSocket.h"
#include "os/LinuxHotkeyRules.h"
#include "os/LinuxLearnStatus.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

class ScopedRuntime {
public:
    ScopedRuntime() {
        dir_ = (std::filesystem::temp_directory_path() /
                ("lwf_trigger_" + std::to_string(::getpid()) + "_" +
                 std::to_string(++counter_)))
                   .string();
        std::filesystem::create_directories(dir_);
        old_xdg_ = std::getenv("XDG_RUNTIME_DIR");
        lwf_test::SetEnv("XDG_RUNTIME_DIR", dir_.c_str());
    }
    ~ScopedRuntime() {
        if (old_xdg_ == nullptr) {
            lwf_test::UnsetEnv("XDG_RUNTIME_DIR");
        } else {
            lwf_test::SetEnv("XDG_RUNTIME_DIR", old_xdg_);
        }
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    const std::string& dir() const { return dir_; }

private:
    static int counter_;
    std::string dir_;
    const char* old_xdg_ = nullptr;
};

int ScopedRuntime::counter_ = 0;

// Scoped environment override (same pattern as tests/test_singleinstance.cpp):
// the two-argument form sets the variable, the one-argument form unsets it;
// both restore the previous state in the destructor.
class EnvOverride {
public:
    EnvOverride(const std::string& name, const std::string& value) : name_(name) {
        SavePrevious();
        lwf_test::SetEnv(name_.c_str(), value.c_str());
    }
    explicit EnvOverride(const std::string& name) : name_(name) {
        SavePrevious();
        lwf_test::UnsetEnv(name_.c_str());
    }
    ~EnvOverride() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    EnvOverride(const EnvOverride&) = delete;
    EnvOverride& operator=(const EnvOverride&) = delete;

private:
    void SavePrevious() {
        const char* previous = std::getenv(name_.c_str());
        if (previous != nullptr) {
            previous_ = previous;
            had_previous_ = true;
        }
    }

    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// A raw line-based client for driving the server-side queue and buffer
// contracts: connect, send arbitrary bytes, deadline-bounded reads.
class RawClient {
public:
    explicit RawClient(const std::string& path) {
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        REQUIRE(path.size() < sizeof(addr.sun_path));
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        REQUIRE(fd_ >= 0);
        if (::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            // Close before the REQUIRE throws so a failing test leaks no fd.
            ::close(fd_);
            fd_ = -1;
            REQUIRE_MESSAGE(false, "connect to the trigger socket failed");
        }
        const int flags = ::fcntl(fd_, F_GETFL, 0);
        if (flags >= 0) {
            ::fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
        }
    }
    ~RawClient() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    RawClient(const RawClient&) = delete;
    RawClient& operator=(const RawClient&) = delete;

    bool Send(const std::string& bytes) {
        std::size_t sent = 0;
        while (sent < bytes.size()) {
            const ssize_t n = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    // Everything readable within the window ("" = the server said nothing
    // yet). Returns early once at least one complete line arrived.
    std::string ReadAll(int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        std::string out;
        for (;;) {
            char buffer[512];
            const ssize_t n = ::recv(fd_, buffer, sizeof(buffer), 0);
            if (n > 0) {
                out.append(buffer, static_cast<std::size_t>(n));
                continue;
            }
            if (n == 0) {
                closed_ = true;
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (out.find('\n') != std::string::npos) {
                    break;  // a complete reply line is in hand
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    break;
                }
                pollfd pfd{fd_, POLLIN, 0};
                ::poll(&pfd, 1, 20);
                continue;
            }
            break;  // real error: report what was read
        }
        return out;
    }

    bool Closed() const { return closed_; }

private:
    int fd_ = -1;
    bool closed_ = false;
};

int CountLines(const std::string& haystack, const std::string& needle) {
    int count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

}  // namespace

TEST_CASE("trigger command parsing") {
    using lwf::cli::trigger::Command;
    CHECK(lwf::cli::trigger::ParseCommand("toggle") == Command::Toggle);
    CHECK(lwf::cli::trigger::ParseCommand("cancel") == Command::Cancel);
    CHECK(lwf::cli::trigger::ParseCommand("paste-last") == Command::PasteLast);
    // Issue #53: the retry command recovers the last failed dictation.
    CHECK(lwf::cli::trigger::ParseCommand("retry") == Command::Retry);
    CHECK(lwf::cli::trigger::ParseCommand("retry\n") == Command::Retry);
    CHECK(lwf::cli::trigger::ParseCommand(" retry\r\n") == Command::Retry);
    CHECK(lwf::cli::trigger::ParseCommand("toggle\n") == Command::Toggle);
    CHECK(lwf::cli::trigger::ParseCommand(" toggle\r\n") == Command::Toggle);
    // Issue #81: learn-hotkey asks the daemon to start X11 learn mode (the
    // TUI cannot capture a chord itself - only the daemon owns the grab).
    CHECK(lwf::cli::trigger::ParseCommand("learn-hotkey") == Command::LearnHotkey);
    CHECK(lwf::cli::trigger::ParseCommand(" learn-hotkey\r\n") == Command::LearnHotkey);
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("learn_hotkey").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("LEARN-HOTKEY").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("learn-hotkey-v2").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("TOGGLE").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("paste_last").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("RETRY").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("retries").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("explode").has_value());

    CHECK(std::string(lwf::cli::trigger::CommandName(Command::Toggle)) == "toggle");
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::PasteLast)) == "paste-last");
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::Retry)) == "retry");
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::LearnHotkey)) == "learn-hotkey");
}

// Issue #81: the learn-hotkey refusal reasons the TUI shows. A daemon built
// before the command existed answers the generic "err: unknown command" -
// that must read as "daemon too old", not as a typo; every other refusal
// (not reachable, busy, timed out) is already user-facing and passes through.
TEST_CASE("a learn-hotkey refusal names an old daemon as the reason (#81)") {
    lwf::cli::trigger::ClientResult result;
    result.ok = true;
    result.response = "ok: learn-hotkey queued";
    CHECK(lwf::cli::trigger::LearnHotkeyRefusalReason(result).empty());

    result.ok = false;
    result.response = "err: unknown command";
    const std::string old = lwf::cli::trigger::LearnHotkeyRefusalReason(result);
    CHECK(old.find("too old") != std::string::npos);
    CHECK(old.find("learn-hotkey") != std::string::npos);

    result.response = "daemon not reachable (/run/user/1000/localwisperflow.sock): "
                      "No such file or directory - is the daemon running? "
                      "(local-wisper-flow --daemon)";
    CHECK(lwf::cli::trigger::LearnHotkeyRefusalReason(result) == result.response);

    result.response = "err: busy";
    CHECK(lwf::cli::trigger::LearnHotkeyRefusalReason(result) == "err: busy");

    result.response = "no reply from the daemon";
    CHECK(lwf::cli::trigger::LearnHotkeyRefusalReason(result) == "no reply from the daemon");
}

TEST_CASE("the socket lives in the runtime dir, never /tmp") {
    ScopedRuntime runtime;
    const std::string path = lwf::cli::trigger::SocketPath();
    CHECK(path.find(runtime.dir()) == 0);  // under the per-user runtime dir
}

// N-4 (2026-12-21 review): the trust contract SingleInstance applies to
// $XDG_RUNTIME_DIR (R12-2), factored pure so the wrong-owner branch is
// testable with a fabricated stat (a foreign-owned directory needs root to
// chown).
TEST_CASE("trigger RuntimeDirUsable pins the SingleInstance contract (N-4)") {
    const uid_t self = ::geteuid();
    struct stat st {};
    // A directory owned by the effective user is trusted.
    st.st_mode = S_IFDIR | 0700;
    st.st_uid = self;
    CHECK(lwf::cli::trigger::RuntimeDirUsable("/run/user/1000", st, self));
    // A regular file (fabricated stat mode) is not.
    st.st_mode = S_IFREG | 0600;
    CHECK_FALSE(lwf::cli::trigger::RuntimeDirUsable("/run/user/1000", st, self));
    // A foreign owner (the `sudo -E` case) is not.
    st.st_mode = S_IFDIR | 0700;
    st.st_uid = self + 1;
    CHECK_FALSE(lwf::cli::trigger::RuntimeDirUsable("/run/user/1000", st, self));
    // A relative path is never trusted, whatever the stat says.
    st.st_uid = self;
    CHECK_FALSE(lwf::cli::trigger::RuntimeDirUsable("relative/runtime", st, self));
    CHECK_FALSE(lwf::cli::trigger::RuntimeDirUsable("", st, self));
}

// N-4: $XDG_RUNTIME_DIR is a derive site - the socket path must not trust it
// blind. Anything that is not an absolute directory owned by the effective
// user is rejected and the documented data-dir fallback is used, exactly
// like an unset variable (R12-2's `sudo -E` scenario: a root run would
// otherwise place the 0600 socket in a directory the effective user does
// not own).
TEST_CASE("SocketPath validates $XDG_RUNTIME_DIR like SingleInstance (N-4)") {
    const std::filesystem::path base =
        std::filesystem::temp_directory_path() /
        ("lwf_trigger_n4_" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::create_directories(base / "home", ec);
    // A regular FILE at the env value (not a directory).
    {
        std::ofstream not_a_dir(base / "not-a-dir");
        not_a_dir << "x";
    }

    // The fallback is the data dir; LWF_HOME pins it (GetDataDir uses the
    // override verbatim, so it must exist - same setup as
    // tests/test_singleinstance.cpp).
    EnvOverride home_env("LWF_HOME", (base / "home").string());
    const std::string fallback = (base / "home").string() + "/localwisperflow.sock";

    // (a) env unset -> fallback.
    {
        EnvOverride unset_env("XDG_RUNTIME_DIR");
        CHECK(lwf::cli::trigger::SocketPath() == fallback);
    }
    // Empty counts as unset.
    {
        EnvOverride empty_env("XDG_RUNTIME_DIR", "");
        CHECK(lwf::cli::trigger::SocketPath() == fallback);
    }
    // A relative path is rejected (placement must not depend on cwd).
    {
        EnvOverride relative_env("XDG_RUNTIME_DIR", "lwf-relative-runtime");
        CHECK(lwf::cli::trigger::SocketPath() == fallback);
    }
    // A missing directory is rejected.
    {
        EnvOverride missing_env("XDG_RUNTIME_DIR", (base / "missing").string());
        CHECK(lwf::cli::trigger::SocketPath() == fallback);
    }
    // (b) a regular file is rejected -> fallback.
    {
        EnvOverride file_env("XDG_RUNTIME_DIR", (base / "not-a-dir").string());
        CHECK(lwf::cli::trigger::SocketPath() == fallback);
    }
    // (c) a valid directory owned by the current user is used - the positive
    // control for the rejections above.
    std::filesystem::create_directories(base / "run", ec);
    {
        EnvOverride valid_env("XDG_RUNTIME_DIR", (base / "run").string());
        CHECK(lwf::cli::trigger::SocketPath() ==
              (base / "run").string() + "/localwisperflow.sock");
    }

    std::filesystem::remove_all(base, ec);
}

TEST_CASE("server binds 0600 and serves a client round-trip") {
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    struct stat st{};
    REQUIRE(::stat(lwf::cli::trigger::SocketPath().c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0600);
    CHECK(S_ISSOCK(st.st_mode));

    // The daemon main loop polls the socket every 50 ms; the client's reply
    // deadline covers that cadence. Drive the same cadence here.
    // R22-2: seed with a non-Toggle sentinel so a never-written `out` fails
    // the check instead of passing vacuously.
    lwf::cli::trigger::Command received = lwf::cli::trigger::Command::PasteLast;
    std::thread daemon_loop([&server, &received]() {
        for (int i = 0; i < 200; ++i) {
            if (server.PollCommand(received)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(lwf::cli::trigger::Command::Toggle, 3000);
    daemon_loop.join();

    CHECK(result.ok);
    CHECK(result.response.find("ok: toggle queued") != std::string::npos);
    CHECK(received == lwf::cli::trigger::Command::Toggle);

    server.Stop();
    CHECK_FALSE(std::filesystem::exists(lwf::cli::trigger::SocketPath()));
}

// Issue #53: the retry command is a first-class protocol citizen - a
// full client<->server round-trip (queue, honest "ok: retry queued" ack,
// one-command-per-poll drain), mirroring the toggle round-trip above. The
// engine side of the dispatched command is pinned in tests/test_retry.cpp.
TEST_CASE("a retry command round-trips through the socket (#53)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("retry\n"));

    Command received = Command::PasteLast;  // sentinel: never Retry
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        if (server.PollCommand(received)) {
            got = true;
        }
    }
    REQUIRE(got);
    CHECK(received == Command::Retry);
    CHECK(client.ReadAll(200).find("ok: retry queued") != std::string::npos);

    server.Stop();
}

// Issue #81: learn-hotkey is a first-class protocol citizen - the same
// queue / honest "ok: learn-hotkey queued" ack / one-command-per-poll drain
// contract as toggle and retry, and the real client sends exactly the line
// the server parses (CommandName and ParseCommand agree on the wire token).
TEST_CASE("a learn-hotkey command round-trips through the socket (#81)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send(std::string(lwf::cli::trigger::CommandName(Command::LearnHotkey)) +
                        "\n"));

    Command received = Command::PasteLast;  // sentinel: never LearnHotkey
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        if (server.PollCommand(received)) {
            got = true;
        }
    }
    REQUIRE(got);
    CHECK(received == Command::LearnHotkey);
    CHECK(client.ReadAll(200).find("ok: learn-hotkey queued") != std::string::npos);

    // The real client against the real server: the full send/ack exchange.
    // A daemon-side thread drives PollCommand at the daemon's cadence while
    // the client blocks on its reply (same shape as the toggle round-trip).
    Command sent = Command::PasteLast;  // sentinel: never LearnHotkey
    std::thread daemon_loop([&server, &sent]() {
        for (int i = 0; i < 200; ++i) {
            if (server.PollCommand(sent)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(Command::LearnHotkey, 3000);
    daemon_loop.join();

    CHECK(result.ok);
    CHECK(result.response.find("ok: learn-hotkey queued") != std::string::npos);
    CHECK(sent == Command::LearnHotkey);

    server.Stop();
}

// Issue #81: the wire format is a text line, so a client newer than the
// daemon (or the reverse) degrades gracefully - an unknown token is refused
// with "err: unknown command", nothing enters the queue, and the SAME
// connection keeps serving a valid command afterwards. This is exactly what
// an old daemon does with "learn-hotkey" and what this daemon does with a
// command from a future client.
TEST_CASE("an unknown command from a newer client is refused cleanly (#81)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("learn-hotkey-v2\n"));

    Command received = Command::PasteLast;  // sentinel
    bool queued = false;
    for (int i = 0; i < 20; ++i) {
        if (server.PollCommand(received)) {
            queued = true;
        }
    }
    CHECK_FALSE(queued);
    CHECK(received == Command::PasteLast);  // an empty queue leaves `out` alone
    CHECK(client.ReadAll(200).find("err: unknown command") != std::string::npos);
    CHECK_FALSE(client.Closed());

    // The refused line does not poison the connection: the next valid line
    // on it is queued and acked normally.
    REQUIRE(client.Send("cancel\n"));
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        if (server.PollCommand(received)) {
            got = true;
        }
    }
    REQUIRE(got);
    CHECK(received == Command::Cancel);
    CHECK(client.ReadAll(200).find("ok: cancel queued") != std::string::npos);

    server.Stop();
}

TEST_CASE("client fails honestly when no daemon is listening") {
    ScopedRuntime runtime;
    // No server started: the connect must fail with a reachable message.
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(lwf::cli::trigger::Command::Cancel, 500);
    CHECK_FALSE(result.ok);
    CHECK(result.response.find("daemon not reachable") != std::string::npos);
}

TEST_CASE("server poll without a start is a safe no-op") {
    lwf::cli::trigger::Server server;
    lwf::cli::trigger::Command command = lwf::cli::trigger::Command::PasteLast;
    CHECK_FALSE(server.PollCommand(command));
    // A false return must not touch `out` either.
    CHECK(command == lwf::cli::trigger::Command::PasteLast);
}

TEST_CASE("a burst of commands is queued, in order, and every one acked (R15-1)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient a(lwf::cli::trigger::SocketPath());
    RawClient b(lwf::cli::trigger::SocketPath());
    REQUIRE(a.Send("toggle\n"));
    REQUIRE(b.Send("cancel\n"));

    // One command is drained per PollCommand call; none may overwrite
    // another. Both clients were connected in order, so the drain order is
    // their send order.
    Command received = Command::PasteLast;
    bool got_first = false;
    bool got_second = false;
    for (int i = 0; i < 100 && !(got_first && got_second); ++i) {
        if (server.PollCommand(received)) {
            if (!got_first) {
                CHECK(received == Command::Toggle);
                got_first = true;
            } else {
                CHECK(received == Command::Cancel);
                got_second = true;
            }
        }
    }
    CHECK(got_first);
    CHECK(got_second);

    // Both clients saw an honest "ok: queued" ack for their own command -
    // no ack was sent for a command that was dropped.
    CHECK(a.ReadAll(200).find("ok: toggle queued") != std::string::npos);
    CHECK(b.ReadAll(200).find("ok: cancel queued") != std::string::npos);
}

TEST_CASE("two commands on one connection are both queued and acked (R15-1)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient a(lwf::cli::trigger::SocketPath());
    REQUIRE(a.Send("toggle\ncancel\n"));

    Command received = Command::PasteLast;
    bool got_first = false;
    bool got_second = false;
    for (int i = 0; i < 100 && !(got_first && got_second); ++i) {
        if (server.PollCommand(received)) {
            if (!got_first) {
                CHECK(received == Command::Toggle);
                got_first = true;
            } else {
                CHECK(received == Command::Cancel);
                got_second = true;
            }
        }
    }
    CHECK(got_first);
    CHECK(got_second);

    const std::string replies = a.ReadAll(200);
    CHECK(replies.find("ok: toggle queued") != std::string::npos);
    CHECK(replies.find("ok: cancel queued") != std::string::npos);
}

TEST_CASE("partial lines stay per-client and complete later (R15-2)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient a(lwf::cli::trigger::SocketPath());
    RawClient b(lwf::cli::trigger::SocketPath());
    REQUIRE(a.Send("tog"));          // partial line, no newline yet
    REQUIRE(b.Send("toggle\n"));     // a complete command from another client

    Command received = Command::PasteLast;
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        if (server.PollCommand(received)) {
            got = true;
        }
    }
    REQUIRE(got);
    CHECK(received == Command::Toggle);

    // b's parse was NOT contaminated by a's "tog" bytes, and b got its ack.
    CHECK(b.ReadAll(200).find("ok: toggle queued") != std::string::npos);
    CHECK(b.ReadAll(50).find("err:") == std::string::npos);
    // a is neither closed nor answered yet - its half line waits.
    CHECK(a.ReadAll(100).empty());
    CHECK_FALSE(a.Closed());

    // Completing a's line serves it on its own connection.
    REQUIRE(a.Send("gle\n"));
    got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        if (server.PollCommand(received)) {
            got = true;
        }
    }
    CHECK(got);
    CHECK(received == Command::Toggle);
    CHECK(a.ReadAll(200).find("ok: toggle queued") != std::string::npos);
}

TEST_CASE("a client that closes without a newline still gets served") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    {
        RawClient a(lwf::cli::trigger::SocketPath());
        REQUIRE(a.Send("toggle"));  // no trailing newline, then close
    }
    Command received = Command::PasteLast;
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        if (server.PollCommand(received)) {
            got = true;
        }
    }
    CHECK(got);
    CHECK(received == Command::Toggle);
}

TEST_CASE("a full queue answers busy instead of a false ack (R15-1)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    RawClient a(lwf::cli::trigger::SocketPath());
    // 20 commands in one burst; the server queue holds 16.
    std::string burst;
    for (int i = 0; i < 20; ++i) {
        burst += "toggle\n";
    }
    REQUIRE(a.Send(burst));

    Command received = Command::PasteLast;
    int drained = 0;
    for (int i = 0; i < 40; ++i) {
        if (server.PollCommand(received)) {
            CHECK(received == Command::Toggle);
            ++drained;
        }
    }
    CHECK(drained == 16);

    // Every line got an answer - exactly 16 acks and 4 honest busy refusals.
    const std::string replies = a.ReadAll(300);
    CHECK(CountLines(replies, "ok: toggle queued\n") == 16);
    CHECK(CountLines(replies, "err: busy\n") == 4);
}

TEST_CASE("concurrent clients are capped and idle ones reaped (R29-3)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    const std::string path = lwf::cli::trigger::SocketPath();

    // Eight connected clients is the cap: each is accepted before the next
    // one connects (the daemon's poll cadence does exactly this).
    std::vector<std::unique_ptr<RawClient>> clients;
    for (int i = 0; i < 8; ++i) {
        clients.push_back(std::make_unique<RawClient>(path));
        Command command = Command::PasteLast;
        server.PollCommand(command);
    }

    // The ninth connection is honestly refused, not silently held.
    {
        RawClient ninth(path);
        Command command = Command::PasteLast;
        server.PollCommand(command);
        const std::string reply = ninth.ReadAll(200);
        CHECK(reply.find("err: busy") != std::string::npos);
        CHECK(ninth.Closed());
    }

    // An idle connection is closed after the ~2 s idle timeout.
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));
    Command command = Command::PasteLast;
    server.PollCommand(command);
    CHECK(clients[0]->ReadAll(100).empty());
    CHECK(clients[0]->Closed());
}

TEST_CASE("ping probe returns live backend status immediately without queueing (#88)") {
    using lwf::cli::trigger::Command;
    CHECK(lwf::cli::trigger::ParseCommand("ping") == Command::Ping);
    CHECK(lwf::cli::trigger::ParseCommand("ping\n") == Command::Ping);
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::Ping)) == "ping");

    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    server.SetStatusProvider([]() {
        return std::string("engine=ok hotkey=ok capture=ok\nvad=ok state=IDLE");
    });
    REQUIRE(server.Start());

    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("ping\n"));

    Command received = Command::PasteLast;
    // Ping must NOT be emitted from PollCommand's engine queue.
    CHECK_FALSE(server.PollCommand(received));
    CHECK(received == Command::PasteLast);

    const std::string reply = client.ReadAll(200);
    CHECK(reply.find("ok: pong engine=ok hotkey=ok capture=ok vad=ok state=IDLE\n") == 0);

    // Client helper path round-trips Ping via the same server poll loop.
    std::thread poll_thread([&server]() {
        Command cmd = Command::PasteLast;
        for (int i = 0; i < 100; ++i) {
            server.PollCommand(cmd);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    const lwf::cli::trigger::ClientResult ping_result =
        lwf::cli::trigger::Send(Command::Ping, 1000);
    poll_thread.join();
    CHECK(ping_result.ok);
    CHECK(ping_result.response.find("ok: pong engine=ok hotkey=ok capture=ok vad=ok state=IDLE") == 0);
    server.Stop();

    // Without a status provider, ping returns bare "ok: pong\n".
    lwf::cli::trigger::Server bare_server;
    REQUIRE(bare_server.Start());
    RawClient bare_client(lwf::cli::trigger::SocketPath());
    REQUIRE(bare_client.Send("ping\n"));
    CHECK_FALSE(bare_server.PollCommand(received));
    CHECK(bare_client.ReadAll(200) == "ok: pong\n");
    bare_server.Stop();
}

// Issue #85: `learn-hotkey <chord key>` names the setting the captured chord
// is saved under; the argument travels with the queued command.
TEST_CASE("a learn-hotkey command carries its chord key through the socket (#85)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    Command received = Command::PasteLast;
    std::string argument = "stale";
    std::thread daemon_loop([&server, &received, &argument]() {
        for (int i = 0; i < 300; ++i) {
            if (server.PollCommand(received, argument)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(Command::LearnHotkey, "hotkey_cancel", 3000);
    daemon_loop.join();

    CHECK(result.ok);
    CHECK(result.response.find("ok: learn-hotkey queued") != std::string::npos);
    CHECK(received == Command::LearnHotkey);
    CHECK(argument == "hotkey_cancel");

    // The bare command keeps #81's wire shape: no argument on the line.
    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("learn-hotkey\n"));
    Command bare = Command::PasteLast;
    std::string bare_argument = "stale";
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        got = server.PollCommand(bare, bare_argument);
    }
    REQUIRE(got);
    CHECK(bare == Command::LearnHotkey);
    CHECK(bare_argument.empty());
    CHECK(client.ReadAll(200).find("ok: learn-hotkey queued") != std::string::npos);
    server.Stop();
}

TEST_CASE("a command line is one verb plus an optional chord key for two verbs only (#85)") {
    using lwf::cli::trigger::Command;
    using lwf::cli::trigger::ParseCommandLine;
    using lwf::cli::trigger::Request;
    const auto ok = [](const std::optional<Request>& parsed, Command command, const char* arg) {
        REQUIRE(parsed.has_value());
        CHECK(parsed->command == command);
        CHECK(parsed->argument == arg);
    };
    ok(ParseCommandLine("learn-hotkey"), Command::LearnHotkey, "");
    ok(ParseCommandLine("  learn-hotkey\r\n"), Command::LearnHotkey, "");
    ok(ParseCommandLine("learn-hotkey hotkey_cancel\n"), Command::LearnHotkey, "hotkey_cancel");
    ok(ParseCommandLine("learn-hotkey\thotkey_command"), Command::LearnHotkey, "hotkey_command");
    ok(ParseCommandLine("test-hotkey"), Command::TestHotkey, "");
    ok(ParseCommandLine("test-hotkey hotkey_paste_last"), Command::TestHotkey,
       "hotkey_paste_last");
    // Argument-less verbs: with an argument they are unknown commands - the
    // same refusal an old daemon gives `learn-hotkey <key>`.
    CHECK(ParseCommandLine("toggle").has_value());
    CHECK_FALSE(ParseCommandLine("toggle hotkey_ptt").has_value());
    CHECK_FALSE(ParseCommandLine("cancel x").has_value());
    CHECK_FALSE(ParseCommandLine("retry x").has_value());
    CHECK_FALSE(ParseCommandLine("paste-last x").has_value());
    // #88's `ping` is an argument-less verb too: the Server answers the bare
    // line itself and a second token is outside the vocabulary.
    CHECK(ParseCommandLine("ping").has_value());
    CHECK_FALSE(ParseCommandLine("ping x").has_value());
    // A third token, no verb, an unknown verb, or an empty argument token.
    CHECK_FALSE(ParseCommandLine("learn-hotkey a b").has_value());
    CHECK_FALSE(ParseCommandLine("").has_value());
    CHECK_FALSE(ParseCommandLine("   \n").has_value());
    CHECK_FALSE(ParseCommandLine("learn x").has_value());
    CHECK_FALSE(ParseCommandLine("test-hotkey-").has_value());
    // The single-token parser is unchanged: it refuses an argumented line.
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("learn-hotkey hotkey_cancel").has_value());
    CHECK(lwf::cli::trigger::ParseCommand("test-hotkey").has_value());
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::TestHotkey)) == "test-hotkey");
}

// Issue #85: a resolver answers a command synchronously - the client's reply
// IS the answer, nothing is queued, and other commands are unaffected. This
// is the path of `test-hotkey`; the resolver here is driven by the real
// one-shot session (os/LinuxHotkeyRules.h) fed with fake events, which is
// exactly how the daemon's loop feeds it from the listener's event queue.
TEST_CASE("the resolver answers test-hotkey synchronously from the one-shot session (#85)") {
    using lwf::cli::trigger::Command;
    using lwf::linuxplatform::hotkey::AnswerChordTest;
    using lwf::linuxplatform::hotkey::ChordTestAnswer;
    using lwf::linuxplatform::hotkey::ChordTestSession;
    using lwf::linuxplatform::hotkey::CoverageOfGrabs;
    using lwf::linuxplatform::hotkey::ParseTestReply;
    using lwf::linuxplatform::hotkey::RoleForChordKey;
    using lwf::linuxplatform::hotkey::TestGrab;
    using lwf::linuxplatform::hotkey::TestReplyKind;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    ChordTestSession test;
    std::int64_t now = 1'000;
    // The daemon's resolver: AnswerHotkeyTest's pure core with a fake grab
    // state (every planned variant installed), fed the way the daemon's
    // event path feeds the session (fake events below).
    const auto complete = CoverageOfGrabs({{45, 0x04, "x", 0x4b}}, {{45, 0x04, "x", 0x4b}});
    std::vector<EngineEventType> engine_events;  // what would reach the engine
    server.SetResolver([&](Command command, const std::string& key) -> std::optional<std::string> {
        if (command != Command::TestHotkey) {
            return std::nullopt;
        }
        const std::optional<BindingRole> role = RoleForChordKey(key);
        if (!role.has_value()) {
            return std::string("err: unknown key");
        }
        return AnswerChordTest(test, *role, now, complete).reply;
    });

    // The resolver runs inside PollCommand (the daemon thread), so a daemon
    // loop must be polling while the client waits for its reply. The same
    // pass is the daemon's event path: a fake chord event of the armed
    // role is offered to the session before the "engine".
    std::atomic<bool> stop_loop{false};
    std::atomic<bool> press_toggle{false};
    std::thread daemon_poll([&server, &stop_loop, &test, &press_toggle, &engine_events, &now]() {
        Command drained = Command::Toggle;
        std::string drained_argument;
        while (!stop_loop.load()) {
            server.PollCommand(drained, drained_argument);
            if (press_toggle.exchange(false)) {
                if (!test.ConsumeEvent(EngineEventType::Toggle, now)) {
                    engine_events.push_back(EngineEventType::Toggle);  // starts hands-free
                }
            }
            test.Poll(now);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    // Arm: the reply is the grab state, not "queued".
    lwf::cli::trigger::ClientResult armed = lwf::cli::trigger::Send(
        Command::TestHotkey, "hotkey_ptt", 3000);
    CHECK(armed.ok);
    CHECK(ParseTestReply(armed.response)->grab == TestGrab::Grabbed);
    // An unknown key is an honest error, still not queued.
    const lwf::cli::trigger::ClientResult bad = lwf::cli::trigger::Send(
        Command::TestHotkey, "hotkey_bogus", 3000);
    CHECK_FALSE(bad.ok);
    CHECK(bad.response == "err: unknown key");
    // A later poll reports the running test.
    now += 1'500;
    const lwf::cli::trigger::ClientResult waiting = lwf::cli::trigger::Send(
        Command::TestHotkey, "hotkey_ptt", 3000);
    CHECK(waiting.ok);
    CHECK(ParseTestReply(waiting.response)->kind == TestReplyKind::Waiting);

    // Review round 1, major 4, over the wire: Esc in the TUI ended its wait
    // for the push-to-talk test; within the window Enter on Test under
    // hands-free must test hands-free - its chord is consumed and no
    // hands-free recording starts.
    const lwf::cli::trigger::ClientResult handsfree = lwf::cli::trigger::Send(
        Command::TestHotkey, "hotkey_handsfree", 3000);
    CHECK(handsfree.ok);
    CHECK(ParseTestReply(handsfree.response)->kind == TestReplyKind::Testing);
    CHECK(ParseTestReply(handsfree.response)->grab == TestGrab::Grabbed);
    CHECK(test.role() == BindingRole::HandsFreeToggle);
    press_toggle.store(true);
    for (int i = 0; i < 100 && test.Poll(now) == ChordTestSession::Status::Waiting; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(engine_events.empty());
    const lwf::cli::trigger::ClientResult fired = lwf::cli::trigger::Send(
        Command::TestHotkey, "hotkey_handsfree", 3000);
    CHECK(ParseTestReply(fired.response)->kind == TestReplyKind::Fired);
    stop_loop.store(true);
    daemon_poll.join();
    // Nothing the resolver answered ever entered the queue.
    Command queued = Command::Toggle;
    std::string queued_argument;
    CHECK_FALSE(server.PollCommand(queued, queued_argument));

    // Other commands still queue with their argument.
    std::thread daemon_loop([&server, &queued, &queued_argument]() {
        for (int i = 0; i < 300; ++i) {
            if (server.PollCommand(queued, queued_argument)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    const lwf::cli::trigger::ClientResult learn = lwf::cli::trigger::Send(
        Command::LearnHotkey, "hotkey_command", 3000);
    daemon_loop.join();
    CHECK(learn.ok);
    CHECK(learn.response.find("ok: learn-hotkey queued") != std::string::npos);
    CHECK(queued == Command::LearnHotkey);
    CHECK(queued_argument == "hotkey_command");
    server.Stop();
}

// Review round 1, major 1: the daemon saves a captured chord under the key
// the client names, so `learn-hotkey <key>` for a key outside the chord
// settings is refused at the daemon gate - published as `ignored` through
// the real learn.status writer, with nothing written to the store. The gate
// itself is LearnKeyRefusal (pinned in test_linux_hotkey_rules.cpp); this
// pins the wire path around it: the argument arrives verbatim, the daemon
// loop answers through the status file, and the config key stays untouched.
TEST_CASE("learn-hotkey for a key that is not a chord is ignored and writes nothing (#85)") {
    using lwf::cli::trigger::Command;
    using lwf::linuxplatform::LearnOutcome;
    ScopedRuntime runtime;
    const std::string config_path = runtime.dir() + "/config.json";
    const std::string status_path = runtime.dir() + "/learn.status";
    SettingsStore store(config_path.c_str());
    store.SetString("hotkey_ptt", "Ctrl+F13");
    REQUIRE(store.Save());
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    // The daemon loop: the queued command's argument goes through the same
    // gate RequestHotkeyLearn applies; a refusal is published through the
    // real status writer and no session starts.
    std::thread daemon_loop([&server, &status_path] {
        for (int i = 0; i < 300; ++i) {
            Command command = Command::Toggle;
            std::string argument;
            if (!server.PollCommand(command, argument)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            REQUIRE(command == Command::LearnHotkey);
            REQUIRE(argument == "hotkey_keysym");
            const std::optional<std::string> refusal =
                lwf::linuxplatform::hotkey::LearnKeyRefusal(argument);
            REQUIRE(refusal.has_value());
            CHECK(lwf::linuxplatform::WriteLearnStatus(
                status_path, {lwf::linuxplatform::SteadyNowMs(), LearnOutcome::Ignored, *refusal}));
            return;
        }
        FAIL("the daemon loop never drained the learn-hotkey command");
    });
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(Command::LearnHotkey, "hotkey_keysym", 3000);
    daemon_loop.join();
    server.Stop();

    // The client saw the ordinary ack (the refusal arrives through the
    // status file, like every learn outcome) ...
    CHECK(result.ok);
    CHECK(result.response.find("ok: learn-hotkey queued") != std::string::npos);
    // ... and the status says ignored, with the fixed reason.
    const std::optional<lwf::linuxplatform::LearnStatus> status =
        lwf::linuxplatform::ReadLearnStatus(status_path);
    REQUIRE(status.has_value());
    CHECK(status->outcome == LearnOutcome::Ignored);
    CHECK(status->detail == "unknown chord key");
    // Nothing reached config.json: the chord keys are exactly what was saved
    // and the file holds no string value for the int key.
    std::ifstream file(config_path);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    CHECK(text.find("\"hotkey_ptt\": \"Ctrl+F13\"") != std::string::npos);
    CHECK(text.find("\"hotkey_keysym\": \"") == std::string::npos);
    CHECK(text.find("RightAlt") == std::string::npos);
}
