#include "core/CrashReporter.h"

#include "core/AppVersion.h"
#include "core/Log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#ifndef _WIN32
// P1-9 (audit M5): crash reports carry the log tail - user-private.
#include <sys/stat.h>
#endif

namespace lwf {

namespace {

// R12-7: crash-<ms>.txt markers and their crash-<ms>.seen.txt counterparts
// accumulated forever. Anything older than the window is deleted on the
// daemon-start scan, and a hard cap keeps the rest bounded (oldest first).
constexpr std::int64_t kCrashFileMaxAgeDays = 30;
constexpr std::size_t kCrashFileCap = 20;

struct CrashFile {
    std::string path;
    std::int64_t ts_ms;
};

// "crash-<ms>.txt" / "crash-<ms>.seen.txt" -> <ms>; -1 when unmatched.
// The ".seen.txt" form is checked first - it also ends in ".txt".
std::int64_t CrashFileTimestampMs(const std::string& name) {
    if (name.rfind("crash-", 0) != 0) {
        return -1;
    }
    std::string stem;
    if (name.size() > 15 && name.compare(name.size() - 9, 9, ".seen.txt") == 0) {
        stem = name.substr(6, name.size() - 15);
    } else if (name.size() > 10 && name.compare(name.size() - 4, 4, ".txt") == 0) {
        stem = name.substr(6, name.size() - 10);
    } else {
        return -1;
    }
    if (stem.empty() || stem.size() > 15) {
        return -1;  // ms timestamps are ~13 digits; anything longer is junk
    }
    std::int64_t ms = 0;
    for (const char c : stem) {
        if (c < '0' || c > '9') {
            return -1;
        }
        ms = ms * 10 + (c - '0');
    }
    return ms;
}

}  // namespace

std::string CrashReporter::WriteCrashReport(const std::string& logs_dir,
                                            const std::string& exception_code,
                                            const std::string& fsm_state,
                                            const std::string& detail) {
    std::error_code ec;
    std::filesystem::create_directories(logs_dir, ec);
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const std::string path =
        (std::filesystem::path(logs_dir) / ("crash-" + std::to_string(now_ms) + ".txt")).string();

    std::ostringstream out;
    out << "app: Local WisperFlow " << AppVersion() << "\n";
    out << "exception: " << exception_code << "\n";
    out << "fsm_state: " << fsm_state << "\n";
    if (!detail.empty()) {
        out << "detail: " << detail << "\n";
    }
    out << "recent log lines:\n";
    for (const std::string& line : Log::RecentLinesTry(200)) {
        out << line << "\n";
    }

    std::ofstream file(path, std::ios::trunc);
    if (!file.is_open()) {
        // R12-8: without a file there is no report - do not hand the caller
        // a path that was never written.
        return {};
    }
#ifndef _WIN32
    ::chmod(path.c_str(), 0600);  // P1-9
#endif
    file << out.str();
    return path;
}

bool CrashReporter::HasCrashReports(const std::string& logs_dir) {
    return !FindUnseenCrash(logs_dir).empty();
}

void CrashReporter::PruneOldCrashFiles(const std::string& logs_dir) {
    std::error_code ec;
    std::filesystem::directory_iterator it(logs_dir, ec);
    if (ec) {
        return;
    }
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const std::int64_t cutoff_ms =
        now_ms - kCrashFileMaxAgeDays * 24LL * 3600 * 1000;
    std::vector<CrashFile> kept;
    for (const std::filesystem::directory_entry& entry : it) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        const std::int64_t ts = CrashFileTimestampMs(name);
        if (ts < 0) {
            continue;
        }
        if (ts < cutoff_ms) {
            std::error_code remove_ec;
            std::filesystem::remove(entry.path(), remove_ec);
            continue;
        }
        kept.push_back({entry.path().string(), ts});
    }
    if (kept.size() <= kCrashFileCap) {
        return;
    }
    std::sort(kept.begin(), kept.end(),
              [](const CrashFile& left, const CrashFile& right) {
                  return left.ts_ms < right.ts_ms;
              });
    const std::size_t excess = kept.size() - kCrashFileCap;
    for (std::size_t i = 0; i < excess; ++i) {
        std::error_code remove_ec;
        std::filesystem::remove(kept[i].path, remove_ec);
    }
}

std::string CrashReporter::FindUnseenCrash(const std::string& logs_dir) {
    // R12-7: this scan is how the daemon start surfaces new crashes, so it
    // is also where the accumulated crash-*.txt / *.seen.txt files are
    // pruned.
    PruneOldCrashFiles(logs_dir);
    std::error_code ec;
    std::filesystem::directory_iterator it(logs_dir, ec);
    if (ec) {
        return {};
    }
    std::string best;
    for (const std::filesystem::directory_entry& entry : it) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (name.rfind("crash-", 0) == 0 && name.size() > 10 &&
            name.compare(name.size() - 4, 4, ".txt") == 0) {
            const std::string stem = name.substr(6, name.size() - 10);
            bool digits_only = !stem.empty();
            for (const char c : stem) {
                if (c < '0' || c > '9') {
                    digits_only = false;
                    break;
                }
            }
            if (digits_only && (best.empty() || name > best)) {
                best = name;
            }
        }
    }
    if (best.empty()) {
        return {};
    }
    return (std::filesystem::path(logs_dir) / best).string();
}

bool CrashReporter::MarkSeen(const std::string& crash_path) {
    std::error_code ec;
    if (!std::filesystem::exists(crash_path, ec)) {
        return false;
    }
    const std::filesystem::path from(crash_path);
    std::filesystem::path to = from;
    to.replace_extension(".seen.txt");
    std::filesystem::rename(from, to, ec);
    return !ec;
}

}
