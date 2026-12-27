#pragma once

#include "core/DictionaryStore.h"
#include "ui/theme/ThemePalette.h"
#include "ui/widgets/Overlays.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lwf::ui::pages {

enum class DictionarySort { NameAsc, Newest, MostUsed };

enum class DictionaryTab { All, Personal };

struct DictionaryPageState {
    std::string search;
    DictionarySort sort = DictionarySort::NameAsc;
    DictionaryTab tab = DictionaryTab::All;
    bool banner_closed = false;
    bool load_attempted = false;
    bool pending_delete = false;
    DictionaryStore::Entry pending_entry;
    float delete_at = -1.0f;
};

inline std::string LowerCopy(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

inline std::vector<DictionaryStore::Entry> VisibleEntries(const DictionaryStore& store,
                                                          const DictionaryPageState& state) {
    std::vector<DictionaryStore::Entry> rows = store.Search(state.search);
    // The Personal tab shows only words added by hand here; imported
    // vocabulary (source == Imported) stays on the All tab.
    if (state.tab == DictionaryTab::Personal) {
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [](const DictionaryStore::Entry& entry) {
                                      return entry.source != DictionaryStore::Source::Manual;
                                  }),
                   rows.end());
    }
    if (state.pending_delete) {
        const std::int64_t pending_id = state.pending_entry.id;
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [pending_id](const DictionaryStore::Entry& entry) {
                                      return entry.id == pending_id;
                                  }),
                   rows.end());
    }
    switch (state.sort) {
        case DictionarySort::NameAsc:
            std::stable_sort(rows.begin(), rows.end(),
                             [](const DictionaryStore::Entry& left,
                                const DictionaryStore::Entry& right) {
                                 if (left.starred != right.starred) {
                                     return left.starred > right.starred;
                                 }
                                 const std::string left_key = LowerCopy(left.phrase);
                                 const std::string right_key = LowerCopy(right.phrase);
                                 if (left_key != right_key) {
                                     return left_key < right_key;
                                 }
                                 return left.id < right.id;
                             });
            break;
        case DictionarySort::Newest:
            std::stable_sort(rows.begin(), rows.end(),
                             [](const DictionaryStore::Entry& left,
                                const DictionaryStore::Entry& right) {
                                 if (left.starred != right.starred) {
                                     return left.starred > right.starred;
                                 }
                                 if (left.updated_at != right.updated_at) {
                                     return left.updated_at > right.updated_at;
                                 }
                                 if (left.created_at != right.created_at) {
                                     return left.created_at > right.created_at;
                                 }
                                 return left.id > right.id;
                             });
            break;
        case DictionarySort::MostUsed:
            std::stable_sort(rows.begin(), rows.end(),
                             [](const DictionaryStore::Entry& left,
                                const DictionaryStore::Entry& right) {
                                 if (left.starred != right.starred) {
                                     return left.starred > right.starred;
                                 }
                                 if (left.usage_count != right.usage_count) {
                                     return left.usage_count > right.usage_count;
                                 }
                                 if (left.updated_at != right.updated_at) {
                                     return left.updated_at > right.updated_at;
                                 }
                                 return left.id > right.id;
                             });
            break;
    }
    return rows;
}

inline std::vector<std::string> TopPhrases(const DictionaryStore& store, std::size_t limit) {
    std::vector<DictionaryStore::Entry> used;
    for (const DictionaryStore::Entry& entry : store.Entries()) {
        if (entry.usage_count > 0) {
            used.push_back(entry);
        }
    }
    std::sort(used.begin(), used.end(),
              [](const DictionaryStore::Entry& left, const DictionaryStore::Entry& right) {
                  if (left.usage_count != right.usage_count) {
                      return left.usage_count > right.usage_count;
                  }
                  const std::string left_key = LowerCopy(left.phrase);
                  const std::string right_key = LowerCopy(right.phrase);
                  if (left_key != right_key) {
                      return left_key < right_key;
                  }
                  return left.id < right.id;
              });
    std::vector<std::string> phrases;
    for (const DictionaryStore::Entry& entry : used) {
        if (phrases.size() >= limit) {
            break;
        }
        phrases.push_back(entry.phrase);
    }
    return phrases;
}

inline bool VisibleBanner(const DictionaryStore& store, const DictionaryPageState& state) {
    if (store.Size() == 0) {
        return true;
    }
    return !state.banner_closed;
}

inline bool SubmitAdd(DictionaryStore& store, const std::function<void()>& on_engine_refresh,
                      const std::string& phrase, const std::string& replacement,
                      std::string* error) {
    if (!store.Add(phrase, replacement, error)) {
        return false;
    }
    if (!store.Save()) {
        if (error != nullptr) {
            *error = "Could not save dictionary.";
        }
        return false;
    }
    if (on_engine_refresh) {
        on_engine_refresh();
    }
    return true;
}

