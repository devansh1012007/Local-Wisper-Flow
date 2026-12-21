#include "core/AtomicFile.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <io.h>
#include <process.h>
#endif

namespace lwf {

namespace {

std::uint64_t NextTmpCounter() {
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1) + 1;
}

long CurrentPid() {
#ifdef _WIN32
    return static_cast<long>(::_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

}  // namespace

std::string UniqueTmpPath(const std::string& path) {
    return path + ".tmp." + std::to_string(CurrentPid()) + "." +
           std::to_string(NextTmpCounter());
}

bool SyncFileToDisk(const std::string& path) {
#ifdef _WIN32
    // FlushFileBuffers (what _commit maps to) requires a write-capable
    // handle; a read-only fd fails with ERROR_ACCESS_DENIED, which would make
    // every store Save() report failure on the MSVC leg (RV-H finding).
    const int fd = ::_open(path.c_str(), _O_WRONLY);
    if (fd < 0) {
        return false;
    }
    const bool ok = ::_commit(fd) == 0;
    ::_close(fd);
    return ok;
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
#endif
}

bool SyncParentDirectory(const std::string& path) {
#ifdef _WIN32
    (void)path;
    return true;  // directory fsync does not exist on Windows
#else
    std::error_code ec;
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    const std::string dir = parent.empty() ? std::string(".") : parent.string();
    const int fd = ::open(dir.c_str(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
#endif
}

bool WriteAtomic(const std::string& path, const std::string& content) {
    const std::string tmp_path = UniqueTmpPath(path);
    {
        std::ofstream tmp(tmp_path, std::ios::trunc);
        if (!tmp.is_open()) {
            return false;
        }
        tmp << content;
        tmp.flush();
        if (!tmp.good()) {
            tmp.close();
            std::error_code cleanup_ec;
            std::filesystem::remove(tmp_path, cleanup_ec);
            return false;
        }
    }
    if (!SyncFileToDisk(tmp_path)) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, path, ec);
    if (ec) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    (void)SyncParentDirectory(path);
    return true;
}

}
