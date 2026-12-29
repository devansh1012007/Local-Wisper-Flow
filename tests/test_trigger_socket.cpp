// Trigger socket tests (P2-7, FR-05 fallback 3): command parsing, the
// client<->server round-trip over a real Unix socket in a per-user temp
// runtime dir (LWF_HOME + XDG_RUNTIME_DIR scoped per test), and the 0600
// socket mode contract. Cross-user rejection (SO_PEERCRED) needs a second
// uid - that stays a manual VM row (T-matrix). The queue/buffer contracts
// (R15-1/R15-2/R29-3) use a raw line client so partial lines, bursts and
// idle connections can be driven deliberately.

#include "cli/DaemonStatus.h"
#include "cli/E2eDictation.h"
#include "cli/TriggerSocket.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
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
    // Issue #88: the status query is a first-class token (lowercase, exact).
    CHECK(lwf::cli::trigger::ParseCommand("status") == Command::Status);
    CHECK(lwf::cli::trigger::ParseCommand(" status\r\n") == Command::Status);
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("Status").has_value());
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::Status)) == "status");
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

// Issue #88 (part 1): the status line is a fixed vocabulary on both sides -
// the daemon renders a DaemonStatus with FormatDaemonStatus and doctor
// reads it back with ParseDaemonStatus. Every vocabulary token must
// survive that round trip, and the rendered line must be one physical line
// of key=value pairs (no newline a client could mistake for a second reply).
TEST_CASE("daemon status line round-trips every vocabulary token (#88)") {
    using namespace lwf::cli::trigger;
    const std::vector<std::string_view> engines{status::kEngineReady, status::kEngineModelLoadFailed,
                                                status::kEngineUnavailable};
    const std::vector<std::string_view> vads{status::kVadActive, status::kVadOff,
                                             status::kVadUnavailable};
    const std::vector<std::string_view> captures{status::kCaptureOk, status::kCaptureUnavailable};
    const std::vector<std::string_view> hotkeys{status::kHotkeyX11, status::kHotkeyX11Ungrabbed,
                                                status::kHotkeyEvdev, status::kHotkeyNone};
    const std::vector<std::string_view> injections{
        status::kInjectionXtest, status::kInjectionClipboard, status::kInjectionWaylandManual,
        status::kInjectionNone};
    const std::vector<std::string_view> states{
        status::kStateIdle,         status::kStateArmed,    status::kStateCapturing,
        status::kStateTranscribing, status::kStatePostprocessing, status::kStateEmitting};
    const std::vector<std::string_view> dictations{status::kDictationEnabled,
                                                   status::kDictationPaused};
    std::size_t round_trips = 0;
    for (const auto engine : engines) {
        for (const auto vad : vads) {
            for (const auto capture : captures) {
                for (const auto hotkey : hotkeys) {
                    for (const auto injection : injections) {
                        for (const auto state : states) {
                            for (const auto dictation : dictations) {
                                const DaemonStatus built{engine, vad, capture, hotkey, injection,
                                                         state, dictation};
                                const std::string payload = FormatDaemonStatus(built);
                                CHECK(payload.find('\n') == std::string::npos);
                                CHECK(payload.find("  ") == std::string::npos);
                                CHECK(payload.front() != ' ');
                                CHECK(payload.back() != ' ');
                                const std::string reply = "ok: " + payload;
                                const auto parsed = ParseDaemonStatus(reply);
                                REQUIRE(parsed.has_value());
                                CHECK(parsed->engine == engine);
                                CHECK(parsed->vad == vad);
                                CHECK(parsed->capture == capture);
                                CHECK(parsed->hotkey == hotkey);
                                CHECK(parsed->injection == injection);
                                CHECK(parsed->state == state);
                                CHECK(parsed->dictation == dictation);
                                ++round_trips;
                            }
                        }
                    }
                }
            }
        }
    }
    // 3 * 3 * 2 * 4 * 4 * 6 * 2: proves the loops really covered the whole
    // vocabulary.
    CHECK(round_trips == 3456);
    // The wire shape doctor's tests and the docs quote.
    DaemonStatus sample{status::kEngineReady,  status::kVadActive,    status::kCaptureOk,
                        status::kHotkeyX11,    status::kInjectionXtest,
                        status::kStateIdle,    status::kDictationEnabled};
    CHECK(FormatDaemonStatus(sample) ==
          "engine=ready vad=active capture=ok hotkey=x11 injection=xtest state=idle "
          "dictation=enabled");
}

