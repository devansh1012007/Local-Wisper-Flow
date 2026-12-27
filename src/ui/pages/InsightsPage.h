#pragma once

#include "core/InsightsModel.h"
#include "core/StatsStore.h"
#include "ui/theme/ThemePalette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace lwf::ui::insights {

inline constexpr const char* kPageTitle = "Insights";
inline constexpr const char* kSpokenCaption = "WORDS SPOKEN PER MINUTE";
inline constexpr const char* kSpokenTooltip = "Your average speaking speed while dictating.";
inline constexpr const char* kWrittenCaption = "WORDS WRITTEN PER MINUTE";
inline constexpr const char* kWrittenTooltip =
    "How fast your dictated words reach the page, transcription time included.";
inline constexpr const char* kDictationsCaption = "DICTATIONS";
inline constexpr const char* kDictationsTooltip = "Dictations kept in your local usage stats.";
inline constexpr const char* kTopAppsCaption = "TOP APPS";
inline constexpr const char* kActivityCaption = "WORDS, LAST 5 WEEKS";
inline constexpr const char* kActivityTooltip = "Words dictated per day; darker cells mean more.";
inline constexpr const char* kEmptyWpm = "—";
inline constexpr const char* kEmptyHint = "No dictations yet. Hold Ctrl + Win to start.";
inline constexpr const char* kFloorHint = "Averages appear after your first minute of dictation.";
inline constexpr const char* kNoAppsHint = "No app usage recorded yet.";
inline constexpr const char* kNoRecentHint = "No dictations in the last five weeks.";

// The portable heat ramp tops out at 4 (lwf::CalendarLevel); the shared grid
// renders precomputed levels verbatim when handed this value as its "max"
// (see ActivityFor).
inline constexpr int kCalendarLevelMax = 4;

// Top-apps rows shown in the usage card; the activity calendar spans five
// full weeks ending with the current one (the old month navigation left
// with the removed category/streak data model).
inline constexpr std::size_t kTopAppRows = 4;
inline constexpr int kActivityWeeks = 5;

inline std::string WpmLabel(const std::optional<double>& wpm) {
    if (!wpm.has_value()) {
        return kEmptyWpm;
    }
    return std::to_string(static_cast<long long>(std::llround(*wpm)));
}

inline std::int64_t Clamped(std::int64_t value) {
    return value < 0 ? 0 : value;
}

// ---- Day-key helpers (local replacements for the deleted page-local ----
// ---- date code; pure civil-date math, no platform time calls) ---------

// "YYYY-MM-DD" into its numeric fields; false on any other shape.
inline bool ParseDayKey(const std::string& text, int& year, int& month, int& day) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == 4 || i == 7) {
            continue;
        }
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
    }
    year = std::stoi(text.substr(0, 4));
    month = std::stoi(text.substr(5, 2));
    day = std::stoi(text.substr(8, 2));
    return month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

