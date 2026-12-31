#include "cli/CliAlias.h"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <limits.h>
#include <sstream>

namespace lwf::cli::alias {
namespace {

std::string StripTrailingSlash(std::string p) {
    while (p.size() > 1 && p.back() == '/') {
        p.pop_back();
    }
    return p;
}

}  // namespace

bool PathContainsDir(const std::string& path_env, const std::string& dir) {
    const std::string needle = StripTrailingSlash(dir);
    if (needle.empty() || path_env.empty()) {
        return false;
    }
    std::istringstream ss(path_env);
    std::string item;
    while (std::getline(ss, item, ':')) {
        if (StripTrailingSlash(item) == needle) {
            return true;
        }
    }
    return false;
}

std::string DefaultUserBinDir() {
    const char* home = std::getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
        return {};
    }
    return StripTrailingSlash(home) + "/.local/bin";
}

std::string ResolveTargetExecutable() {
    std::error_code ec;
    const std::string packaged = "/usr/bin/local-wisper-flow";
    if (std::filesystem::exists(packaged, ec) && !ec) {
        return packaged;
    }
    char buf[PATH_MAX];
    const ssize_t len = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        return std::string(buf);
    }
    return {};
}

Result InstallLwfAlias(const std::string& target_exe,
                       const std::string& bin_dir,
                       const std::string& path_env) {
    Result res;
    res.target_path = target_exe;
    if (target_exe.empty() || bin_dir.empty()) {
        res.detail = "could not determine executable or ~/.local/bin path";
        return res;
    }

    const std::string clean_dir = StripTrailingSlash(bin_dir);
    res.alias_path = clean_dir + "/lwf";
    res.in_path = PathContainsDir(path_env, clean_dir);

    std::error_code ec;
    std::filesystem::create_directories(clean_dir, ec);
    if (ec) {
        res.detail = "could not create " + clean_dir + ": " + ec.message();
        return res;
    }

    const std::filesystem::path link_path(res.alias_path);
    const std::filesystem::file_status st = std::filesystem::symlink_status(link_path, ec);
    if (!ec && std::filesystem::exists(st)) {
        if (std::filesystem::is_symlink(st)) {
            const std::filesystem::path existing_target =
                std::filesystem::read_symlink(link_path, ec);
            if (!ec && existing_target == std::filesystem::path(target_exe)) {
                res.ok = true;
                res.detail = res.alias_path + " -> " + target_exe + " (already set)";
                return res;
            }
            std::filesystem::remove(link_path, ec);
            if (ec) {
                res.detail = "could not update symlink " + res.alias_path + ": " + ec.message();
                return res;
            }
        } else {
            res.detail = res.alias_path + " already exists and is not a symlink; left untouched";
            return res;
        }
    }

    std::filesystem::create_symlink(target_exe, link_path, ec);
    if (ec) {
        res.detail = "could not create symlink " + res.alias_path + ": " + ec.message();
        return res;
    }

    res.ok = true;
    res.detail = res.alias_path + " -> " + target_exe;
    return res;
}

}  // namespace lwf::cli::alias
