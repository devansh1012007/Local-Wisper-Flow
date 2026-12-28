#include "ui/pages/SnippetsPage.h"

#include "ui/theme/ThemePalette.h"
#include "ui/theme/ThemeStyle.h"

#include "imgui.h"

#include <cstddef>
#include <string>
#include <vector>

namespace lwf::ui::pages {

namespace {

using lwf::ui::Color;
using lwf::ui::Pack;

// Control design width (the kSearchWidth hoist mirrors DictionaryPage.cpp;
// not a spacing token).
constexpr float kSearchWidth = 240.0f;
constexpr float kRowTextPadding = 16.0f;

std::string TruncateToWidth(const std::string& text, float max_width, float scale) {
    if (max_width <= 0.0f) {
        return "...";
    }
    ImGui::PushFont(nullptr, studio_metrics::font_card_title_px);
    const float full_w = ImGui::CalcTextSize(text.c_str()).x;
    if (full_w <= max_width) {
        ImGui::PopFont();
        return text;
    }
    const float ellipsis_w = ImGui::CalcTextSize("...").x;
    const float budget = max_width - ellipsis_w;
    if (budget <= 0.0f) {
        ImGui::PopFont();
        return "...";
    }
    std::vector<std::size_t> code_point_ends;
    code_point_ends.reserve(64);
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char u = static_cast<unsigned char>(text[i]);
        if ((u & 0xC0) != 0x80) {
            code_point_ends.push_back(i + 1);
        }
    }
    if (!code_point_ends.empty() && code_point_ends.back() != text.size()) {
        code_point_ends.push_back(text.size());
    }
    std::size_t best_bytes = 0;
    if (!code_point_ends.empty()) {
        std::size_t lo = 0;
        std::size_t hi = code_point_ends.size();
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            const std::size_t bytes = code_point_ends[mid];
            const float w = ImGui::CalcTextSize(text.data(), text.data() + bytes).x;
            if (w <= budget) {
                best_bytes = bytes;
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
    }
    (void)scale;
    ImGui::PopFont();
    return text.substr(0, best_bytes) + "...";
}

}  // namespace

void SnippetsPage::Draw(float scale, const lwf::ui::Palette& palette) {
    DrawHeader(scale, palette);
    DrawToolbar(scale, palette);
    DrawWarnings(scale, palette);
    DrawRows(scale, palette);
}

void SnippetsPage::DrawHeader(float scale, const lwf::ui::Palette& palette) {
    ImGui::PushFont(nullptr, studio_metrics::font_page_title_px);
    ImGui::TextUnformatted("Snippets");
    ImGui::PopFont();
    ImGui::SameLine(0.0f, studio_metrics::gap_block * scale);
    // KINK-10 port: where the "Add new snippet" button (and the per-row
    // edit/delete buttons) were — editing left the core, so the honest note
    // names where snippets are managed now.
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::TextColored(Color(palette.muted), "%s", kSnippetsManagedCopy);
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));
}

void SnippetsPage::DrawToolbar(float scale, const lwf::ui::Palette& palette) {
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_F)) {
        search_focus_pending_ = true;
    }
    if (search_focus_pending_) {
        ImGui::SetKeyboardFocusHere();
        search_focus_pending_ = false;
    }
    ImGui::SetNextItemWidth(kSearchWidth * scale);
    ImGui::InputTextWithHint("##snippets_search", "Search", search_buffer_,
                             sizeof(search_buffer_));
    ImGui::SameLine(0.0f, studio_metrics::gap_inline * scale);
    // KINK-10 port: where a match-mode control would be — the store has no
    // mode getter and SetMode has no persistence, so the note points at the
    // snippet_mode setting the wiring applies when the store loads.
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::TextColored(Color(palette.muted), "%s", kSnippetsModeCopy);
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));
}

