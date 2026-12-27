#pragma once

#include "core/HistoryStore.h"
#include "core/SettingsStore.h"
#include "ui/theme/ThemePalette.h"

#include <cstddef>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

namespace lwf::ui::pages {

// Row cap for the list; matches the 200-row cap the page has always passed
// to HistoryStore::Search.
inline constexpr std::size_t kHistoryRowLimit = 200;

inline std::vector<HistoryEntry> VisibleEntries(const HistoryStore& store,
                                               const std::string& search,
                                               std::size_t limit) {
    return store.Search(search, limit);
}

inline std::string FormatTimestamp(std::int64_t ts) {
    if (ts <= 0) {
        return "\xE2\x80\x94";
    }
    std::time_t value = static_cast<std::time_t>(ts);
    std::tm* local = std::localtime(&value);
    if (local == nullptr) {
        return "\xE2\x80\x94";
    }
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", local);
    return std::string(buffer);
}

class HistoryPage {
public:
    // history_path: the store's jsonl path (the KINK-10 port: HistoryStore
    // no longer exposes Path()/NowSeconds() - the export derives its folder
    // from the path handed in at construction, and the timestamp from
    // std::time, the same epoch-seconds clock the store itself uses).
    HistoryPage(HistoryStore& store, SettingsStore& settings,
                const std::string& history_path,
                std::function<void(const std::string&)> open_file,
                std::function<void()> open_privacy)
        : store_(store),
          settings_(settings),
          history_path_(history_path),
          open_file_(std::move(open_file)),
          open_privacy_(std::move(open_privacy)) {}

    HistoryPage(const HistoryPage&) = delete;
    HistoryPage& operator=(const HistoryPage&) = delete;

    void Draw(float scale, const lwf::ui::Palette& palette = lwf::ui::kDarkPalette);

private:
    HistoryStore& store_;
    SettingsStore& settings_;
    std::string history_path_;
    std::function<void(const std::string&)> open_file_;
    std::function<void()> open_privacy_;
    char search_buffer_[256] = {};
    std::string last_export_path_;
    std::string export_error_;
    bool export_success_ = false;
    float export_success_until_ = -1.0f;
};

}  // namespace lwf::ui::pages