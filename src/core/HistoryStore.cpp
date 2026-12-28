#include "core/HistoryStore.h"
#include "core/AtomicFile.h"
#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifndef _WIN32
// P1-9 (audit M5): history.jsonl carries transcripts - it is user-private.
#include <sys/stat.h>
#endif

HistoryStore::HistoryStore(std::string path, bool enabled, bool keep_raw, int max_entries,
                           int max_age_days)
    : path_(std::move(path)),
      enabled_(enabled),
      keep_raw_(keep_raw),
      max_entries_(max_entries),
      max_age_days_(max_age_days) {
    std::lock_guard<std::mutex> lock(mutex_);
    LoadAllLocked();
    // P0 (2026-12-21 review): a disabled store is READ-ONLY. The ctor used
    // to compact unconditionally, so a read-only consumer (the `report`
    // command) constructed with max_entries=0/max_age_days=0, the compaction
    // erased every entry and rewrote history.jsonl empty on disk - and the
    // emptied in-memory list also killed the FR-14 redaction phrase
    // collection. Compaction is a writer's job: only an enabled store (the
    // daemon, which can Append) compacts at startup. Both app construction
    // sites (src/main.cpp daemon + Windows) pass config-driven enabled.
    if (enabled_) {
        CompactLocked(NowSeconds());
    }
}

void HistoryStore::SetEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    enabled_ = enabled;
}

bool HistoryStore::Enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return enabled_;
}

std::int64_t HistoryStore::NowSeconds() const {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void HistoryStore::LoadAllLocked() {
    entries_.clear();
    std::vector<std::size_t> legacy_indices;
    std::ifstream file(path_);
    if (!file.is_open()) {
        return;
    }
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) {
            continue;
        }
        try {
            const nlohmann::json json = nlohmann::json::parse(line);
            HistoryEntry entry;
            entry.timestamp = json.value("ts", std::int64_t{0});
            entry.raw = json.value("raw", std::string());
            entry.text = json.value("text", std::string());
            entry.app_profile = json.value("app", std::string());
            entry.duration_ms = json.value("dur", std::int64_t{0});
            entry.language = json.value("lang", std::string());
            if (!entry.text.empty()) {
                // Before the timestamp fix, ts was steady_clock milliseconds.
                // New rows carry an explicit unit so a future format change
                // cannot silently reinterpret persisted dates.
                if (json.value("ts_unit", std::string()) != "unix_seconds") {
                    legacy_indices.push_back(entries_.size());
                }
                entries_.push_back(std::move(entry));
            }
        } catch (const nlohmann::json::exception&) {
            continue;
        }
    }

    needs_rewrite_ = !legacy_indices.empty();
    if (legacy_indices.empty()) {
        return;
    }

    // Migrate pre-fix rows. They contain steady_clock milliseconds, which
    // cannot be compared directly with the wall-clock retention cutoff. The
    // file modification time approximates the newest appended row and remains
    // meaningful across OS reboots; use it as the anchor and retain the
    // relative spacing between legacy rows.
    const std::int64_t now_seconds = NowSeconds();
    std::int64_t latest_legacy_ms =
        entries_[legacy_indices.front()].timestamp;
    for (const std::size_t index : legacy_indices) {
        latest_legacy_ms = std::max(latest_legacy_ms, entries_[index].timestamp);
    }

    std::int64_t anchor_seconds = now_seconds;
    std::error_code mtime_ec;
    const auto file_mtime = std::filesystem::last_write_time(path_, mtime_ec);
    if (!mtime_ec) {
        const auto system_mtime =
            std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                file_mtime - std::filesystem::file_time_type::clock::now() +
                std::chrono::system_clock::now());
        const std::int64_t file_mtime_seconds =
            std::chrono::duration_cast<std::chrono::seconds>(
                system_mtime.time_since_epoch())
                .count();
        if (file_mtime_seconds > 0 && file_mtime_seconds <= now_seconds + 60) {
            anchor_seconds = std::min(file_mtime_seconds, now_seconds);
        }
    }

    for (const std::size_t index : legacy_indices) {
        const std::int64_t legacy_ms = entries_[index].timestamp;
        const std::int64_t age_seconds =
            std::max<std::int64_t>(0, latest_legacy_ms - legacy_ms) / 1000;
        entries_[index].timestamp = anchor_seconds - age_seconds;
    }
}

