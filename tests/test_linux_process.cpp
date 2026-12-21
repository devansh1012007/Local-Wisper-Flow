#include <doctest/doctest.h>

#include "os/LinuxProcess.h"

#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

using lwf::process::Command;
using lwf::process::RunResult;

namespace {

RunResult RunSh(const std::string& script, int timeout_ms = 5000) {
    Command command;
    command.executable = "sh";
    command.args = {"-c", script};
    return lwf::process::Run(command, "", timeout_ms);
}

// No-op SIGHUP handler; installed WITHOUT SA_RESTART so blocking calls
// (waitpid) return EINTR instead of restarting transparently.
void NoopSignalHandler(int) {}

}  // namespace

TEST_CASE("run captures merged stdout and exit code") {
    const RunResult result = RunSh("echo out; echo err 1>&2; exit 3");
    REQUIRE(result.launched);
    CHECK_FALSE(result.timed_out);
    CHECK(result.exit_code == 3);
    CHECK(result.output.find("out") != std::string::npos);
    CHECK(result.output.find("err") != std::string::npos);
}

TEST_CASE("run feeds stdin to the child") {
    Command command;
    command.executable = "cat";
    const RunResult result = lwf::process::Run(command, "hello stdin", 5000);
    REQUIRE(result.launched);
    CHECK(result.exit_code == 0);
    CHECK(result.output == "hello stdin");
}

TEST_CASE("run kills a stuck child on timeout") {
    const auto started = std::chrono::steady_clock::now();
    const RunResult result = RunSh("sleep 30", 200);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    CHECK(result.timed_out);
    CHECK(elapsed < 5000);
    CHECK_FALSE(result.launched);
}

TEST_CASE("run reports a missing executable without throwing") {
    Command command;
    command.executable = "definitely-not-a-real-binary-xyz";
    const RunResult result = lwf::process::Run(command, "", 1000);
    CHECK_FALSE(result.launched);
    CHECK_FALSE(result.error.empty());
}

TEST_CASE("run with an empty executable fails fast") {
    Command command;
    const RunResult result = lwf::process::Run(command, "", 100);
    CHECK_FALSE(result.launched);
}

TEST_CASE("large stdin payloads survive a slow consumer") {
    // >64 KB forces multiple pipe writes and exercises the non-blocking loop.
    Command command;
    command.executable = "wc";
    command.args = {"-c"};
    std::string big(200000, 'x');
    const RunResult result = lwf::process::Run(command, big, 5000);
    REQUIRE(result.launched);
    CHECK(result.output.find("200000") != std::string::npos);
}

TEST_CASE("exists finds PATH executables and rejects junk") {
    CHECK(lwf::process::Exists("sh"));
    CHECK(lwf::process::Exists("cat"));
    CHECK_FALSE(lwf::process::Exists("definitely-not-a-real-binary-xyz"));
    CHECK_FALSE(lwf::process::Exists(""));
    CHECK(lwf::process::Exists("/bin/sh"));
    CHECK_FALSE(lwf::process::Exists("/etc/hostname"));  // exists, not executable
}

TEST_CASE("argv is passed verbatim: no shell interpretation") {
    // A payload with shell metacharacters must arrive as one literal argv
    // element, proving transcripts can never become command syntax.
    Command command;
    command.executable = "printf";
    command.args = {"%s", "hello $(rm -rf /tmp) `id` ; ls"};
    const RunResult result = lwf::process::Run(command, "", 5000);
    REQUIRE(result.launched);
    CHECK(result.output == "hello $(rm -rf /tmp) `id` ; ls");
}

TEST_CASE("a child that exits before consuming stdin fails loudly (P1-12, audit M7)") {
    // The runner used to push stdin through a blocking pipe and silently
    // break out of the write loop on EPIPE, so a tool that exited without
    // reading still reported success - the payload was truncated with no
    // error and the caller could not tell.
    Command command;
    command.executable = "sh";
    command.args = {"-c", "exit 0"};
    std::string big(200000, 'x');
    const RunResult result = lwf::process::Run(command, big, 3000);
    CHECK_FALSE(result.launched);
    CHECK_FALSE(result.error.empty());
}

TEST_CASE("a full stdin pipe cannot hang the caller past its timeout (P1-12, audit M7)") {
    // The tool timeout used to start only AFTER the blocking stdin write
    // returned, so a live child that never drained its stdin stalled the
    // caller far past its budget (and forever for an immortal child). The
    // write must honor the same wall-clock deadline as the supervision.
    Command command;
    command.executable = "sh";
    command.args = {"-c", "sleep 5"};
    std::string big(200000, 'x');
    const auto started = std::chrono::steady_clock::now();
    const RunResult result = lwf::process::Run(command, big, 400);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    CHECK(elapsed < 2500);  // 400ms budget + slack, nowhere near the 5s child
    CHECK_FALSE(result.launched);
    CHECK(result.timed_out);  // the budget expired, not the child
    CHECK_FALSE(result.error.empty());
}

