#include "os/SingleInstance.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "os/DataDir.h"

#include "core/Log.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif

namespace {

#ifdef _WIN32

std::string SanitizedMutexName(std::string name) {
    for (char& c : name) {
        if (c == '\\' || c == '/') {
            c = '_';
        }
    }
    return "Local\\" + name;
}

#else

// POSIX daemon lock: an advisory flock on a lock file. The kernel drops the
// lock when the process dies, so a crashed daemon cannot block the next
// start, and a second daemon detects the running one immediately. The file
// also carries the pid for the TUI's SIGHUP reload targeting.
std::string SanitizedLockName(std::string name) {
    for (char& c : name) {
        if (c == '\\' || c == '/') {
            c = '_';
        }
    }
    return name;
}

// P1-10 (audit M9): never /tmp - a world-writable shared dir lets another
// user pre-create or symlink the lock path. $XDG_RUNTIME_DIR (per-login,
// tmpfs) or the per-user lwf data dir are the only fallbacks. An empty
// lock_dir means "resolve the default"; tests inject an explicit dir.
// R12-2: $XDG_RUNTIME_DIR is only honored when it is an ABSOLUTE path to a
// DIRECTORY OWNED BY THE EFFECTIVE USER. `sudo -E` preserves the user's
// environment, so a root run can see the user's runtime dir (or an
// attacker can plant a foreign-owned one): a root-owned 0600 lock created
// there then blocks the user's daemon until root intervenes. Anything
// else (relative, missing, not a directory, foreign owner) falls back to
// the per-user data dir, exactly like an unset variable.
std::string ResolveLockDir(const std::string& lock_dir) {
    if (!lock_dir.empty()) {
        return lock_dir;
    }
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime != nullptr && *runtime != '\0') {
        const std::string runtime_dir(runtime);
        struct stat st {};
        const bool trusted = runtime_dir.front() == '/' &&
                             ::stat(runtime_dir.c_str(), &st) == 0 &&
                             S_ISDIR(st.st_mode) && st.st_uid == ::geteuid();
        if (trusted) {
            return runtime_dir;
        }
        lwf::Log::Warning(
            "single-instance: ignoring $XDG_RUNTIME_DIR (" + runtime_dir +
            "): not an absolute directory owned by this user; using the "
            "per-user data dir instead");
    }
    return GetDataDir();
}

#endif

}  // namespace

SingleInstance::SingleInstance(const std::string& mutex_name) {
    Acquire(mutex_name, std::string());
}

SingleInstance::SingleInstance(const std::string& mutex_name, const std::string& lock_dir) {
    Acquire(mutex_name, lock_dir);
}

SingleInstance::~SingleInstance() {
#ifdef _WIN32
    if (handle_ != nullptr) {
        ReleaseMutex(handle_);
        CloseHandle(handle_);
    }
#else
    if (handle_ != nullptr) {
        const int fd = static_cast<int>(reinterpret_cast<std::intptr_t>(handle_));
        ::flock(fd, LOCK_UN);
        ::close(fd);
    }
#endif
}

bool SingleInstance::IsFirstInstance() const {
    return handle_ != nullptr;
}

SingleInstanceResult SingleInstance::Result() const {
    return result_;
}

std::string SingleInstance::LockFilePath(const std::string& mutex_name) {
#ifdef _WIN32
    return SanitizedMutexName(mutex_name);
#else
    return ResolveLockDir(std::string()) + "/" + SanitizedLockName(mutex_name) + ".lock";
#endif
}

void SingleInstance::Acquire(const std::string& mutex_name, const std::string& lock_dir) {
#ifdef _WIN32
    (void)lock_dir;  // Windows uses a named mutex; no lock directory.
    const std::string name = SanitizedMutexName(mutex_name);
    handle_ = CreateMutexA(nullptr, TRUE, name.c_str());
    if (handle_ != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        ReleaseMutex(handle_);
        CloseHandle(handle_);
        handle_ = nullptr;
        result_ = SingleInstanceResult::Conflict;
        return;
    }
    result_ = handle_ != nullptr ? SingleInstanceResult::Ok : SingleInstanceResult::Error;
#else
    const std::string lock_path =
        ResolveLockDir(lock_dir) + "/" + SanitizedLockName(mutex_name) + ".lock";
    // P1-10: O_NOFOLLOW - a symlink at the lock path is an error, never a
    // lock we follow; mode 0600 explicit so the pid file stays user-only
    // even under a permissive caller umask (P1-9's umask(077) is the
    // daemon's belt; this is the suspenders).
    const int fd =
        ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        result_ = SingleInstanceResult::Error;
        return;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const bool held_by_another = errno == EWOULDBLOCK || errno == EAGAIN;
        ::close(fd);
        result_ = held_by_another ? SingleInstanceResult::Conflict
                                  : SingleInstanceResult::Error;
        return;
    }
    // P1-10: truncate before the pid write so a longer stale pid (from a
    // crashed predecessor) can never tail-gate the fresh one.
    if (::ftruncate(fd, 0) != 0 || ::lseek(fd, 0, SEEK_SET) < 0) {
        ::close(fd);
        result_ = SingleInstanceResult::Error;
        return;
    }
    char pid_text[32];
    std::snprintf(pid_text, sizeof(pid_text), "%d\n", static_cast<int>(::getpid()));
    const std::size_t length = std::strlen(pid_text);
    // REV-2: loop on EINTR and require the full pid text. A short or failed
    // write (e.g. ENOSPC on a full runtime tmpfs) used to leave the lock
    // file empty while Result() still reported Ok, so ReadDaemonPid() read 0
    // and the TUI's SIGHUP targeting silently broke. The flock remains the
    // single-instance authority (Result() semantics unchanged); the failure
    // is only logged so the daemon-side symptom is diagnosable.
    std::size_t written = 0;
    while (written < length) {
        const ssize_t n = ::write(fd, pid_text + written, length - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            lwf::Log::Error("single-instance: writing the pid to " + lock_path +
                           " failed (errno " + std::to_string(errno) +
                           "); the TUI's SIGHUP reload targeting has no pid");
            break;
        }
        written += static_cast<std::size_t>(n);
    }
    handle_ = reinterpret_cast<void*>(static_cast<std::intptr_t>(fd));
    result_ = SingleInstanceResult::Ok;
#endif
}

void SingleInstance::SignalOpenSettings() {
#ifdef _WIN32
    if (handle_ != nullptr) {
        return;
    }
    HANDLE event = OpenEventA(EVENT_MODIFY_STATE, FALSE, "Local\\LwfOpenSettingsEvent");
    if (event != nullptr) {
        SetEvent(event);
        CloseHandle(event);
    }
#endif
}