void HistoryStore::CompactLocked(std::int64_t now_seconds) {
    // P0 (2026-12-21 review), defense in depth: degenerate retention
    // arguments mean "unlimited", never "wipe everything". A zero or
    // negative max_age_days_ skips the age erase entirely (the old code
    // computed cutoff = now - 0 and erased every entry as "expired");
    // a zero or negative max_entries_ skips the count cap (the old code
    // kept max_entries_=0 entries, i.e. none).
    if (max_age_days_ > 0) {
        const std::int64_t cutoff =
            now_seconds - static_cast<std::int64_t>(max_age_days_) * 86400;
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [cutoff](const HistoryEntry& entry) {
                                          return entry.timestamp < cutoff;
                                      }),
                       entries_.end());
    }
    if (max_entries_ > 0 && static_cast<int>(entries_.size()) > max_entries_) {
        const std::size_t keep = static_cast<std::size_t>(max_entries_);
        entries_.erase(entries_.begin(), entries_.end() - keep);
    }

    const std::string tmp_path = lwf::UniqueTmpPath(path_);
    {
        std::ofstream tmp(tmp_path, std::ios::trunc);
        if (!tmp.is_open()) {
            return;
        }
#ifndef _WIN32
        ::chmod(tmp_path.c_str(), 0600);  // P1-9: survives the rename
#endif
        for (const HistoryEntry& entry : entries_) {
            nlohmann::json json;
            json["ts"] = entry.timestamp;
            json["ts_unit"] = "unix_seconds";
            json["text"] = entry.text;
            if (keep_raw_ && !entry.raw.empty()) {
                json["raw"] = entry.raw;
            }
            if (!entry.app_profile.empty()) {
                json["app"] = entry.app_profile;
            }
            if (entry.duration_ms > 0) {
                json["dur"] = entry.duration_ms;
            }
            if (!entry.language.empty()) {
                json["lang"] = entry.language;
            }
            tmp << json.dump() << '\n';
        }
        tmp.flush();
        if (!tmp) {
            // R29-1: a short write (e.g. ENOSPC) must never be renamed over
            // history.jsonl - drop the tmp and keep the old file.
            tmp.close();
            std::error_code cleanup_ec;
            std::filesystem::remove(tmp_path, cleanup_ec);
            lwf::Log::Warning("history: compaction write failed; keeping existing '" +
                              path_ + "'");
            return;
        }
    }
    // R02-5: durable before the rename.
    if (!lwf::SyncFileToDisk(tmp_path)) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        lwf::Log::Warning("history: could not sync compaction tmp for '" + path_ + "'");
        return;
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, path_, ec);
    if (ec) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        lwf::Log::Warning("history: could not rename compaction tmp over '" + path_ +
                          "': " + ec.message());
        return;
    }
    needs_rewrite_ = false;
    (void)lwf::SyncParentDirectory(path_);
}

void HistoryStore::Append(const HistoryEntry& entry) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_) {
        return;
    }
    entries_.push_back(entry);
    ++appends_since_compaction_;
    if (appends_since_compaction_ >= 100 || needs_rewrite_) {
        appends_since_compaction_ = 0;
        CompactLocked(NowSeconds());
        return;
    }
    std::ofstream file(path_, std::ios::app);
    if (!file.is_open()) {
        return;
    }
#ifndef _WIN32
    ::chmod(path_.c_str(), 0600);  // P1-9: enforced per append
#endif
    nlohmann::json json;
    json["ts"] = entry.timestamp;
    json["ts_unit"] = "unix_seconds";
    json["text"] = entry.text;
    if (keep_raw_ && !entry.raw.empty()) {
        json["raw"] = entry.raw;
    }
    if (!entry.app_profile.empty()) {
        json["app"] = entry.app_profile;
    }
    if (entry.duration_ms > 0) {
        json["dur"] = entry.duration_ms;
    }
    if (!entry.language.empty()) {
        json["lang"] = entry.language;
    }
    file << json.dump() << '\n';
    if (!file.good()) {
        // R29-6: the entry only lives in memory now; surface the failed
        // persist instead of silently dropping it.
        lwf::Log::Warning("history: failed to append to '" + path_ + "'");
    }
}

std::vector<HistoryEntry> HistoryStore::Search(const std::string& substring,
                                               std::size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<HistoryEntry> results;
    for (auto it = entries_.rbegin(); it != entries_.rend() && results.size() < limit; ++it) {
        if (substring.empty() || it->text.find(substring) != std::string::npos) {
            results.push_back(*it);
        }
    }
    return results;
}

std::optional<HistoryEntry> HistoryStore::Last() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (entries_.empty()) {
        return std::nullopt;
    }
    return entries_.back();
}

void HistoryStore::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    appends_since_compaction_ = 0;
    std::ofstream file(path_, std::ios::trunc);
}

bool HistoryStore::Export(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::ofstream file(path, std::ios::trunc);
    if (!file.is_open()) {
        return false;
    }
    for (const HistoryEntry& entry : entries_) {
        file << entry.timestamp << '\t' << entry.app_profile << '\t' << entry.text << '\n';
    }
    // R29-6: report a failed export instead of claiming success.
    file.flush();
    if (!file.good()) {
        lwf::Log::Warning("history: failed to export to '" + path + "'");
        return false;
    }
    return true;
}

std::size_t HistoryStore::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}