void SnippetsPage::DrawWarnings(float scale, const lwf::ui::Palette& palette) {
    if (store_.Warnings().empty()) {
        return;
    }
    // The store's load-time diagnostics (skipped entries, over-limit
    // expansions, corrupt-file quarantine) — the page is the read-only
    // surface for them.
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::PushTextWrapPos(ImGui::GetWindowWidth() - 24.0f * scale);
    for (const std::string& warning : store_.Warnings()) {
        ImGui::TextColored(Color(palette.warn), "%s", warning.c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));
}

void SnippetsPage::DrawRows(float scale, const lwf::ui::Palette& palette) {
    const std::string search(search_buffer_);
    const std::vector<SnippetStore::Entry> rows = VisibleEntries(store_, search);
    // T10b ruled rows: the list sits on the window background and rows are
    // separated by 1 px hairlines (current palette border); the scrollable
    // BeginChild stays because the list exceeds the window height.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(palette.bg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, studio_metrics::radius_row * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##snippets_rows", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (rows.empty()) {
        // Mirrors DictionaryPage/HistoryPage: the list always says WHY it is
        // empty — not loaded, nothing on file yet, or a search with no match.
        ImGui::PushFont(nullptr, studio_metrics::font_card_title_px);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList& draw = *ImGui::GetWindowDrawList();
        const char* empty_text =
            !store_.Loaded() ? kSnippetsNotLoadedCopy
                            : (search.empty() ? kSnippetsEmptyCopy : kSnippetsNoMatchCopy);
        const ImVec2 text_size = ImGui::CalcTextSize(empty_text);
        draw.AddText(ImVec2(pos.x + kRowTextPadding * scale,
                            pos.y + (studio_metrics::row_height * scale - text_size.y) * 0.5f),
                     Pack(palette.muted), empty_text);
        ImGui::Dummy(ImVec2(0.0f, studio_metrics::row_height * scale));
        ImGui::PopFont();
    } else {
        ImDrawList& draw = *ImGui::GetWindowDrawList();
        const float width = ImGui::GetContentRegionAvail().x;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const SnippetStore::Entry& entry = rows[i];
            if (i > 0) {
                const ImVec2 sep = ImGui::GetCursorScreenPos();
                draw.AddLine(ImVec2(sep.x, sep.y), ImVec2(sep.x + width, sep.y),
                             Pack(palette.border), 1.0f * scale);
            }
            const float row_h = studio_metrics::row_height * scale;
            // KINK-10 port: rows key by index (Entry::id left the core with
            // the editing API). The press does nothing — the row keeps its
            // hover/focus chrome for read-only browsing.
            const std::string row_id = std::string("##snippets_row_") + std::to_string(i);
            ImGui::InvisibleButton(row_id.c_str(), ImVec2(0.0f, row_h),
                                   ImGuiButtonFlags_EnableNav | ImGuiButtonFlags_AllowOverlap);
            const ImVec2 row_min = ImGui::GetItemRectMin();
            const ImVec2 row_max = ImGui::GetItemRectMax();
            if (ImGui::IsItemHovered()) {
                draw.AddRectFilled(row_min, row_max, Pack(palette.border, 0.35f),
                                   studio_metrics::radius_row * scale);
            }
            if (ImGui::IsItemFocused()) {
                draw.AddRect(ImVec2(row_min.x - 2.0f * scale, row_min.y - 2.0f * scale),
                             ImVec2(row_max.x + 2.0f * scale, row_max.y + 2.0f * scale),
                             Pack(palette.accent), 4.0f * scale, 0, 2.0f * scale);
            }
            ImGui::PushFont(nullptr, studio_metrics::font_card_title_px);
            ImDrawList& row_draw = *ImGui::GetWindowDrawList();
            const std::string shown = TruncateToWidth(RowText(entry),
                                                      width - kRowTextPadding * scale, scale);
            row_draw.AddText(ImVec2(row_min.x + kRowTextPadding * scale,
                                    row_min.y + (row_h - ImGui::CalcTextSize(shown.c_str()).y) * 0.5f),
                             Pack(palette.text), shown.c_str());
            ImGui::PopFont();
        }
    }
    ImGui::EndChild();
}

}
