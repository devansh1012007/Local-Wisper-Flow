#include "core/StatsStore.h"
#include "core/AtomicFile.h"
#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <utility>

// P2-4 revival (D-9 disposition): StatsStore was "dead but complete" but
// had drifted onto the removed AppContextResolver::CategoryNames/CategoryFor
// API. It is revived without that dependency: the category of a record is
// its app profile name (lowercased) when the caller supplies one, else
// "uncategorized". The Linux daemon passes no profile (it does not resolve
// app contexts), so rows land in "uncategorized" and the persisted
// by_category shape is preserved for pre-existing stats.json files.

namespace {

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string ToLower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string NormalizeProcess(const std::string& process_name) {
    std::string normalized = ToLower(process_name);
    if (normalized.empty()) {
        return "unknown";
    }
    return normalized;
}

bool IsWhitespace(std::uint32_t cp) {
    if (cp == 0x09 || cp == 0x0A || cp == 0x0B || cp == 0x0C ||
        cp == 0x0D || cp == 0x20 || cp == 0x85 || cp == 0xA0 ||
        cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
        cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000 ||
        cp == 0xFEFF) {
        return true;
    }
    return false;
}

void EnsureCategories(DayStats& day) {
    if (day.by_category.find("uncategorized") == day.by_category.end()) {
        day.by_category["uncategorized"] = 0;
    }
}

std::string NormalizeCategory(const std::string& app_profile) {
    std::string category = ToLower(app_profile);
    if (category.empty()) {
        return "uncategorized";
    }
    return category;
}

std::int64_t JsonNumber(const nlohmann::json& obj, const char* key) {
    if (obj.contains(key) && obj[key].is_number()) {
        return obj[key].get<std::int64_t>();
    }
    return 0;
}

// R02-7: a corrupt stats.json is preserved for inspection (.bad) instead
// of being silently wiped by the next persist.
void MoveCorruptToBad(const std::string& path) {
    std::error_code ec;
    std::filesystem::rename(path, path + ".bad", ec);
    if (ec) {
        std::error_code remove_ec;
        std::filesystem::remove(path + ".bad", remove_ec);
        ec.clear();
        std::filesystem::rename(path, path + ".bad", ec);
    }
    if (ec) {
        lwf::Log::Warning("stats: could not rename corrupt file to .bad: " + ec.message());
    } else {
        lwf::Log::Warning("stats: corrupt file renamed to .bad");
    }
}

}

std::string StatsStore::DateKey(std::int64_t timestamp_local) {
    std::int64_t ts = timestamp_local;
    if (ts <= 0) {
        ts = NowSeconds();
    }
    const std::time_t t = static_cast<std::time_t>(ts);
    std::tm tmval{};
#ifdef _WIN32
    if (localtime_s(&tmval, &t) != 0) {
        return "1970-01-01";
    }
#else
    if (localtime_r(&t, &tmval) == nullptr) {
        return "1970-01-01";
    }
#endif
    char buffer[16]{};
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &tmval) == 0) {
        return "1970-01-01";
    }
    return std::string(buffer);
}

std::int64_t StatsStore::CountWords(const std::string& text) {
    std::int64_t words = 0;
    bool in_word = false;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = c;
        std::size_t len = 1;
        if (c >= 0x80) {
            if ((c >> 5) == 0x6 && i + 1 < text.size()) {
                cp = (c & 0x1F);
                len = 2;
            } else if ((c >> 4) == 0xE && i + 2 < text.size()) {
                cp = (c & 0x0F);
                len = 3;
            } else if ((c >> 3) == 0x1E && i + 3 < text.size()) {
                cp = (c & 0x07);
                len = 4;
            } else {
                cp = 0xFFFD;
                len = 1;
            }
            bool valid = true;
            for (std::size_t k = 1; k < len; ++k) {
                const unsigned char cc = static_cast<unsigned char>(text[i + k]);
                if ((cc & 0xC0) != 0x80) {
                    valid = false;
                    break;
                }
                cp = static_cast<std::uint32_t>((cp << 6) | (cc & 0x3F));
            }
            if (!valid) {
                cp = 0xFFFD;
                len = 1;
            }
        }
        if (IsWhitespace(cp)) {
            in_word = false;
        } else if (!in_word) {
            ++words;
            in_word = true;
        }
        i += len;
    }
    return words;
}

StatsStore::StatsStore(std::string path, bool enabled)
    : path_(std::move(path)), enabled_(enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    LoadLocked();
    if (EvictLocked()) {
        PersistLocked();
    }
}

