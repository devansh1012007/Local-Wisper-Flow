#include <doctest/doctest.h>

#include "cli/Autostart.h"
#include "os/LinuxDaemonUpgrade.h"
#include "test_env.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

using lwf::linuxplatform::ExecutableReplacedOnDisk;
using lwf::linuxplatform::HasDeletedSuffix;
using lwf::linuxplatform::UpgradeRestartNotice;

namespace {

// The live positive path below re-executes a COPY of this test binary as a
// child process. The child runs only the helper test case (selected on the
// command line) and talks to its parent through two pipes and a result
// file; the descriptors and the file path travel in these variables.
constexpr char kHelperCase[] =
    "helper: report the replaced-executable probe of this process to its parent";
constexpr char kReadyFdEnv[] = "LWF_TEST_REPLACED_READY_FD";
constexpr char kGoFdEnv[] = "LWF_TEST_REPLACED_GO_FD";
constexpr char kResultEnv[] = "LWF_TEST_REPLACED_RESULT";

std::string ReadFile(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
    REQUIRE(out.good());
}

std::string ReadLink(const std::string& path) {
    std::string target(4096, '\0');
    const ssize_t length = ::readlink(path.c_str(), target.data(), target.size());
    if (length < 0) {
        return std::string();
    }
    target.resize(static_cast<std::size_t>(length));
    return target;
}

// Scoped environment override (restored in the destructor), following the
// EnvOverride pattern in tests/test_singleinstance.cpp.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const std::string& value) : name_(name) {
        const char* old = std::getenv(name);
        if (old != nullptr) {
            previous_ = old;
            had_previous_ = true;
        }
        lwf_test::SetEnv(name, value.c_str());
    }
    ~ScopedEnv() {
        if (had_previous_) {
            lwf_test::SetEnv(name_.c_str(), previous_.c_str());
        } else {
            lwf_test::UnsetEnv(name_.c_str());
        }
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
    std::string previous_;
    bool had_previous_ = false;
};

// Owning descriptor: closed in the destructor, which also releases a pipe
// end when a REQUIRE unwinds the test case.
class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() { Reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    int Get() const { return fd_; }
    void Reset() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }
    // Takes ownership of a descriptor (closes a previously owned one).
    void Adopt(int fd) {
        Reset();
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

// Two ends of a pipe. Created WITHOUT FD_CLOEXEC on purpose: the child
// inherits them across execve(), which is how the re-executed copy reports
// its state.
struct Pipe {
    Fd read_end;
    Fd write_end;

    void Open() {
        int fds[2] = {-1, -1};
        REQUIRE(::pipe(fds) == 0);
        read_end.Adopt(fds[0]);
        write_end.Adopt(fds[1]);
    }
};

// Reaps the re-executed child even when the parent's assertions unwind, so
// no copy of the test binary outlives the test case as a zombie.
class Child {
public:
    explicit Child(pid_t pid) : pid_(pid) {}
    ~Child() {
        if (pid_ > 0) {
            Kill();
            int status = 0;
            ::waitpid(pid_, &status, 0);
        }
    }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    // Blocks until the child exits; returns its wait status.
    int Wait() {
        int status = 0;
        const pid_t waited = ::waitpid(pid_, &status, 0);
        pid_ = -1;
        REQUIRE(waited >= 0);
        return status;
    }

    // SIGKILLs the child if it is still owned. Called before Wait() on a
    // failure path: a child that is alive but stuck (or never reached its
    // read) would otherwise turn Wait() into a hang.
    void Kill() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
        }
    }

private:
    pid_t pid_;
};

// Writes one byte with SIGPIPE blocked, so a child that died since it last
// signalled makes the write fail (EPIPE) instead of killing the test binary
// with SIGPIPE. Same pattern as WriteAllWithDeadline (src/os/LinuxProcess.cpp):
// the blocked signal stays pending and is drained while still blocked.
// Returns false when the byte was not delivered.
bool WriteByteWithSigpipeBlocked(int fd, char byte) {
    sigset_t pipemask;
    sigset_t oldmask;
    ::sigemptyset(&pipemask);
    ::sigaddset(&pipemask, SIGPIPE);
    ::pthread_sigmask(SIG_BLOCK, &pipemask, &oldmask);
    ssize_t wrote = 0;
    do {
        wrote = ::write(fd, &byte, 1);
    } while (wrote < 0 && errno == EINTR);
    struct timespec immediately = {0, 0};
    ::sigtimedwait(&pipemask, nullptr, &immediately);  // drain pending SIGPIPE
    ::pthread_sigmask(SIG_SETMASK, &oldmask, nullptr);
    return wrote == 1;
}

}  // namespace