// Every field is required: a line that lacks any ONE of them is refused
// (doctor then reports "no usable status" rather than a half-filled view).
// This is also the guard that keeps detail::StatusField::All honest - a new
// field that is not added to All would let its absence through here.
TEST_CASE("daemon status parser refuses a line that lacks any one field (#88)") {
    using namespace lwf::cli::trigger;
    const std::vector<std::string> keys{
        std::string(kStatusKeyEngine),     std::string(kStatusKeyVad),
        std::string(kStatusKeyCapture),    std::string(kStatusKeyHotkey),
        std::string(kStatusKeyInjection),  std::string(kStatusKeyState),
        std::string(kStatusKeyDictation)};
    const std::vector<std::string> values{"ready", "active", "ok", "x11", "xtest", "idle",
                                          "enabled"};
    REQUIRE(keys.size() == values.size());
    std::string line = "ok: ";
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (i > 0) {
            line += ' ';
        }
        line += keys[i] + '=' + values[i];
    }
    REQUIRE(ParseDaemonStatus(line).has_value());
    for (std::size_t missing = 0; missing < keys.size(); ++missing) {
        std::string without = "ok: ";
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (i == missing) {
                continue;
            }
            if (without != "ok: ") {
                without += ' ';
            }
            without += keys[i] + '=' + values[i];
        }
        CHECK_FALSE(ParseDaemonStatus(without).has_value());
    }
}

// Anything that is not exactly "ok: " followed by seven in-vocabulary pairs
// is refused: an old daemon's "err:" reply, a client error string, free
// text, a path, a duplicate, a missing field, a value this doctor does not
// know. Doctor reports nullopt as "no status" rather than guessing.
TEST_CASE("daemon status parser refuses everything outside the vocabulary (#88)") {
    using lwf::cli::trigger::ParseDaemonStatus;
    const std::string good = "ok: engine=ready vad=active capture=ok hotkey=x11 injection=xtest "
                             "state=idle dictation=enabled";
    REQUIRE(ParseDaemonStatus(good).has_value());
    // Old daemon / client-side errors.
    CHECK_FALSE(ParseDaemonStatus("err: unknown command").has_value());
    CHECK_FALSE(ParseDaemonStatus("").has_value());
    CHECK_FALSE(ParseDaemonStatus("no reply from the daemon").has_value());
    CHECK_FALSE(ParseDaemonStatus("daemon not reachable (/run/user/1000/x.sock)").has_value());
    // Prefix shape.
    CHECK_FALSE(ParseDaemonStatus(good.substr(4)).has_value());   // payload without "ok: "
    CHECK_FALSE(ParseDaemonStatus("ok:" + good.substr(4)).has_value());  // "ok:" without the space
    CHECK_FALSE(ParseDaemonStatus("OK: engine=ready").has_value());
    CHECK_FALSE(ParseDaemonStatus(" ok: engine=ready").has_value());
    // Free text, paths and secrets can never pass as a value.
    CHECK_FALSE(ParseDaemonStatus("ok: engine=/home/me/models/x.bin").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine=hello world").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine=READY").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine=sk-123456").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: capture=/dev/snd/pcmC0D0c").has_value());
    // Malformed tokens.
    CHECK_FALSE(ParseDaemonStatus("ok: engine").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine= ").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: =ready").has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: " + good.substr(4) + " ").has_value());  // trailing space
    CHECK_FALSE(ParseDaemonStatus("ok: engine=ready  vad=active capture=ok hotkey=x11 "
                                  "injection=xtest state=idle dictation=enabled")
                    .has_value());  // double space
    // Duplicates and unknown values for a known key.
    CHECK_FALSE(ParseDaemonStatus("ok: engine=ready engine=ready vad=active capture=ok hotkey=x11 "
                                  "injection=xtest state=idle dictation=enabled")
                    .has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine=ready vad=active capture=ok capture=ok hotkey=x11 "
                                  "injection=xtest state=idle dictation=enabled")
                    .has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine=loading vad=active capture=ok hotkey=x11 "
                                  "injection=xtest state=idle dictation=enabled")
                    .has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: engine=ready vad=active capture=open hotkey=x11 "
                                  "injection=xtest state=idle dictation=enabled")
                    .has_value());
    // A missing field (the per-field sweep lives in its own test case).
    CHECK_FALSE(ParseDaemonStatus("ok: engine=ready vad=active capture=ok hotkey=x11 "
                                  "injection=xtest state=idle")
                    .has_value());
    CHECK_FALSE(ParseDaemonStatus("ok: ").has_value());
}

