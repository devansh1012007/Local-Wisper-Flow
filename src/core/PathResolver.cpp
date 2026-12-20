#include "core/PathResolver.h"

#include <filesystem>

std::string ResolveDataPath(const std::string& path, const std::string& data_dir,
                            const std::string& exe_dir) {
    if (path.empty()) {
        return path;
    }
    const std::filesystem::path candidate(path);
    if (candidate.is_absolute()) {
        return path;
    }
    // lexically_normal: fs::path::operator/ keeps the appended component's
    // own separators, so on Windows a "models/m.bin" candidate produced
    // mixed "...\exe\models/m.bin" strings (kink 9 round 2 evidence). The
    // normal form uses the platform's preferred separators, which keeps the
    // returned path consistent for display and for callers that compare.
    if (!data_dir.empty() &&
        std::filesystem::exists(std::filesystem::path(data_dir) / candidate)) {
        return (std::filesystem::path(data_dir) / candidate).lexically_normal().string();
    }
    if (!exe_dir.empty() &&
        std::filesystem::exists(std::filesystem::path(exe_dir) / candidate)) {
        return (std::filesystem::path(exe_dir) / candidate).lexically_normal().string();
    }
    return path;
}