// Issue #78: after a package upgrade the running daemon still maps the OLD
// binary; /proc/self/exe then carries the kernel's " (deleted)" marker.
// The predicate is pure so the exact-marker contract is pinned here without
// needing a process whose executable really was replaced.

TEST_CASE("deleted suffix is matched only as the exact kernel marker") {
    const std::string exe = "/usr/lib/local-wisper-flow/local-wisper-flow";
    CHECK(HasDeletedSuffix(exe + " (deleted)"));

    SUBCASE("an untouched executable does not match") {
        CHECK_FALSE(HasDeletedSuffix(exe));
    }
    SUBCASE("an empty readlink result does not match") {
        CHECK_FALSE(HasDeletedSuffix(""));
    }
    SUBCASE("the marker alone still ends with the marker") {
        CHECK(HasDeletedSuffix(" (deleted)"));
    }
    SUBCASE("near misses do not match") {
        CHECK_FALSE(HasDeletedSuffix(exe + " (Deleted)"));
        CHECK_FALSE(HasDeletedSuffix(exe + " (deleted) "));
        CHECK_FALSE(HasDeletedSuffix(exe + " (deleted"));
        CHECK_FALSE(HasDeletedSuffix(exe + " deleted)"));
        CHECK_FALSE(HasDeletedSuffix(exe + "(deleted)"));
        CHECK_FALSE(HasDeletedSuffix(exe + " (deleted),"));
        CHECK_FALSE(HasDeletedSuffix(exe + " (delete)"));
    }
    SUBCASE("a path that merely contains the words does not match") {
        CHECK_FALSE(HasDeletedSuffix("/opt/(deleted)/local-wisper-flow"));
    }
}

// The real /proc probe in the test process: the test binary is not replaced
// while it runs, so the probe must report false. This pins the readlink
// plumbing (no false positive on a healthy executable); the true result is
// covered by the rename-over case below, in a process that really was
// replaced.
TEST_CASE("a running executable that was not replaced is reported as intact") {
    CHECK_FALSE(ExecutableReplacedOnDisk());
}

// Helper for the rename-over case: it does nothing in a normal run. Launched
// by that case from a copy of this binary, it (1) takes the control probe,
// (2) signals "running" so the parent may rename over the copy, (3) waits
// for the parent's go-ahead and (4) reports both probes and its own
// /proc/self/exe target. The exit status carries the final verdict.
TEST_CASE("helper: report the replaced-executable probe of this process to its parent") {
    const char* ready_fd_text = std::getenv(kReadyFdEnv);
    if (ready_fd_text == nullptr) {
        return;
    }
    const char* go_fd_text = std::getenv(kGoFdEnv);
    const char* result_path = std::getenv(kResultEnv);
    REQUIRE(go_fd_text != nullptr);
    REQUIRE(result_path != nullptr);
    const Fd ready_fd(std::atoi(ready_fd_text));
    const Fd go_fd(std::atoi(go_fd_text));

    // Control: the parent has not touched the copy yet.
    const bool before = ExecutableReplacedOnDisk();
    // This code only runs in the re-executed copy, so the inode is mapped.
    REQUIRE(::write(ready_fd.Get(), "r", 1) == 1);
    char go = 0;
    REQUIRE(::read(go_fd.Get(), &go, 1) == 1);

    const bool after = ExecutableReplacedOnDisk();
    WriteFile(result_path, std::string(before ? "1" : "0") + "\n" + ReadLink("/proc/self/exe") + "\n");
    CHECK(after);
}

