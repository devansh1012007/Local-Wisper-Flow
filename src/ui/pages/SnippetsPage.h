#pragma once

#include "core/SnippetStore.h"
#include "ui/theme/ThemePalette.h"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace lwf::ui::pages {

// KINK-10 read-only port. The editing API this page used to drive
// (Validate/Upsert/Save/RemoveById, Entry::id, kMaxExpansionChars) left the
// core with the Linux port — it was unsafe/unvalidated, snippets.json is
// file-managed now, and SnippetStore validates + warns at Load only
// (SetEntries is in-memory load-time population with no persistence). The
// page is a browser: search/filter over Entries(), the trigger -> expansion
// rows, the load warnings, and the not-loaded/empty states. Every dropped
// editing control leaves an honest note in its place — the editor sheet,
// the pending-delete-with-undo machinery (delete is an edit operation) and
// the entry-id keying all left with it; rows key by index now.

inline constexpr const char* kSnippetsEmptyCopy =
    "No snippets yet. Example snippets.json: {\"snippets\":[{\"trigger\":\"sig\",\"expansion\":\"Best regards,\"}]}";
inline constexpr const char* kSnippetsNoMatchCopy = "No matching snippets.";
inline constexpr const char* kSnippetsNotLoadedCopy = "Snippets not loaded.";
// Sits where the old "Add new snippet" header button (and the per-row
// edit/delete buttons) were.
inline constexpr const char* kSnippetsManagedCopy =
    "Snippets are managed by editing snippets.json — the store validates and warns on load.";
// Sits where a match-mode control would be: the store exposes no mode getter
// and this page has no settings-bus seam, and SetMode has no persistence —
// a live switch here would misreport its own state and forget on reload, so
// the honest note names where the mode actually lives.
inline constexpr const char* kSnippetsModeCopy =
    "Match mode follows the snippet_mode setting (applied on load).";

// ASCII case-fold for the search filter, mirroring the store's own
// ToLowerUtf8Safe rule (non-ASCII passes through untouched) so the filter
// agrees with the store's matching.
inline std::string SnippetLowerCopy(const std::string& text) {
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

inline std::string RowText(const SnippetStore::Entry& entry) {
    return entry.trigger + " → " + entry.expansion;
}

// Case-insensitive substring filter over the loaded entries (trigger and
// expansion both match); read-only — the store is only observed here.
inline std::vector<SnippetStore::Entry> VisibleEntries(const SnippetStore& store,
                                                       const std::string& search) {
    std::vector<SnippetStore::Entry> rows = store.Entries();
    if (search.empty()) {
        return rows;
    }
    const std::string needle = SnippetLowerCopy(search);
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&needle](const SnippetStore::Entry& entry) {
                                  return SnippetLowerCopy(entry.trigger).find(needle) ==
                                             std::string::npos &&
                                         SnippetLowerCopy(entry.expansion).find(needle) ==
                                             std::string::npos;
                              }),
               rows.end());
    return rows;
}

class SnippetsPage {
public:
    // Read-only browser over a SnippetStore loaded elsewhere (the wiring
    // owns the snippets.json path); the page never mutates the store.
    explicit SnippetsPage(SnippetStore& store, std::string snippets_path = {},
                          std::function<void(const std::string&)> open_file_fn = {})
        : store_(store),
          snippets_path_(std::move(snippets_path)),
          open_file_fn_(std::move(open_file_fn)) {}

    SnippetsPage(const SnippetsPage&) = delete;
    SnippetsPage& operator=(const SnippetsPage&) = delete;

    // T10b: the live palette is explicit. The default keeps the old
    // MainWindow call site compiling; MainWindow::DrawSnippetsPage passes
    // *current_palette_ (wired in the same commit, see docs/PROGRESS.md T10b).
    void Draw(float scale, const lwf::ui::Palette& palette = lwf::ui::kDarkPalette);

private:
    void DrawHeader(float scale, const lwf::ui::Palette& palette);
    void DrawToolbar(float scale, const lwf::ui::Palette& palette);
    void DrawWarnings(float scale, const lwf::ui::Palette& palette);
    void DrawRows(float scale, const lwf::ui::Palette& palette);

    SnippetStore& store_;
    std::string snippets_path_;
    std::function<void(const std::string&)> open_file_fn_;
    std::string status_message_;
    float status_until_ = -1.0f;
    char search_buffer_[256] = {};
    bool search_focus_pending_ = false;
};

}
