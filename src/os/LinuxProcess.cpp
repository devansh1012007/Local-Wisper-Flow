#include "os/LinuxProcess.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

namespace lwf::process {
namespace {

struct Pipes {
    int in[2] = {-1, -1};    // parent -> child stdin
    int out[2] = {-1, -1};   // child stdout+stderr -> parent
};

void CloseEnd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

// The process environment as NAME=VALUE strings, read once before a fork so
// the child never touches the real environ.
std::vector<std::string> CurrentEnviron() {
    std::vector<std::string> environ;
    for (char* const* entry = ::environ; entry != nullptr && *entry != nullptr; ++entry) {
        environ.emplace_back(*entry);
    }
    return environ;
}

void ClosePipes(Pipes& pipes) {
    CloseEnd(pipes.in[0]);
    CloseEnd(pipes.in[1]);
    CloseEnd(pipes.out[0]);
    CloseEnd(pipes.out[1]);
}

// R13-3: both ends must be close-on-exec from birth. A plain pipe() leaves a
// window in which a fork() from another thread's Run() - the notifier
// worker, the engine injector, the restore thread - inherits this run's
// pipe fds and leaks them into wl-copy/notify-send children (they then stay
// open for the child's whole lifetime). pipe2(..., O_CLOEXEC) closes that
// window; the fallback sets FD_CLOEXEC by hand where pipe2 is unavailable.
bool CreatePipe(int fds[2]) {
#if defined(__GLIBC__)
    return ::pipe2(fds, O_CLOEXEC) == 0;
#else
    if (::pipe(fds) != 0) {
        return false;
    }
    ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    return true;
#endif
}

void SetNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

// Reads whatever is available right now; the parent read end is
// non-blocking so this never stalls the supervision loop.
void DrainPipe(int fd, std::string& out) {
    char buffer[4096];
    for (;;) {
        const ssize_t got = ::read(fd, buffer, sizeof(buffer));
        if (got > 0) {
            out.append(buffer, static_cast<std::size_t>(got));
            continue;
        }
        return;  // EOF, EAGAIN or EINTR: nothing more available now
    }
}

// P1-12 (audit M7): stdin delivery outcome. bytes written plus a reason
// when the payload never fully reached the child (empty error: delivered).
struct WriteOutcome {
    std::size_t written = 0;
    bool timed_out = false;
    std::string error;
};

// P1-12 (audit M7): deadline-aware non-blocking stdin write. The old loop
// wrote through a BLOCKING pipe fd and silently broke out of the loop on
// EPIPE/EAGAIN, so (a) a tool that exited before reading still reported
// success - the payload was truncated with no error - and (b) a live tool
// that never drained its stdin stalled the caller far past its whole
// timeout budget, which only started after the write returned. fd must be
// O_NONBLOCK; has_deadline pins the run's wall-clock budget.
WriteOutcome WriteAllWithDeadline(int fd, const std::string& data,
                                  std::chrono::steady_clock::time_point deadline,
                                  bool has_deadline) {
    WriteOutcome outcome;
    if (data.empty()) {
        return outcome;  // nothing to deliver is success by definition
    }
    // SIGPIPE must not kill the daemon when a short-lived child exits before
    // consuming all of stdin; block it thread-locally so the failed write
    // returns EPIPE instead. A blocked SIGPIPE raised by write(2) stays
    // PENDING and would be delivered the moment the mask is restored, so it
    // is consumed while still blocked (standard signals coalesce while
    // pending: one zero-timeout wait drains them all).
    sigset_t pipemask;
    sigset_t oldmask;
    ::sigemptyset(&pipemask);
    ::sigaddset(&pipemask, SIGPIPE);
    ::pthread_sigmask(SIG_BLOCK, &pipemask, &oldmask);

    const char* cursor = data.data();
    std::size_t remaining = data.size();
    while (remaining > 0) {
        const ssize_t wrote = ::write(fd, cursor, remaining);
        if (wrote > 0) {
            cursor += wrote;
            remaining -= static_cast<std::size_t>(wrote);
            outcome.written += static_cast<std::size_t>(wrote);
            continue;
        }
        if (wrote < 0 && errno == EINTR) {
            continue;
        }
        if (wrote < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            // Pipe full: wait for the child to drain (POLLOUT) or die
            // (POLLERR/POLLHUP), never longer than the run's budget.
            int wait_ms = -1;
            if (has_deadline) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    outcome.timed_out = true;
                    outcome.error = "stdin write budget expired";
                    break;
                }
                wait_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                               deadline - now)
                                               .count());
            }
            struct pollfd writable;
            writable.fd = fd;
            writable.events = POLLOUT;
            writable.revents = 0;
            const int ready = ::poll(&writable, 1, wait_ms);
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (ready == 0) {
                outcome.timed_out = true;
                outcome.error = "stdin write budget expired";
                break;
            }
            if ((writable.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                outcome.error = "child closed stdin before reading all of it";
                break;
            }
            continue;  // POLLOUT: retry the write
        }
        outcome.error = errno == EPIPE
                            ? "child closed stdin before reading all of it"
                            : std::string("stdin write failed: ") + std::strerror(errno);
        break;
    }

    struct timespec immediately = {0, 0};
    ::sigtimedwait(&pipemask, nullptr, &immediately);  // drain pending SIGPIPE
    ::pthread_sigmask(SIG_SETMASK, &oldmask, nullptr);
    return outcome;
}

}  // namespace