// Days since 1970-01-01 (Howard Hinnant's civil algorithm).
inline std::int64_t DaysFromCivil(int year, int month, int day) {
    year -= month <= 2 ? 1 : 0;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const std::int64_t yoe = year - era * 400;
    const std::int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

inline constexpr std::int64_t kNoDay = std::numeric_limits<std::int64_t>::min();

// Day number for a stats key; kNoDay when the key is not a valid date.
inline std::int64_t DayNumberForKey(const std::string& key) {
    int year = 0;
    int month = 0;
    int day = 0;
    if (!ParseDayKey(key, year, month, day)) {
        return kNoDay;
    }
    return DaysFromCivil(year, month, day);
}

// 0 = Sunday .. 6 = Saturday (epoch day 0, 1970-01-01, was a Thursday).
inline int WeekdayOf(std::int64_t day_number) {
    std::int64_t weekday = (day_number + 4) % 7;
    if (weekday < 0) {
        weekday += 7;
    }
    return static_cast<int>(weekday);
}

// Today's stats key on the store's own clock: DateKey over the same
// epoch-seconds clock StatsStore::Record uses (the KINK-10 pattern from
// HistoryPage - no private NowSeconds()/localtime seam to port).
inline std::string TodayKeyNow() {
    const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
    return StatsStore::DateKey(now);
}

// ---- Summary pieces over StatsStore::Snapshot() -----------------------

// One top-apps row: the lowercased process name the store records, its
// accumulated words, and the share of the leader's words for the pill.
struct AppRow {
    std::string name;
    std::int64_t words = 0;
    float fraction = 0.0f;
};

// The trailing activity window: one CalendarLevel per cell, Sunday-first
// (cell i is weekday i % 7), kActivityWeeks columns ending with the
// current week.
struct ActivityWindow {
    std::vector<int> levels;
    std::int64_t window_words = 0;
};

// Aggregates the per-day apps maps into the top apps by words, ties broken
// by name; the leader's pill fills, the rest scale against it.
inline std::vector<AppRow> TopAppsFor(const std::map<std::string, DayStats>& snapshot,
                                      std::size_t limit) {
    std::map<std::string, std::int64_t> by_app;
    for (const auto& entry : snapshot) {
        for (const auto& app : entry.second.apps) {
            if (app.second > 0) {
                by_app[app.first] += app.second;
            }
        }
    }
    std::vector<AppRow> rows;
    for (const auto& app : by_app) {
        if (app.second > 0) {
            rows.push_back(AppRow{app.first, app.second, 0.0f});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const AppRow& left, const AppRow& right) {
        if (left.words != right.words) {
            return left.words > right.words;
        }
        return left.name < right.name;
    });
    if (rows.size() > limit) {
        rows.resize(limit);
    }
    if (!rows.empty()) {
        const double top = static_cast<double>(rows.front().words);
        for (AppRow& row : rows) {
            row.fraction = top > 0.0 ? static_cast<float>(static_cast<double>(row.words) / top)
                                      : 0.0f;
        }
    }
    return rows;
}

// Builds the trailing `weeks`-week calendar. The ramp's max is the busiest
// day inside the window (the 5-week analog of the old per-month max - the
// month navigation left with the removed data model). Levels come from the
// core lwf::CalendarLevel, not the widget's mirror, so the shared grid is
// handed the precomputed levels with month_max = kCalendarLevelMax:
// HeatLevel(level, 4) is the identity on 0..4, so the grid renders the
// core's levels verbatim.
inline ActivityWindow ActivityFor(const std::map<std::string, DayStats>& snapshot, int weeks,
                                  const std::string& today_key) {
    ActivityWindow window;
    const int cells = weeks * 7;
    if (cells <= 0) {
        return window;
    }
    std::map<std::int64_t, std::int64_t> words_by_day;
    for (const auto& entry : snapshot) {
        const std::int64_t day_number = DayNumberForKey(entry.first);
        if (day_number != kNoDay) {
            words_by_day[day_number] += Clamped(entry.second.words);
        }
    }
    std::vector<std::int64_t> day_words(static_cast<std::size_t>(cells), 0);
    const std::int64_t today = DayNumberForKey(today_key);
    if (today != kNoDay) {
        // Cell 0 is the Sunday `weeks - 1` weeks back; the current week is
        // the last column, so cell i always lands on weekday i % 7.
        const std::int64_t back = (weeks - 1) * 7 + WeekdayOf(today);
        for (int i = 0; i < cells; ++i) {
            const auto it = words_by_day.find(today - back + i);
            const std::int64_t words = it == words_by_day.end() ? 0 : it->second;
            day_words[static_cast<std::size_t>(i)] = words;
            window.window_words += words;
        }
    }
    std::int64_t window_max = 0;
    for (const std::int64_t words : day_words) {
        window_max = std::max(window_max, words);
    }
    window.levels.resize(static_cast<std::size_t>(cells));
    for (int i = 0; i < cells; ++i) {
        window.levels[static_cast<std::size_t>(i)] =
            lwf::CalendarLevel(day_words[static_cast<std::size_t>(i)], window_max);
    }
    return window;
}

// The glyph drawn in the pill's icon circle: the app name's first letter,
// uppercased; digits pass through, anything else reads as '?'.
inline char AppGlyph(const std::string& name) {
    for (const char c : name) {
        if (c >= 'a' && c <= 'z') {
            return static_cast<char>(c - 'a' + 'A');
        }
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            return c;
        }
    }
    return '?';
}

inline std::string PillLabel(const AppRow& row) {
    return row.name + " \xC2\xB7 " + std::to_string(row.words) +
           (row.words == 1 ? " word" : " words");
}