void StatsStore::Record(const DictationRecord& record) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_) {
        return;
    }
    const std::int64_t words = CountWords(record.final_text);
    if (words == 0) {
        return;
    }
    std::int64_t ts = record.timestamp_local;
    if (ts <= 0) {
        ts = NowSeconds();
    }
    const std::string key = DateKey(ts);
    const std::int64_t duration = record.duration_ms < 0 ? 0 : record.duration_ms;
    // The end-to-end session can never be shorter than the mic-open window
    // (defensive against clock skew between the release and injection
    // reads); a missing/legacy session_ms floors to the capture duration.
    const std::int64_t session = record.session_ms > duration ? record.session_ms : duration;
    const std::int64_t corrected = record.words_corrected < 0 ? 0 : record.words_corrected;
    const std::int64_t fixes = record.dictionary_fixes < 0 ? 0 : record.dictionary_fixes;
    const std::string category = NormalizeCategory(record.app_profile);
    const std::string process = NormalizeProcess(record.process_name);
    DayStats& day = days_[key];
    EnsureCategories(day);
    day.words += words;
    day.dictations += 1;
    day.speaking_ms += duration;
    day.session_ms += session;
    day.words_corrected += corrected;
    day.dictionary_fixes += fixes;
    day.by_category[category] += words;
    day.apps[process] += words;
    EvictLocked();
    if (PersistLocked()) {
        generation_.fetch_add(1);
    }
}

void StatsStore::RecordDelivery(std::int64_t timestamp_local) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_) {
        return;
    }
    std::int64_t ts = timestamp_local;
    if (ts <= 0) {
        ts = NowSeconds();
    }
    DayStats& day = days_[DateKey(ts)];
    day.delivered += 1;
    EvictLocked();
    if (PersistLocked()) {
        generation_.fetch_add(1);
    }
}

void StatsStore::RecordFailure(std::int64_t timestamp_local, const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_) {
        return;
    }
    std::int64_t ts = timestamp_local;
    if (ts <= 0) {
        ts = NowSeconds();
    }
    DayStats& day = days_[DateKey(ts)];
    day.failed += 1;
    day.by_reason[reason] += 1;
    EvictLocked();
    if (PersistLocked()) {
        generation_.fetch_add(1);
    }
}

void StatsStore::RecordEngine(std::int64_t timestamp_local, const SttEngineStatus& status) {
    // The caller's timestamp only documents intent here: the persisted write
    // stamps its own time in PersistLocked, and the in-memory record answers
    // "which engine", not "when".
    (void)timestamp_local;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_) {
        return;
    }
    last_engine_ = status;
    if (PersistLocked()) {
        generation_.fetch_add(1);
    }
}

std::optional<SttEngineStatus> StatsStore::LastEngine() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_engine_;
}

void StatsStore::SetUsageStatsEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    enabled_ = enabled;
}

bool StatsStore::UsageStatsEnabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return enabled_;
}

std::map<std::string, DayStats> StatsStore::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return days_;
}

void StatsStore::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    days_.clear();
    last_engine_.reset();
    (void)PersistLocked();
    generation_.fetch_add(1);
}

std::uint64_t StatsStore::Generation() const noexcept {
    return generation_.load();
}

void StatsStore::LoadLocked() {
    days_.clear();
    std::error_code rc_ec;
    if (!std::filesystem::is_regular_file(path_, rc_ec) || rc_ec) {
        return;
    }
    std::ifstream file(path_);
    if (!file.is_open()) {
        return;
    }
    nlohmann::json json;
    try {
        file >> json;
    } catch (const nlohmann::json::exception&) {
        file.close();
        MoveCorruptToBad(path_);
        days_.clear();
        return;
    } catch (const std::exception&) {
        file.close();
        MoveCorruptToBad(path_);
        days_.clear();
        return;
    }
    if (!json.is_object()) {
        file.close();
        MoveCorruptToBad(path_);
        days_.clear();
        return;
    }
    // Issue #54: the reserved record key (an object, not a date) - parse it
    // and keep it out of the day loop below, which would otherwise ingest
    // it as a bogus zero day.
    if (json.contains("last_engine") && json["last_engine"].is_object()) {
        const nlohmann::json& record = json["last_engine"];
        SttEngineStatus status;
        status.valid = true;
        if (record.contains("engine") && record["engine"].is_string()) {
            status.engine = record["engine"].get<std::string>();
        }
        if (record.contains("provider") && record["provider"].is_string()) {
            status.provider = record["provider"].get<std::string>();
        }
        if (record.contains("fell_back") && record["fell_back"].is_boolean()) {
            status.fell_back = record["fell_back"].get<bool>();
        }
        if (record.contains("fallback_error") && record["fallback_error"].is_string()) {
            status.fallback_error =
                SttErrorCategoryFromString(record["fallback_error"].get<std::string>());
        }
        if (record.contains("gate_reason") && record["gate_reason"].is_string()) {
            status.gate_reason = record["gate_reason"].get<std::string>();
        }
        // A record without an engine string is no record (a hand-edited
        // stub); keep nullopt rather than answering "local" for nothing.
        if (!status.engine.empty()) {
            last_engine_ = status;
        }
    }
    for (auto it = json.begin(); it != json.end(); ++it) {
        if (it.key() == "last_engine") {
            continue;  // the reserved record, parsed above
        }
        if (!it->is_object()) {
            continue;
        }
        DayStats day;
        day.words = JsonNumber(*it, "words");
        day.dictations = JsonNumber(*it, "dictations");
        day.speaking_ms = JsonNumber(*it, "speaking_ms");
        day.session_ms = JsonNumber(*it, "session_ms");
        day.words_corrected = JsonNumber(*it, "words_corrected");
        day.dictionary_fixes = JsonNumber(*it, "dictionary_fixes");
        // P2-4 (additive): absent in pre-P2-4 files, treated as 0.
        day.delivered = JsonNumber(*it, "delivered");
        day.failed = JsonNumber(*it, "failed");
        if (day.words < 0) {
            day.words = 0;
        }
        if (day.dictations < 0) {
            day.dictations = 0;
        }
        if (day.speaking_ms < 0) {
            day.speaking_ms = 0;
        }
        if (day.session_ms < 0) {
            day.session_ms = 0;
        }
        if (day.words_corrected < 0) {
            day.words_corrected = 0;
        }
        if (day.dictionary_fixes < 0) {
            day.dictionary_fixes = 0;
        }
        if (day.delivered < 0) {
            day.delivered = 0;
        }
        if (day.failed < 0) {
            day.failed = 0;
        }
        if (it->contains("by_reason") &&
            (*it)["by_reason"].is_object()) {
            for (auto reason_it = (*it)["by_reason"].begin();
                 reason_it != (*it)["by_reason"].end(); ++reason_it) {
                if (reason_it->is_number()) {
                    const std::int64_t value = reason_it->get<std::int64_t>();
                    day.by_reason[reason_it.key()] = value < 0 ? 0 : value;
                }
            }
        }
        if (it->contains("by_category") &&
            (*it)["by_category"].is_object()) {
            for (auto cat_it = (*it)["by_category"].begin();
                 cat_it != (*it)["by_category"].end(); ++cat_it) {
                if (cat_it->is_number()) {
                    const std::int64_t value = cat_it->get<std::int64_t>();
                    day.by_category[cat_it.key()] = value < 0 ? 0 : value;
                }
            }
        }
        if (it->contains("apps") && (*it)["apps"].is_object()) {
            for (auto app_it = (*it)["apps"].begin(); app_it != (*it)["apps"].end();
                 ++app_it) {
                if (app_it->is_number()) {
                    const std::int64_t value = app_it->get<std::int64_t>();
                    day.apps[app_it.key()] = value < 0 ? 0 : value;
                }
            }
        }
        EnsureCategories(day);
        days_[it.key()] = std::move(day);
    }
}

