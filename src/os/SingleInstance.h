#pragma once

#include <string>

// P1-10 (audit M9): tri-state acquisition outcome. Ok = this process holds
// the single-instance lock; Conflict = another live process holds it (the
// normal second-launch case); Error = the lock could not be opened or
// locked at all (missing dir, permissions, symlink at the lock path) -
// callers must not treat that as "already running".
enum class SingleInstanceResult { Ok, Conflict, Error };

class SingleInstance {
public:
    explicit SingleInstance(const std::string& mutex_name);
    // Test seam: explicit lock directory (POSIX only; ignored on Windows).
    SingleInstance(const std::string& mutex_name, const std::string& lock_dir);
    ~SingleInstance();

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool IsFirstInstance() const;
    SingleInstanceResult Result() const;
    void SignalOpenSettings();

    // POSIX canonical lock path for a mutex name: under $XDG_RUNTIME_DIR
    // when set, else the per-user lwf data dir (never /tmp). Readers (the
    // TUI's SIGHUP targeting) resolve the same path.
    static std::string LockFilePath(const std::string& mutex_name);

private:
    void Acquire(const std::string& mutex_name, const std::string& lock_dir);

    void* handle_ = nullptr;
    SingleInstanceResult result_ = SingleInstanceResult::Error;
};
