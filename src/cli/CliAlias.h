#pragma once

#include <string>

namespace lwf::cli::alias {

struct Result {
    bool ok = false;
    bool in_path = false;
    std::string alias_path;
    std::string target_path;
    std::string detail;
};

// Pure helper: true when dir appears as a colon-separated entry in path_env.
bool PathContainsDir(const std::string& path_env, const std::string& dir);

// Default user bin directory ($HOME/.local/bin), empty if HOME is unset.
std::string DefaultUserBinDir();

// Resolve the executable target to link `lwf` to: prefers /usr/bin/local-wisper-flow
// when installed, otherwise falls back to /proc/self/exe.
std::string ResolveTargetExecutable();

// Create or update <bin_dir>/lwf -> <target_exe>. If <bin_dir>/lwf already exists
// as a regular file (not a symlink) we refuse to overwrite it.
Result InstallLwfAlias(const std::string& target_exe,
                       const std::string& bin_dir,
                       const std::string& path_env);

}  // namespace lwf::cli::alias