namespace {

// P0-2 (audit C1): a host-wide SIGCHLD SIG_IGN (or SA_NOCLDWAIT) disposition
// makes the kernel auto-reap children, so Run's waitpid fails with ECHILD and
// every completing child - every notify-send toast, every wl-copy/xclip
// clipboard write - reports failure. Hold a reaping disposition over Run's
// own fork+wait window and restore the host's choice afterwards.
//
// R28-2 (audit R13-4): the disposition is PROCESS-WIDE and Run() is called
// concurrently from three threads (notifier worker, engine injector,
// restore thread). Per-Run install/restore raced: one thread's destructor
// restored SIG_IGN while another's child was still in flight, its waitpid
// returned ECHILD and the run reported a spurious "waitpid failed". The
// install/restore pair is now serialized by a process-wide mutex and
// refcounted: only the FIRST concurrent Run swaps the disposition in, and
// only the LAST one out restores it. Children are always reaped inside the
// guard's lifetime (every Run path waits before returning), so no child is
// ever exposed to a foreign disposition.
std::mutex& SigchldMutex() {
    static std::mutex mutex;
    return mutex;
}
int sigchld_reaping_refs = 0;        // guarded by SigchldMutex()
bool sigchld_saved_valid = false;    // saved disposition valid while refs > 0
struct sigaction sigchld_saved{};    // the host's disposition to restore

class SigchldReapingGuard {
public:
    SigchldReapingGuard() {
        std::lock_guard<std::mutex> lock(SigchldMutex());
        if (sigchld_reaping_refs == 0) {
            struct sigaction current{};
            if (::sigaction(SIGCHLD, nullptr, &current) == 0 &&
                (current.sa_handler == SIG_IGN ||
                 (current.sa_flags & SA_NOCLDWAIT) != 0)) {
                struct sigaction reaping{};
                reaping.sa_handler = SIG_DFL;
                ::sigemptyset(&reaping.sa_mask);
                if (::sigaction(SIGCHLD, &reaping, nullptr) == 0) {
                    sigchld_saved = current;
                    sigchld_saved_valid = true;
                }
            } else {
                sigchld_saved_valid = false;  // nothing to hold/restore
            }
        }
        ++sigchld_reaping_refs;
    }
    ~SigchldReapingGuard() {
        std::lock_guard<std::mutex> lock(SigchldMutex());
        if (--sigchld_reaping_refs == 0 && sigchld_saved_valid) {
            ::sigaction(SIGCHLD, &sigchld_saved, nullptr);
            sigchld_saved_valid = false;
        }
    }
    SigchldReapingGuard(const SigchldReapingGuard&) = delete;
    SigchldReapingGuard& operator=(const SigchldReapingGuard&) = delete;
};

}  // namespace