bool StatsStore::PersistLocked() {
    if (path_.empty()) {
        return true;
    }
    nlohmann::json json = nlohmann::json::object();
    for (auto& entry : days_) {
        EnsureCategories(entry.second);
        nlohmann::json day_json;
        day_json["words"] = entry.second.words;
        day_json["dictations"] = entry.second.dictations;
        day_json["speaking_ms"] = entry.second.speaking_ms;
        day_json["session_ms"] = entry.second.session_ms;
        day_json["words_corrected"] = entry.second.words_corrected;
        day_json["dictionary_fixes"] = entry.second.dictionary_fixes;
        day_json["delivered"] = entry.second.delivered;
        day_json["failed"] = entry.second.failed;
        nlohmann::json reasons = nlohmann::json::object();
        for (const auto& kv : entry.second.by_reason) {
            reasons[kv.first] = kv.second;
        }
        day_json["by_reason"] = reasons;
        nlohmann::json categories = nlohmann::json::object();
        for (const auto& kv : entry.second.by_category) {
            categories[kv.first] = kv.second;
        }
        day_json["by_category"] = categories;
        nlohmann::json apps = nlohmann::json::object();
        for (const auto& kv : entry.second.apps) {
            apps[kv.first] = kv.second;
        }
        day_json["apps"] = apps;
        json[entry.first] = day_json;
    }
    // Issue #54: the reserved record key. Written only when a decision was
    // recorded, so a fresh store stays byte-identical to the pre-#54 shape
    // until the first routing decision lands.
    if (last_engine_.has_value()) {
        nlohmann::json record = nlohmann::json::object();
        record["engine"] = last_engine_->engine;
        record["provider"] = last_engine_->provider;
        record["fell_back"] = last_engine_->fell_back;
        record["fallback_error"] = ToString(last_engine_->fallback_error);
        record["gate_reason"] = last_engine_->gate_reason;
        record["timestamp"] = NowSeconds();
        json["last_engine"] = record;
    }
    const std::string tmp_path = lwf::UniqueTmpPath(path_);
    {
        std::ofstream tmp(tmp_path, std::ios::trunc);
        if (!tmp.is_open()) {
            return false;
        }
        tmp << json.dump(4) << '\n';
        tmp.flush();
        if (!tmp) {
            tmp.close();
            std::error_code cleanup_ec;
            std::filesystem::remove(tmp_path, cleanup_ec);
            return false;
        }
    }
    // R02-5: durable before the rename.
    if (!lwf::SyncFileToDisk(tmp_path)) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, path_, ec);
    if (ec) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    (void)lwf::SyncParentDirectory(path_);
    return true;
}

bool StatsStore::EvictLocked() {
    const std::int64_t now = NowSeconds();
    const std::string cutoff = DateKey(now - 729 * 86400);
    bool changed = false;
    for (auto it = days_.begin(); it != days_.end();) {
        if (it->first < cutoff) {
            it = days_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    return changed;
}
