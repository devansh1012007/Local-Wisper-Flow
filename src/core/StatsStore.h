#pragma once

#include "core/SttEngineStatus.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

struct DictationRecord {
    std::int64_t timestamp_local = 0;
    // Mic-open capture window: hotkey press -> release (the speaking time).
    std::int64_t duration_ms = 0;
    // End-to-end session: capture + transcription + text injection.
    // Insights divides by this for the "words written per minute" average;
    // 0 means "not tracked by this build" (legacy records).
    std::int64_t session_ms = 0;
    std::string final_text;
    std::string raw_text;
    std::string app_profile;
    std::string process_name;
    std::int64_t words_corrected = 0;
    std::int64_t dictionary_fixes = 0;
};

struct DayStats {
    std::int64_t words = 0;
    std::int64_t dictations = 0;
    // Accumulated mic-open capture time (press -> release).
    std::int64_t speaking_ms = 0;
    // Accumulated end-to-end session time (capture + transcription +
    // injection). Absent in stats.json files written before this field
    // existed; consumers fall back to speaking_ms there.
    std::int64_t session_ms = 0;
    std::int64_t words_corrected = 0;
    std::int64_t dictionary_fixes = 0;
    // P2-4 (FR-14, additive): delivery counters for `status`/`report`.
    // `delivered` counts injections that landed in the target app;
    // `failed` counts injections that did not, with the reason (the
    // ErrorCode name) in `by_reason`. Absent in pre-P2-4 stats.json files;
    // readers treat absent as 0.
    std::int64_t delivered = 0;
    std::int64_t failed = 0;
    std::map<std::string, std::int64_t> by_reason;
    std::map<std::string, std::int64_t> by_category;
    std::map<std::string, std::int64_t> apps;
};

class StatsStore {
public:
    static std::string DateKey(std::int64_t timestamp_local);
    static std::int64_t CountWords(const std::string& text);

    explicit StatsStore(std::string path, bool enabled = true);
    void Record(const DictationRecord& record);
    // P2-4 (FR-14): the daemon reports the delivery outcome of the last
    // completed dictation. `reason` is the ErrorCode name ("InjectFailed", ...).
    void RecordDelivery(std::int64_t timestamp_local);
    void RecordFailure(std::int64_t timestamp_local, const std::string& reason);
    // Issue #54: the engine that handled the last dictation (cloud vs
    // local, with the redacted fallback category / consent-gate reason), so
    // `status`, the TUI and the web GUI's honest view can name it without
    // reading lwf.log. Persisted under the reserved "last_engine" key;
    // metadata only - no transcript ever touches this store.
    void RecordEngine(std::int64_t timestamp_local, const SttEngineStatus& status);
    std::optional<SttEngineStatus> LastEngine() const;
    void Clear();
    void SetUsageStatsEnabled(bool enabled);
    bool UsageStatsEnabled() const;
    std::map<std::string, DayStats> Snapshot() const;
    std::uint64_t Generation() const noexcept;

private:
    void LoadLocked();
    bool PersistLocked();
    bool EvictLocked();

    mutable std::mutex mutex_;
    std::string path_;
    bool enabled_ = true;
    std::map<std::string, DayStats> days_;
    // Issue #54: the reserved top-level "last_engine" record (nullopt
    // until the first decision; absent keys in pre-#54 files load as
    // nullopt). Survives day eviction - it is the LAST engine, not a day
    // counter. The write timestamp travels in the JSON only.
    std::optional<SttEngineStatus> last_engine_;
    std::atomic<std::uint64_t> generation_{0};
};