RunResult Run(const Command& command, const std::string& stdin_data, int timeout_ms) {
    RunResult result;
    if (command.executable.empty()) {
        result.error = "empty executable";
        return result;
    }

    SigchldReapingGuard sigchld_guard;

    Pipes pipes;
    if (!CreatePipe(pipes.in)) {
        result.error = "pipe failed";
        return result;
    }
    if (!CreatePipe(pipes.out)) {
        ClosePipes(pipes);
        result.error = "pipe failed";
        return result;
    }

    // P1-12 (audit M7): build argv BEFORE fork. The old child-side
    // std::vector construction allocated after fork in what may be a
    // multithreaded parent - malloc in the forked child can deadlock on a
    // lock another thread held at fork time. The Command strings live in
    // the caller's frame and stay valid across fork+exec either way.
    std::vector<char*> argv;
    argv.reserve(command.args.size() + 2);
    argv.push_back(const_cast<char*>(command.executable.c_str()));
    for (const std::string& arg : command.args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ClosePipes(pipes);
        result.error = "fork failed";
        return result;
    }
    if (pid == 0) {
        // Child: wire stdio onto the pipes, then execvp. Never returns, and
        // performs no allocation (argv was built pre-fork).
        ::close(pipes.in[1]);
        ::close(pipes.out[0]);
        ::dup2(pipes.in[0], STDIN_FILENO);
        ::dup2(pipes.out[1], STDOUT_FILENO);
        ::dup2(pipes.out[1], STDERR_FILENO);
        ::close(pipes.in[0]);
        ::close(pipes.out[1]);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    // Parent: both pipe ends the loop touches are non-blocking so the
    // supervision below can interleave draining with waitpid and the stdin
    // write can honor the run's deadline.
    ::close(pipes.in[0]);
    pipes.in[0] = -1;
    ::close(pipes.out[1]);
    pipes.out[1] = -1;
    SetNonBlocking(pipes.out[0]);
    SetNonBlocking(pipes.in[1]);

    // P1-12 (audit M7): the timeout budget covers the WHOLE run, stdin
    // delivery included - it used to start only after a blocking stdin
    // write returned, so a full tool pipe stalled the caller past its
    // budget (forever for a child that never drained).
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    if (!stdin_data.empty()) {
        const WriteOutcome delivered =
            WriteAllWithDeadline(pipes.in[1], stdin_data, deadline, timeout_ms > 0);
        if (!delivered.error.empty()) {
            // The tool never accepted its input: the run failed whatever the
            // child's exit status says. Kill and reap it so no process leaks,
            // then report the transport failure with the byte count. R10-4:
            // the blocking wait can be interrupted (e.g. by SIGHUP); retry
            // instead of leaving a zombie behind.
            ::kill(pid, SIGKILL);
            int kill_status = 0;
            while (::waitpid(pid, &kill_status, 0) < 0 && errno == EINTR) {
            }
            DrainPipe(pipes.out[0], result.output);
            result.timed_out = delivered.timed_out;
            result.error = "stdin write failed after " +
                           std::to_string(delivered.written) + "/" +
                           std::to_string(stdin_data.size()) + " bytes: " + delivered.error;
            ClosePipes(pipes);
            return result;  // launched stays false: error is set
        }
    }
    CloseEnd(pipes.in[1]);

    for (;;) {
        DrainPipe(pipes.out[0], result.output);
        int status = 0;
        const pid_t reaped = ::waitpid(pid, &status, WNOHANG);
        if (reaped == pid) {
            if (WIFEXITED(status)) {
                result.exit_code = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                result.exit_code = 128 + WTERMSIG(status);
            }
            DrainPipe(pipes.out[0], result.output);  // final drain at EOF
            break;
        }
        if (reaped < 0 && errno != EINTR) {
            result.error = "waitpid failed";
            break;
        }
        if (timeout_ms > 0 && std::chrono::steady_clock::now() >= deadline) {
            ::kill(pid, SIGKILL);
            // R10-4: the blocking wait can be interrupted (e.g. by SIGHUP);
            // retry instead of leaving a zombie behind.
            int kill_status = 0;
            while (::waitpid(pid, &kill_status, 0) < 0 && errno == EINTR) {
            }
            result.timed_out = true;
            result.error = "timed out";
            DrainPipe(pipes.out[0], result.output);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    ClosePipes(pipes);
    result.launched = result.error.empty();
    if (result.launched && result.exit_code == 127) {
        // execvp failure convention; surface it as not-launched.
        result.launched = false;
        result.error = "exec failed: " + command.executable;
    }
    return result;
}

RunResult Run(const Command& command, int timeout_ms) {
    return Run(command, std::string(), timeout_ms);
}

bool IsChildEnvironmentName(const std::string& name) {
    if (name.empty() || name.find('=') != std::string::npos) {
        return false;
    }
    // SECURITY: a secret-looking name is refused before the allowlist is
    // consulted, so widening the allowlist (a new prefix, say) can never
    // start leaking a key by accident.
    for (const char* suffix : {"_API_KEY", "_TOKEN", "_SECRET", "_PASSWORD"}) {
        const std::size_t length = std::strlen(suffix);
        if (name.size() > length && name.compare(name.size() - length, length, suffix) == 0) {
            return false;
        }
    }
    static const char* const kExact[] = {
        "DISPLAY",                  "WAYLAND_DISPLAY",          "HOME",
        "USER",                     "LOGNAME",                  "LANG",
        "TERM",                     "PATH",                     "SHELL",
        "DBUS_SESSION_BUS_ADDRESS", "XAUTHORITY",               "LWF_HOME",
        "NO_COLOR",                 "ESCDELAY",                 "COLORTERM",
        "TERMINFO",                 "TERMINFO_DIRS",            "GDK_BACKEND",
        "QT_QPA_PLATFORM",
    };
    for (const char* exact : kExact) {
        if (name == exact) {
            return true;
        }
    }
    return name.compare(0, 4, "XDG_") == 0 || name.compare(0, 3, "LC_") == 0;
}

std::vector<std::string> ChildEnvironment(const std::vector<std::string>& environ) {
    std::vector<std::string> child;
    child.reserve(environ.size());
    for (const std::string& entry : environ) {
        const std::size_t equals = entry.find('=');
        if (equals == std::string::npos || equals == 0) {
            continue;  // not NAME=VALUE: nothing to inherit
        }
        if (IsChildEnvironmentName(entry.substr(0, equals))) {
            child.push_back(entry);
        }
    }
    return child;
}

namespace {

// Resets the signals the daemon had ignored to their default disposition:
// SIG_IGN survives fork and exec, and an interactive program (a terminal
// emulator, the TUI) does not expect to start with, say, SIGPIPE ignored.
void ResetIgnoredSignals() {
    for (int signal_number = 1; signal_number < 32; ++signal_number) {
        if (signal_number == SIGKILL || signal_number == SIGSTOP) {
            continue;
        }
        struct sigaction current {};
        if (::sigaction(signal_number, nullptr, &current) == 0 &&
            current.sa_handler == SIG_IGN) {
            struct sigaction default_action {};
            default_action.sa_handler = SIG_DFL;
            ::sigemptyset(&default_action.sa_mask);
            ::sigaction(signal_number, &default_action, nullptr);
        }
    }
}

// Final child of SpawnDetached: only async-signal-safe calls plus execvpe
// (the PATH lookup of execvp with an explicit environment). Never returns.
void ExecDetachedChild(char* const* argv, char* const* envp, int status_fd) {
    // The grandchild of a double fork is never a process group leader, so
    // setsid() succeeds and the program gets a session of its own: Ctrl-C in
    // the terminal the daemon was started from no longer reaches it, and it
    // holds no controlling terminal of the daemon's.
    if (::setsid() != 0 && errno != EPERM) {
        ::setpgid(0, 0);  // own process group at least
    }
    ResetIgnoredSignals();
    // The child must not keep any of the daemon's stdio: a terminal emulator
    // opened from a daemon started in a terminal would otherwise hold that
    // terminal's descriptors for its whole lifetime.
    const int null_fd = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null_fd >= 0) {
        ::dup2(null_fd, STDIN_FILENO);
        ::dup2(null_fd, STDOUT_FILENO);
        ::dup2(null_fd, STDERR_FILENO);
        if (null_fd > STDERR_FILENO) {
            ::close(null_fd);
        }
    }
    // A spawned interactive program starts with the default signal state,
    // whatever the spawning thread had blocked at fork time.
    sigset_t empty_mask;
    ::sigemptyset(&empty_mask);
    ::sigprocmask(SIG_SETMASK, &empty_mask, nullptr);
    ::execvpe(argv[0], argv, envp);
    // execvpe failed: report why through the pipe (its write end is
    // close-on-exec, so a successful exec never reaches this point).
    const int exec_errno = errno;
    ssize_t ignored = ::write(status_fd, &exec_errno, sizeof(exec_errno));
    (void)ignored;
    ::_exit(127);
}

}  // namespace

RunResult SpawnDetached(const Command& command) {
    RunResult result;
    if (command.executable.empty()) {
        result.error = "empty executable";
        return result;
    }
    // Built before the fork for the same reason as in Run: no allocation in
    // a child of a multithreaded process. That goes for the environment too:
    // the allowlist is applied here and the child only receives the result.
    std::vector<char*> argv;
    argv.reserve(command.args.size() + 2);
    argv.push_back(const_cast<char*>(command.executable.c_str()));
    for (const std::string& arg : command.args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    std::vector<std::string> kept = ChildEnvironment(CurrentEnviron());
    std::vector<char*> envp;
    envp.reserve(kept.size() + 1);
    for (std::string& entry : kept) {
        envp.push_back(const_cast<char*>(entry.c_str()));
    }
    envp.push_back(nullptr);

    // DECISION: a close-on-exec pipe carries the exec outcome. The final
    // child's write end disappears on a successful exec (the parent reads
    // EOF); a failed exec writes errno first. Without it a detached spawn
    // could not tell "started" from "the binary vanished between the PATH
    // probe and the exec", and the tray would open nothing silently.
    int status_pipe[2] = {-1, -1};
    if (!CreatePipe(status_pipe)) {
        result.error = "pipe failed";
        return result;
    }

    // DECISION: double fork. The intermediate child exits at once and is
    // reaped below; the final child is therefore re-parented to init (or the
    // session's subreaper), which reaps it when the program ends - the
    // daemon, which cannot wait for an interactive child, holds no zombie.
    const pid_t pid = ::fork();
    if (pid < 0) {
        CloseEnd(status_pipe[0]);
        CloseEnd(status_pipe[1]);
        result.error = "fork failed";
        return result;
    }
    if (pid == 0) {
        ::close(status_pipe[0]);
        const pid_t grandchild = ::fork();
        if (grandchild < 0) {
            const int fork_errno = errno;
            ssize_t ignored = ::write(status_pipe[1], &fork_errno, sizeof(fork_errno));
            (void)ignored;
            ::_exit(126);
        }
        if (grandchild > 0) {
            ::_exit(0);  // closes this copy of the write end
        }
        ExecDetachedChild(argv.data(), envp.data(), status_pipe[1]);
    }
    ::close(status_pipe[1]);
    int child_status = 0;
    // ECHILD is fine here: a host with SIGCHLD set to SIG_IGN auto-reaps.
    while (::waitpid(pid, &child_status, 0) < 0 && errno == EINTR) {
    }
    int spawn_errno = 0;
    ssize_t got = 0;
    do {
        got = ::read(status_pipe[0], &spawn_errno, sizeof(spawn_errno));
    } while (got < 0 && errno == EINTR);
    ::close(status_pipe[0]);
    if (got > 0) {
        result.error = "exec failed: " + command.executable + ": " + std::strerror(spawn_errno);
        return result;
    }
    if (got < 0) {
        result.error = std::string("reading the child's exec status failed: ") + std::strerror(errno);
        return result;
    }
    result.launched = true;
    return result;
}

bool Exists(const std::string& executable) {
    if (executable.empty()) {
        return false;
    }
    // access(X_OK) succeeds for a directory (it means search permission
    // there), so a directory on PATH that carries a tool's name would count
    // as that tool; a directory is never a runnable executable.
    const auto runnable = [](const std::filesystem::path& candidate) {
        std::error_code ec;
        return ::access(candidate.c_str(), X_OK) == 0 && !std::filesystem::is_directory(candidate, ec);
    };
    if (executable.find('/') != std::string::npos) {
        return runnable(executable);
    }
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        return false;
    }
    const std::string path(path_env);
    std::size_t begin = 0;
    while (begin <= path.size()) {
        std::size_t end = path.find(':', begin);
        if (end == std::string::npos) {
            end = path.size();
        }
        const std::string dir = path.substr(begin, end - begin);
        if (!dir.empty()) {
            const std::filesystem::path candidate = std::filesystem::path(dir) / executable;
            if (runnable(candidate)) {
                return true;
            }
        }
        if (end == path.size()) {
            break;
        }
        begin = end + 1;
    }
    return false;
}

Runner RealRunner() {
    return [](const Command& command, const std::string& stdin_data, int timeout_ms) {
        return Run(command, stdin_data, timeout_ms);
    };
}

}  // namespace lwf::process