// The positive path, for real. dpkg replaces the daemon's executable by
// renaming a new file over it; the same is done here to a copy of this test
// binary while a child process runs from it, and the child - through the
// production probe - must report its executable as replaced. No sleeps: the
// child signals once it runs from the copy, the parent renames the new file
// over it and only then lets the child probe.
TEST_CASE("an executable renamed over while running is reported as replaced") {
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                      ("lwf-" + lwf_test::PidToken() + "-replaced-exe");
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() {
            std::error_code e;
            std::filesystem::remove_all(dir, e);
        }
    } cleanup{dir};

    const std::string source = ReadLink("/proc/self/exe");
    REQUIRE_FALSE(source.empty());
    const std::string copy = (dir / "replaced-probe").string();
    REQUIRE(std::filesystem::copy_file(source, copy));
    std::filesystem::permissions(copy, std::filesystem::perms::owner_exec,
                                 std::filesystem::perm_options::add);
    // The copy must be executable where it lies: a temp dir mounted noexec
    // (a common hardening) rejects exactly this check, and the child below
    // could then never start.
    REQUIRE_MESSAGE(::access(copy.c_str(), X_OK) == 0,
                    "the copy of the test binary is not executable in " << dir.string()
                        << " (is the temp dir mounted noexec?)");

    Pipe ready;
    Pipe go;
    ready.Open();
    go.Open();
    const std::string result = (dir / "result.txt").string();
    // Built before fork(): the child may only call async-signal-safe
    // functions until execve().
    const std::string helper_arg = std::string("--test-case=") + kHelperCase;

    pid_t pid = -1;
    {
        ScopedEnv ready_fd(kReadyFdEnv, std::to_string(ready.write_end.Get()));
        ScopedEnv go_fd(kGoFdEnv, std::to_string(go.read_end.Get()));
        ScopedEnv result_path(kResultEnv, result);
        pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            // Child: async-signal-safe calls only until execve. Drop the
            // parent's ends, silence the copy's own doctest report.
            ready.read_end.Reset();
            go.write_end.Reset();
            const int null_fd = ::open("/dev/null", O_WRONLY);
            if (null_fd >= 0) {
                ::dup2(null_fd, STDOUT_FILENO);
                ::dup2(null_fd, STDERR_FILENO);
                if (null_fd > STDERR_FILENO) {
                    ::close(null_fd);
                }
            }
            ::execl(copy.c_str(), copy.c_str(), helper_arg.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
    }
    Child child(pid);
    ready.write_end.Reset();
    go.read_end.Reset();

    // Up to 30 s for the copy to start - a bound on the handshake, not a
    // delay: the wait ends as soon as the child signals (or dies).
    struct pollfd ready_poll {};
    ready_poll.fd = ready.read_end.Get();
    ready_poll.events = POLLIN;
    const int polled = ::poll(&ready_poll, 1, 30000);
    // Only a positive poll result means the byte is there. After a timeout
    // (0) or an error (-1) the child may well be alive, and a read would
    // then block on it - defeating the bound above.
    char signalled = 0;
    ssize_t received = 0;
    std::string read_error;  // set only when the read itself failed
    if (polled > 0) {
        received = ::read(ready.read_end.Get(), &signalled, 1);
        if (received < 0) {
            // std::string: doctest streams a bare char* as a pointer.
            read_error = std::string(" errno=") + std::strerror(errno);
        }
    }
    ready.read_end.Reset();
    if (polled <= 0 || received != 1) {
        // The copy may still be running (slow start, stuck execve): kill it
        // first, so Wait() cannot block on a live child.
        child.Kill();
        const int status = child.Wait();
        FAIL("the copy of the test binary never reported running: poll=" << polled
              << " read=" << received << read_error
              << " wait status=" << status << " (is the temp dir noexec?)");
    }

    // dpkg's move: a new file renamed over the running copy's path.
    const std::string replacement = (dir / "replacement").string();
    WriteFile(replacement, "the new package's binary\n");
    REQUIRE(::rename(replacement.c_str(), copy.c_str()) == 0);
    const std::string child_exe_after_rename = ReadLink("/proc/" + std::to_string(pid) + "/exe");

    // SIGPIPE blocked: the child may have died since it signalled.
    REQUIRE(WriteByteWithSigpipeBlocked(go.write_end.Get(), 'g'));
    go.write_end.Reset();

    const int status = child.Wait();
    REQUIRE(WIFEXITED(status));
    // The child's own CHECK(after) decided the exit status ...
    CHECK(WEXITSTATUS(status) == 0);
    // ... and its report shows the control probe, the rename's effect on
    // /proc/self/exe as the kernel reports it, and the final probe.
    const std::string report = ReadFile(result);
    const std::size_t newline = report.find('\n');
    REQUIRE(newline != std::string::npos);
    const std::string control = report.substr(0, newline);
    const std::string child_exe = report.substr(newline + 1);
    CHECK(control == "0");
    REQUIRE(!child_exe.empty());
    CHECK(child_exe.back() == '\n');
    const std::string link = child_exe.substr(0, child_exe.size() - 1);
    CHECK(HasDeletedSuffix(link));
    CHECK(link == child_exe_after_rename);
    CHECK(link.find("replaced-probe (deleted)") != std::string::npos);
}

// The hint the daemon logs must name the real restart command and the unit
// the application itself installs (kUnitName), so it can never drift from
// packaging/localwisperflow.service. The command is scoped to unit-managed
// daemons: for one started by hand it would only start the unit, whose
// process exits on the lock conflict while the old daemon keeps running -
// so that case gets its own instruction.
TEST_CASE("upgrade restart notice names the systemctl verb and the autostart unit") {
    const std::string notice = UpgradeRestartNotice();
    CHECK_FALSE(notice.empty());
    CHECK(notice.find(std::string("under systemd: systemctl --user restart ") +
                      lwf::cli::autostart::kUnitName) != std::string::npos);
    CHECK(notice.find("started by hand") != std::string::npos);
    CHECK(notice.find("package upgrade") != std::string::npos);
    // One line only: no newlines inside the log message.
    CHECK(notice.find('\n') == std::string::npos);
}