inline bool SubmitUpdate(DictionaryStore& store, const std::function<void()>& on_engine_refresh,
                         std::int64_t id, const std::string& phrase,
                         const std::string& replacement, std::string* error) {
    if (!store.Update(id, phrase, replacement, error)) {
        return false;
    }
    if (!store.Save()) {
        if (error != nullptr) {
            *error = "Could not save dictionary.";
        }
        return false;
    }
    if (on_engine_refresh) {
        on_engine_refresh();
    }
    return true;
}

inline bool CommitPendingDelete(DictionaryStore& store, DictionaryPageState& state,
                                const std::function<void()>& on_engine_refresh) {
    if (!state.pending_delete) {
        return true;
    }
    const std::int64_t id = state.pending_entry.id;
    const bool removed = store.Remove(id);
    const bool saved = store.Save();
    state.pending_delete = false;
    state.delete_at = -1.0f;
    if (removed && saved && on_engine_refresh) {
        on_engine_refresh();
    }
    return removed && saved;
}

inline bool CommitPendingDelete(DictionaryStore& store, DictionaryPageState& state) {
    return CommitPendingDelete(store, state, std::function<void()>());
}

inline bool CommitExpiredPending(DictionaryStore& store, DictionaryPageState& state,
                                 const std::function<void()>& on_engine_refresh, float now) {
    if (!state.pending_delete || now < state.delete_at) {
        return false;
    }
    return CommitPendingDelete(store, state, on_engine_refresh);
}

inline bool CommitExpiredPending(DictionaryStore& store, DictionaryPageState& state, float now) {
    return CommitExpiredPending(store, state, std::function<void()>(), now);
}

inline void UndoPendingDelete(DictionaryPageState& state) {
    state.pending_delete = false;
    state.delete_at = -1.0f;
}

inline bool RequestDelete(DictionaryStore& store, DictionaryPageState& state,
                          const std::function<void()>& on_engine_refresh,
                          std::int64_t id, float now) {
    bool found = false;
    for (const DictionaryStore::Entry& entry : store.Entries()) {
        if (entry.id == id) {
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    if (state.pending_delete) {
        const std::int64_t previous_id = state.pending_entry.id;
        const bool previous_removed = store.Remove(previous_id);
        (void)store.Save();
        if (previous_removed && on_engine_refresh) {
            on_engine_refresh();
        }
        state.pending_delete = false;
        state.delete_at = -1.0f;
    }
    for (const DictionaryStore::Entry& entry : store.Entries()) {
        if (entry.id == id) {
            state.pending_entry = entry;
            break;
        }
    }
    state.pending_delete = true;
    state.delete_at = now + studio_metrics::toast_dwell_s;
    return true;
}

inline bool RequestDelete(DictionaryStore& store, DictionaryPageState& state, std::int64_t id,
                          float now) {
    return RequestDelete(store, state, std::function<void()>(), id, now);
}

class DictionaryPage {
public:
    // KINK-10 port: the engine-side PersonalDictionary can no longer be
    // hot-Reloaded in place (the Linux port removed that seam - a live
    // reload raced the engine worker's Enforce pass; refresh now flows
    // through a fresh load + the prompt-prefix push, i.e. the ApplySettings
    // command). on_engine_refresh is the seam the wiring implements: call
    // it after every store change that must reach the running engine.
    DictionaryPage(DictionaryStore& store, std::function<void()> on_engine_refresh);

    void OpenAdd();
    void OpenEdit(std::int64_t id);
    // T10a: the live palette is explicit. The default keeps the existing
    // MainWindow call site compiling; wiring (*current_palette_) is owed in
    // MainWindow::DrawDictionaryPage (see docs/PROGRESS.md T10a).
    void Draw(float scale, const lwf::ui::Palette& palette = lwf::ui::kDarkPalette);

private:
    void DrawHeader(float scale, const lwf::ui::Palette& palette);
    void DrawTabs(float scale, const lwf::ui::Palette& palette);
    void DrawToolbar(float scale, const lwf::ui::Palette& palette);
    void DrawBanner(float scale, const lwf::ui::Palette& palette);
    void DrawRows(float scale, const lwf::ui::Palette& palette);
    void DrawDialog(float scale, const lwf::ui::Palette& palette);
    bool AttemptSubmit();

    DictionaryStore& store_;
    std::function<void()> on_engine_refresh_;
    DictionaryPageState state_;
    widgets::Modal dialog_;
    widgets::Toast toast_;
    char search_buffer_[256] = {};
    char phrase_buffer_[256] = {};
    char replacement_buffer_[256] = {};
    std::string dialog_error_;
    std::int64_t editing_id_ = 0;
    bool search_focus_pending_ = false;
    bool phrase_focus_pending_ = false;
};

}