TEST_CASE("run observes exit codes even when SIGCHLD is SIG_IGN (P0-2, audit C1)") {
    // The daemon startup used to set SIGCHLD to SIG_IGN; the kernel then
    // auto-reaps children, Run's waitpid fails with ECHILD, and every
    // completing child - every notify-send toast, every wl-copy clipboard
    // write - looked like a failure. Run must hold a reaping disposition
    // over its own fork+wait window no matter what the host set.
    const auto previous = ::signal(SIGCHLD, SIG_IGN);
    const RunResult ok = RunSh("true");
    const RunResult failing = RunSh("exit 3");
    ::signal(SIGCHLD, previous);
    REQUIRE(ok.launched);
    CHECK(ok.error.empty());
    CHECK(ok.exit_code == 0);
    REQUIRE(failing.launched);
    CHECK(failing.error.empty());
    CHECK(failing.exit_code == 3);
}

TEST_CASE("a SIG_IGN'd SIGCHLD never breaks concurrent runs (R28-2, audit R13-4)") {
    // Run() is called concurrently from three threads (notifier worker,
    // engine injector, restore thread) while the host keeps SIGCHLD at
    // SIG_IGN. Per-Run install/restore of the reaping disposition raced:
    // one thread's destructor restored SIG_IGN while another's child was
    // still in flight, its waitpid failed with ECHILD and the run reported a
    // spurious "waitpid failed". The guard is now refcounted and
    // serialized, so the disposition flips back only after the LAST
    // concurrent Run finishes. The threads are staggered so one thread's
    // (old-code) restore lands mid-run of the others; every run must still
    // observe its own child.
    const auto previous = ::signal(SIGCHLD, SIG_IGN);
    std::atomic<int> failures{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < 3; ++t) {
        pool.emplace_back([t, &failures] {
            std::this_thread::sleep_for(std::chrono::milliseconds(40 * t));
            for (int i = 0; i < 5; ++i) {
                const RunResult r = RunSh("sleep 0.1", 5000);
                if (!r.launched || r.exit_code != 0 || !r.error.empty()) {
                    ++failures;
                }
            }
        });
    }
    for (std::thread& thread : pool) {
        thread.join();
    }
    ::signal(SIGCHLD, previous);
    CHECK(failures.load() == 0);
}

TEST_CASE("timeout kill reaps the child even when waitpid is interrupted (R10-4)") {
    // The blocking waitpid after the timeout SIGKILL used to give up on the
    // first EINTR (e.g. a SIGHUP landing mid-wait) and leak the killed child
    // as a zombie. Interrupt the wait: a no-op SIGHUP handler WITHOUT
    // SA_RESTART, a storm thread firing SIGHUP at the process every 20 us,
    // and every OTHER thread blocking SIGHUP so the signal always lands in
    // (and interrupts) the thread inside Run(). Repeated three times: each
    // run must still report the timeout AND leave no zombie behind.
    struct sigaction interrupting{};
    interrupting.sa_handler = NoopSignalHandler;
    ::sigemptyset(&interrupting.sa_mask);  // no SA_RESTART: waitpid returns EINTR
    struct sigaction previous{};
    ::sigaction(SIGHUP, &interrupting, &previous);

    sigset_t hup;
    ::sigemptyset(&hup);
    ::sigaddset(&hup, SIGHUP);

    for (int attempt = 0; attempt < 3; ++attempt) {
        std::atomic<bool> stop_storm{false};
        std::thread storm([&hup, &stop_storm] {
            ::pthread_sigmask(SIG_BLOCK, &hup, nullptr);
            while (!stop_storm.load()) {
                ::kill(::getpid(), SIGHUP);
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        });
        // Keep SIGHUP out of the test (main) thread too: only the runner
        // thread below stays eligible, so every signal interrupts ITS
        // waitpid.
        ::pthread_sigmask(SIG_BLOCK, &hup, nullptr);

        RunResult result;
        std::thread runner([&hup, &result] {
            ::pthread_sigmask(SIG_UNBLOCK, &hup, nullptr);  // take the storm
            result = RunSh("sleep 30", 250);
        });
        runner.join();

        stop_storm.store(true);
        storm.join();
        ::pthread_sigmask(SIG_UNBLOCK, &hup, nullptr);  // drain: no-op handler

        CHECK(result.timed_out);
        CHECK_FALSE(result.launched);
        // The killed child must have been reaped: no zombie is left behind.
        int status = 0;
        CHECK(::waitpid(-1, &status, WNOHANG) <= 0);
    }
    ::sigaction(SIGHUP, &previous, nullptr);
}