struct InsightsSummary {
    std::int64_t total_words = 0;
    std::int64_t total_dictations = 0;
    std::int64_t total_speaking_ms = 0;
    std::int64_t total_session_ms = 0;
    std::optional<double> spoken_wpm;
    std::optional<double> written_wpm;
    std::vector<AppRow> top_apps;
    ActivityWindow activity;
    bool has_data = false;
};

inline InsightsSummary SummarizeSnapshot(const std::map<std::string, DayStats>& snapshot,
                                         const std::string& today_key);

inline InsightsSummary SummarizeSnapshot(const std::map<std::string, DayStats>& snapshot,
                                         const std::string& today_key) {
    InsightsSummary summary;
    for (const auto& entry : snapshot) {
        summary.total_words += Clamped(entry.second.words);
        summary.total_dictations += Clamped(entry.second.dictations);
        summary.total_speaking_ms += Clamped(entry.second.speaking_ms);
        summary.total_session_ms += Clamped(entry.second.session_ms);
    }
    // The written rate divides by the end-to-end session time. Days recorded
    // before session_ms was tracked carry 0; those fall back to the speaking
    // time so the metric stays defined instead of going empty.
    const std::int64_t written_ms =
        summary.total_session_ms > 0 ? summary.total_session_ms : summary.total_speaking_ms;
    summary.spoken_wpm = lwf::Wpm(summary.total_words, summary.total_speaking_ms);
    summary.written_wpm = lwf::Wpm(summary.total_words, written_ms);
    // by_category/total_apps left with the removed data model; the apps map
    // is what exists, so the usage card shows dictations + the top apps.
    summary.top_apps = TopAppsFor(snapshot, kTopAppRows);
    summary.activity = ActivityFor(snapshot, kActivityWeeks, today_key);
    summary.has_data = summary.total_words > 0;
    return summary;
}

// The one-argument seam callers use: "today" is the store's own clock.
inline InsightsSummary SummarizeSnapshot(const std::map<std::string, DayStats>& snapshot) {
    return SummarizeSnapshot(snapshot, TodayKeyNow());
}

class InsightsPage {
public:
    explicit InsightsPage(StatsStore& store) : store_(store) {}

    InsightsPage(const InsightsPage&) = delete;
    InsightsPage& operator=(const InsightsPage&) = delete;

    // The live palette is explicit (T10a/b/c/d pattern). The default keeps
    // any old call site compiling; MainWindow passes *current_palette_.
    void Draw(float scale, const lwf::ui::Palette& palette = lwf::ui::kDarkPalette);

    std::uint64_t LastGeneration() const {
        return last_generation_;
    }

    const InsightsSummary& Summary() const {
        return summary_;
    }

    const std::map<std::string, DayStats>& CachedSnapshot() const {
        return snapshot_;
    }

    bool SyncIfStale() {
        const std::uint64_t generation = store_.Generation();
        if (snapshot_valid_ && generation == last_generation_) {
            return false;
        }
        snapshot_ = store_.Snapshot();
        last_generation_ = generation;
        snapshot_valid_ = true;
        Recompute();
        return true;
    }

    bool SyncFromSnapshot(const std::map<std::string, DayStats>& snapshot) {
        snapshot_ = snapshot;
        last_generation_ = store_.Generation();
        snapshot_valid_ = true;
        Recompute();
        return true;
    }

private:
    void Recompute() {
        summary_ = SummarizeSnapshot(snapshot_);
    }

    void DrawHeader(float scale, const lwf::ui::Palette& palette);
    void DrawAveragesRow(float scale, const lwf::ui::Palette& palette);
    void DrawStatCard(const char* id, const std::string& value, const char* caption,
                      const char* tooltip, float width, float scale,
                      const lwf::ui::Palette& palette);
    void DrawUsageActivityRow(float scale, const lwf::ui::Palette& palette);
    void DrawUsageCard(float width, float scale, const lwf::ui::Palette& palette);
    void DrawActivityCard(float width, float scale, const lwf::ui::Palette& palette);

    StatsStore& store_;
    bool snapshot_valid_ = false;
    std::uint64_t last_generation_ = 0;
    std::map<std::string, DayStats> snapshot_;
    InsightsSummary summary_;
};

}
