#include "os/DataDir.h"

#include "core/PathResolver.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <io.h>  // _chmod (kink 9: the seed-import path is shared with MSVC builds)
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

// kink 9: seed-file privacy is enforced on both platforms (POSIX chmod /
// MSVC _chmod; on Windows the ACL inherited from the profile directory
// already makes it user-private, _chmod keeps the mode bits in sync).
#ifdef _WIN32
#define LWF_SEED_CHMOD(path, mode) _chmod((path), (mode))
#else
#define LWF_SEED_CHMOD(path, mode) ::chmod((path), (mode))
#endif

namespace {

std::string TrimTrailingSeparator(std::string path) {
    while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) {
        path.pop_back();
    }
    return path;
}

}

std::string GetDataDir() {
#ifdef _WIN32
    const char* override_dir = std::getenv("LWF_HOME");
    if (override_dir != nullptr && *override_dir != '\0') {
        return TrimTrailingSeparator(std::string(override_dir));
    }
    PWSTR roaming = nullptr;
    if (SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming) != S_OK ||
        roaming == nullptr) {
        return std::string(".");
    }
    std::filesystem::path dir = std::filesystem::path(roaming) / "LocalWisperFlow";
    CoTaskMemFree(roaming);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.string();
#else
    const char* override_dir = std::getenv("LWF_HOME");
    if (override_dir != nullptr && *override_dir != '\0') {
        return TrimTrailingSeparator(std::string(override_dir));
    }
    const char* xdg = std::getenv("XDG_DATA_HOME");
    std::filesystem::path base;
    if (xdg != nullptr && *xdg != '\0') {
        base = std::filesystem::path(xdg);
    } else {
        const char* home = std::getenv("HOME");
        if (home == nullptr) {
            return std::string(".");
        }
        base = std::filesystem::path(home) / ".local" / "share";
    }
    std::filesystem::path dir = base / "LocalWisperFlow";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    // P1-9 (audit M5): transcripts, logs and the crash report live under
    // here - the data dir is user-private no matter what umask the caller
    // brought. Best effort; a failure leaves whatever create_directories
    // produced.
    ::chmod(dir.c_str(), 0700);
    return dir.string();
#endif
}

std::string GetExeDir() {
#ifdef _WIN32
    char buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0) {
        return std::string(".");
    }
    return std::filesystem::path(std::string(buffer, length)).parent_path().string();
#else
    char buffer[4096];
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0) {
        return std::string(".");
    }
    buffer[length] = '\0';
    return std::filesystem::path(std::string(buffer)).parent_path().string();
#endif
}

std::string ResolveModelPath(const std::string& configured_path) {
    return ResolveDataPath(configured_path, GetDataDir(), GetExeDir());
}

std::string ConfigPathWithSeeding(const std::string& data_dir) {
    // First run: import a config.json sitting next to the binary (the
    // packaged defaults) into the per-user data dir, mirroring the Windows
    // bootstrap. Never overwrites an existing user config.
    const std::string config_path = data_dir + "/config.json";
    if (!std::filesystem::exists(config_path)) {
        const std::string exe_side = GetExeDir() + "/config.json";
        std::error_code import_ec;
        if (std::filesystem::exists(exe_side)) {
            std::filesystem::copy_file(exe_side, config_path,
                                       std::filesystem::copy_options::overwrite_existing,
                                       import_ec);
            // P1-9 discipline: the seed must be user-private.
            LWF_SEED_CHMOD(config_path.c_str(), 0600);
        }
    }
    return config_path;
}
