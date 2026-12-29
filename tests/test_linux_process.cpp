#include <doctest/doctest.h>

#include "os/LinuxProcess.h"
#include "test_env.h"

#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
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

// ---- detached child environment (issue #84 review, round 1) -----------------

namespace {

bool HasEntry(const std::vector<std::string>& env, const std::string& entry) {
    return std::find(env.begin(), env.end(), entry) != env.end();
}

bool HasName(const std::vector<std::string>& env, const std::string& name) {
    const std::string prefix = name + "=";
    for (const std::string& entry : env) {
        if (entry.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    return false;
}

// Sets the variable for the case and restores the previous state.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : name_(name) {
        const char* old = std::getenv(name);
        had_ = old != nullptr;
        old_ = old != nullptr ? old : "";
        lwf_test::SetEnv(name, value);
    }
    ~ScopedEnv() {
        if (had_) {
            lwf_test::SetEnv(name_.c_str(), old_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
    bool had_ = false;
    std::string old_;
};

}  // namespace

TEST_CASE("a detached child's environment is an allowlist: DISPLAY stays, GNANI_API_KEY never does") {
    // Everything the daemon's environment may carry: the desktop and locale
    // variables a terminal and the settings TUI need, the project's own data
    // directory, and the secrets and daemon-only knobs that must not travel.
    const std::vector<std::string> daemon_env = {
        "DISPLAY=:0",
        "WAYLAND_DISPLAY=wayland-0",
        "XDG_RUNTIME_DIR=/run/user/1000",
        "XDG_SESSION_TYPE=wayland",
        "XDG_CONFIG_HOME=/home/u/.config",
        "XDG_DATA_HOME=/home/u/.local/share",
        "HOME=/home/u",
        "USER=u",
        "LOGNAME=u",
        "LANG=en_US.UTF-8",
        "LC_ALL=C",
        "LC_NUMERIC=de_DE.UTF-8",
        "TERM=xterm-256color",
        "PATH=/usr/local/bin:/usr/bin:/bin",
        "SHELL=/bin/bash",
        "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus",
        "XAUTHORITY=/run/user/1000/.mutter-Xwaylandauth.XYZ",
        "LWF_HOME=/home/u/.local/share/LocalWisperFlow",
        "NO_COLOR=1",
        "ESCDELAY=25",
        "COLORTERM=truecolor",
        "TERMINFO=/home/u/.terminfo",
        "TERMINFO_DIRS=/opt/terminfo",
        "GDK_BACKEND=wayland",
        "QT_QPA_PLATFORM=wayland",
        "GNANI_API_KEY=gnani-secret",
        "ELEVENLABS_API_KEY=eleven-secret",
        "META_MODEL_API_KEY=meta-secret",
        "SOME_SERVICE_TOKEN=a-token",
        "OAUTH_CLIENT_SECRET=a-secret",
        "DB_PASSWORD=a-password",
        "XDG_API_KEY=a-prefix-collision",
        "LC_TOKEN=a-prefix-collision",
        "LWF_INJECT_MODE=wayland",
        "LD_PRELOAD=/tmp/evil.so",
        "BASH_ENV=/tmp/evil.sh",
        "PROMPT_COMMAND=cat /etc/passwd",
        "UNRELATED=value",
        "PATH2=/tmp",  // a NAME prefix match is not an allowlist match
        "XDG=not-a-prefix-match",  // the prefix is "XDG_" exactly
    };
    const std::vector<std::string> child = lwf::process::ChildEnvironment(daemon_env);

    CHECK(HasEntry(child, "DISPLAY=:0"));
    CHECK(HasEntry(child, "WAYLAND_DISPLAY=wayland-0"));
    CHECK(HasEntry(child, "XDG_RUNTIME_DIR=/run/user/1000"));
    CHECK(HasEntry(child, "XDG_SESSION_TYPE=wayland"));
    CHECK(HasEntry(child, "XDG_CONFIG_HOME=/home/u/.config"));
    CHECK(HasEntry(child, "XDG_DATA_HOME=/home/u/.local/share"));
    CHECK(HasEntry(child, "HOME=/home/u"));
    CHECK(HasEntry(child, "USER=u"));
    CHECK(HasEntry(child, "LOGNAME=u"));
    CHECK(HasEntry(child, "LANG=en_US.UTF-8"));
    CHECK(HasEntry(child, "LC_ALL=C"));
    CHECK(HasEntry(child, "LC_NUMERIC=de_DE.UTF-8"));
    CHECK(HasEntry(child, "TERM=xterm-256color"));
    CHECK(HasEntry(child, "PATH=/usr/local/bin:/usr/bin:/bin"));
    CHECK(HasEntry(child, "SHELL=/bin/bash"));
    CHECK(HasEntry(child, "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus"));
    CHECK(HasEntry(child, "XAUTHORITY=/run/user/1000/.mutter-Xwaylandauth.XYZ"));
    CHECK(HasEntry(child, "LWF_HOME=/home/u/.local/share/LocalWisperFlow"));
    CHECK(HasEntry(child, "NO_COLOR=1"));
    CHECK(HasEntry(child, "ESCDELAY=25"));
    // The terminal and toolkit knobs a user forces for their desktop reach
    // the tray's window too (issue #84 round 2).
    CHECK(HasEntry(child, "COLORTERM=truecolor"));
    CHECK(HasEntry(child, "TERMINFO=/home/u/.terminfo"));
    CHECK(HasEntry(child, "TERMINFO_DIRS=/opt/terminfo"));
    CHECK(HasEntry(child, "GDK_BACKEND=wayland"));
    CHECK(HasEntry(child, "QT_QPA_PLATFORM=wayland"));

    CHECK_FALSE(HasName(child, "GNANI_API_KEY"));
    CHECK_FALSE(HasName(child, "ELEVENLABS_API_KEY"));
    CHECK_FALSE(HasName(child, "META_MODEL_API_KEY"));
    CHECK_FALSE(HasName(child, "SOME_SERVICE_TOKEN"));
    CHECK_FALSE(HasName(child, "OAUTH_CLIENT_SECRET"));
    CHECK_FALSE(HasName(child, "DB_PASSWORD"));
    // A secret-looking name is refused even under an allowlisted prefix.
    CHECK_FALSE(HasName(child, "XDG_API_KEY"));
    CHECK_FALSE(HasName(child, "LC_TOKEN"));
    CHECK_FALSE(HasName(child, "LWF_INJECT_MODE"));
    CHECK_FALSE(HasName(child, "LD_PRELOAD"));
    CHECK_FALSE(HasName(child, "BASH_ENV"));
    CHECK_FALSE(HasName(child, "PROMPT_COMMAND"));
    CHECK_FALSE(HasName(child, "UNRELATED"));
    CHECK_FALSE(HasName(child, "PATH2"));
    CHECK_FALSE(HasName(child, "XDG"));
    // Nothing but the allowlist: 25 of the 41 entries survive.
    CHECK(child.size() == 25);
    for (const std::string& entry : child) {
        CHECK(entry.find('=') != std::string::npos);
    }
}

TEST_CASE("a detached child's environment skips malformed entries and keeps values with '='") {
    const std::vector<std::string> child = lwf::process::ChildEnvironment({
        "DISPLAY=:1", "=noName", "noEqualsSign", "DBUS_SESSION_BUS_ADDRESS=unix:abstract=/tmp/dbus-X,guid=1",
        "TERM=", "",
    });
    REQUIRE(child.size() == 3);
    CHECK(HasEntry(child, "DISPLAY=:1"));
    CHECK(HasEntry(child, "DBUS_SESSION_BUS_ADDRESS=unix:abstract=/tmp/dbus-X,guid=1"));
    CHECK(HasEntry(child, "TERM="));  // set-but-empty stays set
}

TEST_CASE("a detached child's environment names follow the allowlist rule") {
    CHECK(lwf::process::IsChildEnvironmentName("DISPLAY"));
    CHECK(lwf::process::IsChildEnvironmentName("XDG_RUNTIME_DIR"));
    CHECK(lwf::process::IsChildEnvironmentName("LC_ALL"));
    CHECK(lwf::process::IsChildEnvironmentName("LANG"));
    CHECK(lwf::process::IsChildEnvironmentName("DBUS_SESSION_BUS_ADDRESS"));
    CHECK(lwf::process::IsChildEnvironmentName("LWF_HOME"));
    CHECK_FALSE(lwf::process::IsChildEnvironmentName("GNANI_API_KEY"));
    CHECK_FALSE(lwf::process::IsChildEnvironmentName("XDG_API_KEY"));
    CHECK_FALSE(lwf::process::IsChildEnvironmentName("LC_PASSWORD"));
    CHECK_FALSE(lwf::process::IsChildEnvironmentName("XDG_RUNTIME_DIR_EXTRA_API_KEY"));
    CHECK_FALSE(lwf::process::IsChildEnvironmentName(""));
    CHECK_FALSE(lwf::process::IsChildEnvironmentName("PATH=/bin"));  // a NAME=VALUE is never a name
    CHECK_FALSE(lwf::process::IsChildEnvironmentName("display"));    // names are case-sensitive
}

TEST_CASE("spawn detached hands the child the scrubbed environment and its own session") {
    // The child records its environment names and its session id.
    ScopedEnv secret("GNANI_API_KEY", "gnani-secret-from-the-test");
    ScopedEnv token("LWF_TEST_SERVICE_TOKEN", "a-token-from-the-test");
    ScopedEnv unrelated("LWF_TEST_UNRELATED", "a-plain-daemon-only-variable");
    ScopedEnv display("DISPLAY", "lwf-detached-display");
    const std::filesystem::path report =
        std::filesystem::temp_directory_path() / ("lwf-detached-env-" + lwf_test::PidToken());
    std::filesystem::remove(report);
    Command probe;
    probe.executable = "sh";
    // "$$" is sh's pid; field 6 of /proc/<pid>/stat is the session id of the
    // process reading it (a child of sh, so it inherits sh's session).
    probe.args = {"-c", "env | cut -d= -f1 | sort > \"" + report.string() +
                         "\"; echo \"$$ $(cut -d' ' -f6 /proc/self/stat)\" >> \"" +
                         report.string() + "\""};
    const RunResult spawned = lwf::process::SpawnDetached(probe);
    REQUIRE(spawned.launched);
    bool complete = false;
    std::string text;
    for (int i = 0; i < 300 && !complete; ++i) {
        std::ifstream file(report);
        text = std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        // Environment names carry no space; the session line "pid sid" does.
        complete = text.find(' ') != std::string::npos;
        if (!complete) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    std::filesystem::remove(report);
    REQUIRE(complete);
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end == std::string::npos ? text.size() : end - start));
        start = end == std::string::npos ? text.size() : end + 1;
    }
    REQUIRE(lines.size() >= 2);
    std::vector<std::string> names(lines.begin(), lines.end() - 1);
    const std::string session_line = lines.back();
    MESSAGE("child saw " << names.size() << " names: " << text);
    CHECK(std::find(names.begin(), names.end(), "DISPLAY") != names.end());
    CHECK(std::find(names.begin(), names.end(), "PATH") != names.end());
    CHECK(std::find(names.begin(), names.end(), "GNANI_API_KEY") == names.end());
    CHECK(std::find(names.begin(), names.end(), "LWF_TEST_SERVICE_TOKEN") == names.end());
    CHECK(std::find(names.begin(), names.end(), "LWF_TEST_UNRELATED") == names.end());
    // Every name the child shows is one the allowlist admits, except the few
    // the shell running the probe sets for itself once it has started.
    for (const std::string& name : names) {
        const bool shell_own = name == "PWD" || name == "SHLVL" || name == "OLDPWD" || name == "_";
        CHECK_MESSAGE((shell_own || lwf::process::IsChildEnvironmentName(name)), "leaked: " << name);
    }
    // The child leads its own session, not the test process's.
    const std::size_t space = session_line.find(' ');
    REQUIRE(space != std::string::npos);
    const std::string pid = session_line.substr(0, space);
    const std::string sid = session_line.substr(space + 1);
    CHECK(pid == sid);
    CHECK(pid != std::to_string(::getsid(0)));
}
