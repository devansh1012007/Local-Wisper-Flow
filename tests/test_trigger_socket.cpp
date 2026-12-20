// Trigger socket tests (P2-7, FR-05 fallback 3): command parsing, the
// client<->server round-trip over a real Unix socket in a per-user temp
// runtime dir (LWF_HOME + XDG_RUNTIME_DIR scoped per test), and the 0600
// socket mode contract. Cross-user rejection (SO_PEERCRED) needs a second
// uid - that stays a manual VM row (T-matrix).

#include "cli/TriggerSocket.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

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

}  // namespace

TEST_CASE("trigger command parsing") {
    using lwf::cli::trigger::Command;
    CHECK(lwf::cli::trigger::ParseCommand("toggle") == Command::Toggle);
    CHECK(lwf::cli::trigger::ParseCommand("cancel") == Command::Cancel);
    CHECK(lwf::cli::trigger::ParseCommand("paste-last") == Command::PasteLast);
    CHECK(lwf::cli::trigger::ParseCommand("toggle\n") == Command::Toggle);
    CHECK(lwf::cli::trigger::ParseCommand(" toggle\r\n") == Command::Toggle);
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("TOGGLE").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("paste_last").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("explode").has_value());

    CHECK(std::string(lwf::cli::trigger::CommandName(Command::Toggle)) == "toggle");
    CHECK(std::string(lwf::cli::trigger::CommandName(Command::PasteLast)) == "paste-last");
}

TEST_CASE("the socket lives in the runtime dir, never /tmp") {
    ScopedRuntime runtime;
    const std::string path = lwf::cli::trigger::SocketPath();
    CHECK(path.find(runtime.dir()) == 0);  // under the per-user runtime dir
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
    lwf::cli::trigger::Command received{};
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
    lwf::cli::trigger::Command command;
    CHECK_FALSE(server.PollCommand(command));
}