// Expand-and-contract: a newer daemon may add a key. An older doctor must
// still read the seven fields it knows instead of reporting "no status".
TEST_CASE("daemon status parser ignores keys a newer daemon adds (#88)") {
    using lwf::cli::trigger::ParseDaemonStatus;
    const auto parsed = ParseDaemonStatus(
        "ok: engine=ready vad=active capture=ok hotkey=evdev injection=wayland-manual state=idle "
        "dictation=paused model=base.en");
    REQUIRE(parsed.has_value());
    CHECK(parsed->engine == lwf::cli::trigger::status::kEngineReady);
    CHECK(parsed->hotkey == lwf::cli::trigger::status::kHotkeyEvdev);
    CHECK(parsed->dictation == lwf::cli::trigger::status::kDictationPaused);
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

// Issue #88 (part 1): `status` is answered from the provider on the polling
// thread and never enters the command queue - PollCommand must stay false
// for it, and a real command sent after it must still come through in
// order. The reply is the exact wire line doctor parses.
TEST_CASE("a status query is answered inline from the provider and never queued (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    // The provider stands in for the daemon's live objects; it must run on
    // the thread that polls (the daemon main thread), never the client's.
    std::thread::id provider_thread;
    int calls = 0;
    server.SetStatusProvider([&provider_thread, &calls]() {
        provider_thread = std::this_thread::get_id();
        ++calls;
        return lwf::cli::trigger::FormatDaemonStatus(
            {lwf::cli::trigger::status::kEngineReady, lwf::cli::trigger::status::kVadOff,
             lwf::cli::trigger::status::kCaptureUnavailable,
             lwf::cli::trigger::status::kHotkeyNone,
             lwf::cli::trigger::status::kInjectionWaylandManual,
             lwf::cli::trigger::status::kStateCapturing,
             lwf::cli::trigger::status::kDictationEnabled});
    });

    Command received = Command::PasteLast;  // sentinel: never Status, never Toggle
    int polled = 0;
    std::thread daemon_loop([&server, &received, &polled]() {
        for (int i = 0; i < 300; ++i) {
            if (server.PollCommand(received)) {
                ++polled;
                if (received == Command::Toggle) {
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    const lwf::cli::trigger::ClientResult status =
        lwf::cli::trigger::Send(Command::Status, 3000);
    const lwf::cli::trigger::ClientResult toggle =
        lwf::cli::trigger::Send(Command::Toggle, 3000);
    const std::thread::id loop_thread = daemon_loop.get_id();  // read before the join
    daemon_loop.join();

    REQUIRE(status.ok);
    CHECK(status.connected);
    CHECK(status.response ==
          "ok: engine=ready vad=off capture=unavailable hotkey=none injection=wayland-manual "
          "state=capturing dictation=enabled");
    const auto parsed = lwf::cli::trigger::ParseDaemonStatus(status.response);
    REQUIRE(parsed.has_value());
    CHECK(parsed->capture == lwf::cli::trigger::status::kCaptureUnavailable);
    CHECK(parsed->hotkey == lwf::cli::trigger::status::kHotkeyNone);
    CHECK(parsed->state == lwf::cli::trigger::status::kStateCapturing);

    CHECK(calls == 1);
    CHECK(provider_thread != std::this_thread::get_id());
    CHECK(provider_thread == loop_thread);
    // Only the toggle reached the engine side - the status never did.
    CHECK(polled == 1);
    CHECK(received == Command::Toggle);
    CHECK(toggle.ok);

    server.Stop();
}

// Every status line is built when it is asked for, so two queries see two
// different live states (a cached or start-up snapshot would fail this).
TEST_CASE("a status query reflects the live provider on every call (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    std::string state(lwf::cli::trigger::status::kStateIdle);
    server.SetStatusProvider([&state]() {
        return lwf::cli::trigger::FormatDaemonStatus(
            {lwf::cli::trigger::status::kEngineReady, lwf::cli::trigger::status::kVadActive,
             lwf::cli::trigger::status::kCaptureOk, lwf::cli::trigger::status::kHotkeyX11,
             lwf::cli::trigger::status::kInjectionXtest, state,
             lwf::cli::trigger::status::kDictationEnabled});
    });

    const auto ask = [&server]() {
        RawClient client(lwf::cli::trigger::SocketPath());
        REQUIRE(client.Send("status\n"));
        Command received = Command::Toggle;  // must never be overwritten
        for (int i = 0; i < 50; ++i) {
            CHECK_FALSE(server.PollCommand(received));
        }
        return client.ReadAll(200);
    };
    CHECK(ask().find("state=idle") != std::string::npos);
    state = std::string(lwf::cli::trigger::status::kStateTranscribing);
    CHECK(ask().find("state=transcribing") != std::string::npos);

    server.Stop();
}

// A server without a provider behaves exactly like a daemon that predates
// the command - the same "err: unknown command" reply - which is what
// doctor reads as "the running daemon is too old to probe". That also
// makes it the test double for an old daemon.
TEST_CASE("a daemon without a status provider answers like an old daemon (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("status\n"));

    Command received = Command::Toggle;  // sentinel: nothing may be queued
    for (int i = 0; i < 20; ++i) {
        CHECK_FALSE(server.PollCommand(received));
    }
    CHECK(client.ReadAll(200).find(lwf::cli::trigger::kErrUnknownCommand) != std::string::npos);

    server.Stop();
}

// Issue #88 (part 2b): the one-shot dictation's arm and poll are answered
// inline from their providers on the thread that polls (the daemon main
// thread) and never enter the command queue, exactly like `status`. The
// arm provider receives the clamped window, the poll provider's line is
// the reply verbatim, and a server without providers answers both shapes
// like a daemon that predates the command.
TEST_CASE("an e2e arm and poll round-trip through the real socket from inline providers and are never queued (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    std::thread::id arm_thread;
    int arm_calls = 0;
    int armed_seconds = 0;
    std::string poll_reply(lwf::cli::e2e::kOkPending);
    server.SetE2eProviders(
        [&arm_thread, &arm_calls, &armed_seconds](int seconds) {
            arm_thread = std::this_thread::get_id();
            ++arm_calls;
            armed_seconds = seconds;
            return std::string(lwf::cli::e2e::kOkArmed);
        },
        [&poll_reply]() { return poll_reply; });

    Command received = Command::Toggle;  // sentinel: no e2e line may be queued
    int queued = 0;
    std::thread daemon_loop([&server, &received, &queued]() {
        for (int i = 0; i < 300; ++i) {
            if (server.PollCommand(received)) {
                ++queued;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    // The client's arm line carries a clamped window to the provider.
    const lwf::cli::trigger::ClientResult arm =
        lwf::cli::trigger::SendLine(lwf::cli::e2e::FormatRequest({lwf::cli::e2e::Request::Kind::Arm, 99}),
                                    3000);
    poll_reply = lwf::cli::e2e::FormatOk(3, 1200);
    const lwf::cli::trigger::ClientResult poll = lwf::cli::trigger::SendLine("e2e", 3000);
    const std::thread::id loop_thread = daemon_loop.get_id();  // read before the join
    daemon_loop.join();

    REQUIRE(arm.ok);
    CHECK(arm.connected);
    CHECK(arm.response == lwf::cli::e2e::kOkArmed);
    CHECK(arm_calls == 1);
    CHECK(armed_seconds == 15);
    CHECK(arm_thread == loop_thread);
    REQUIRE(poll.ok);
    CHECK(poll.response == "ok: e2e words=3 ms=1200");
    // Neither line reached the engine side.
    CHECK(queued == 0);
    CHECK(received == Command::Toggle);

    // Raw lines take the same route, and a malformed arm is refused.
    RawClient raw(lwf::cli::trigger::SocketPath());
    REQUIRE(raw.Send("e2e 4\n"));
    for (int i = 0; i < 20; ++i) {
        CHECK_FALSE(server.PollCommand(received));
    }
    CHECK(raw.ReadAll(200) == "ok: e2e armed\n");
    CHECK(armed_seconds == 4);
    REQUIRE(raw.Send("e2e x\n"));
    for (int i = 0; i < 20; ++i) {
        CHECK_FALSE(server.PollCommand(received));
    }
    CHECK(raw.ReadAll(200).find(lwf::cli::trigger::kErrUnknownCommand) != std::string::npos);

    server.Stop();
}

// A daemon that predates the command knows neither the arm nor the poll.
TEST_CASE("a daemon without e2e providers answers both shapes like an old daemon (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("e2e 10\ne2e\n"));

    Command received = Command::Toggle;  // sentinel: nothing may be queued
    for (int i = 0; i < 20; ++i) {
        CHECK_FALSE(server.PollCommand(received));
    }
    CHECK(CountLines(client.ReadAll(200), lwf::cli::trigger::kErrUnknownCommand) == 2);

    server.Stop();
}

// Issue #88 (review round 3): paste-last and retry act on the engine's
// last-result holders, which hold a dry run's content until a real dictation
// replaces it. While the daemon's gate refuses them the server answers the
// fixed kErrNoRecentDictation at ack time and never queues them - a
// "queued" ack for a command the daemon loop would then drop would be a
// false ack. Every other command, and both commands once the gate opens,
// queue as before.
TEST_CASE("paste-last and retry are refused with a fixed reply while the last-result gate is closed (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());

    bool paste_last_refused = true;
    bool retry_refused = true;
    int gate_calls = 0;
    Command last_asked = Command::Toggle;  // sentinel: the gate sees no other command
    server.SetLastResultGate([&](Command command) {
        ++gate_calls;
        last_asked = command;
        return command == Command::Retry ? retry_refused : paste_last_refused;
    });

    RawClient client(lwf::cli::trigger::SocketPath());
    Command received = Command::Status;  // sentinel
    int queued = 0;

    // Gate closed: both are refused by name, nothing is queued, and the
    // reply is neither "err: busy" (the queue / client cap) nor a "ok:".
    REQUIRE(client.Send("paste-last\nretry\ntoggle\n"));
    for (int i = 0; i < 20; ++i) {
        if (server.PollCommand(received)) {
            ++queued;
        }
    }
    const std::string refused = client.ReadAll(300);
    CHECK(CountLines(refused, std::string(lwf::cli::trigger::kErrNoRecentDictation) + "\n") == 2);
    CHECK(refused.find("err: busy") == std::string::npos);
    CHECK(CountLines(refused, "ok: toggle queued\n") == 1);
    CHECK(queued == 1);
    CHECK(received == Command::Toggle);
    CHECK(gate_calls == 2);  // toggle never asks the gate

    // The gate is asked per command: a holder that is real again lets its
    // action through while the other stays refused.
    paste_last_refused = false;
    REQUIRE(client.Send("paste-last\nretry\n"));
    for (int i = 0; i < 20; ++i) {
        if (server.PollCommand(received)) {
            ++queued;
        }
    }
    const std::string half_open = client.ReadAll(300);
    CHECK(CountLines(half_open, "ok: paste-last queued\n") == 1);
    CHECK(CountLines(half_open, std::string(lwf::cli::trigger::kErrNoRecentDictation) + "\n") == 1);
    CHECK(queued == 2);
    CHECK(received == Command::PasteLast);
    CHECK(last_asked == Command::Retry);

    // Gate open: the ordinary ack.
    retry_refused = false;
    REQUIRE(client.Send("retry\n"));
    for (int i = 0; i < 20; ++i) {
        if (server.PollCommand(received)) {
            ++queued;
        }
    }
    CHECK(client.ReadAll(300) == "ok: retry queued\n");
    CHECK(queued == 3);
    CHECK(received == Command::Retry);

    // The reply is outside the e2e vocabulary: doctor never misreads it.
    CHECK(lwf::cli::e2e::ParseReply(lwf::cli::trigger::kErrNoRecentDictation).kind ==
          lwf::cli::e2e::Reply::Kind::Malformed);

    server.Stop();
}

// A daemon without the gate (one predating it) queues both commands as
// before - nothing changes for it.
TEST_CASE("a daemon without the last-result gate queues paste-last and retry as before (#88)") {
    using lwf::cli::trigger::Command;
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    RawClient client(lwf::cli::trigger::SocketPath());
    REQUIRE(client.Send("paste-last\nretry\n"));
    Command received = Command::Toggle;
    int queued = 0;
    for (int i = 0; i < 20; ++i) {
        if (server.PollCommand(received)) {
            ++queued;
        }
    }
    CHECK(queued == 2);
    CHECK(received == Command::Retry);
    CHECK(CountLines(client.ReadAll(300), " queued\n") == 2);

    server.Stop();
}

// The other "no status" path doctor must report: a daemon that accepts the
// connection but never polls (its main loop is stalled) leaves the client
// to hit its deadline. The reply is not an "err:" line, and the connection
// was established - both facts doctor needs to word the row.
TEST_CASE("a daemon that never polls leaves the status probe unanswered (#88)") {
    ScopedRuntime runtime;
    lwf::cli::trigger::Server server;
    REQUIRE(server.Start());
    // No PollCommand call anywhere: the daemon loop is "hung".
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(lwf::cli::trigger::Command::Status, 300);
    CHECK_FALSE(result.ok);
    CHECK(result.connected);
    CHECK(result.response == "no reply from the daemon");

    server.Stop();
}

// Issue #88: doctor distinguishes "nothing listening" (no daemon, or one
// under a different $XDG_RUNTIME_DIR) from "a daemon answered something
// that is not a status" through ClientResult::connected.
TEST_CASE("client fails honestly when no daemon is listening") {
    ScopedRuntime runtime;
    // No server started: the connect must fail with a reachable message.
    const lwf::cli::trigger::ClientResult result =
        lwf::cli::trigger::Send(lwf::cli::trigger::Command::Cancel, 500);
    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.connected);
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
