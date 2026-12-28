#include "ui/pages/InsightsPage.h"

#include "ui/theme/ThemePalette.h"
#include "ui/theme/ThemeStyle.h"
#include "ui/widgets/Widgets.h"

#include "imgui.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace lwf::ui::insights {

namespace {

// DECISION (T10d pattern): live palette on this page; custom draws read the
// explicit palette argument and widget calls pass it through. Each card
// inlines the hairline child chrome on palette.bg with palette.border
// hairlines (ImGuiChildFlags_Borders), matching T10a/T10b. The page shows
// the two averages, the dictation count, the top-apps list and the activity
// calendar - the removed category/streak data model leaves no stubs behind.
// The old page-local helpers (kStudioPalette/kDesktopEmpty/EndCard/...)
// were deleted with that model; the kept pieces are re-derived here on the
// live palette.
using lwf::ui::Color;
using lwf::ui::HeatColor;
using lwf::ui::Pack;
namespace studio_metrics = lwf::ui::studio_metrics;

void DrawDivider(float scale, const lwf::ui::Palette& palette) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    draw.AddLine(pos, ImVec2(pos.x + width, pos.y), Pack(palette.border), 1.0f * scale);
    ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));
}

void DrawLegend(float scale, const lwf::ui::Palette& palette) {
    const float cell = studio_metrics::activity_cell * scale;
    const float gap = studio_metrics::activity_gap * scale;
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::TextUnformatted("More");
    ImGui::PopFont();
    ImGui::SameLine(0.0f, studio_metrics::gap_micro * scale);
    const int levels[] = {4, 3, 2, 1};
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    for (int level : levels) {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(cell, cell));
        draw.AddRectFilled(pos, ImVec2(pos.x + cell, pos.y + cell), Pack(HeatColor(level)),
                           studio_metrics::activity_corner * scale);
        ImGui::SameLine(0.0f, gap);
    }
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::TextUnformatted("Less");
    ImGui::PopFont();
    ImGui::SameLine(0.0f, studio_metrics::gap_micro * scale);
    const ImVec2 empty_pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(cell, cell));
    draw.AddRectFilled(empty_pos, ImVec2(empty_pos.x + cell, empty_pos.y + cell),
                       Pack(palette.border), studio_metrics::activity_corner * scale);
}

// The old CategoryRow drawing (hairline icon circle + glyph + ProgressPill),
// palette-ized; the glyph rides studio_metrics::font_glyph_px (the 10px
// token the pre-port file froze as a literal).
void DrawAppRow(const char* pill_id, const AppRow& row, float scale,
                const lwf::ui::Palette& palette) {
    const ImVec2 row_pos = ImGui::GetCursorScreenPos();
    const float row_h = studio_metrics::progress_height * scale;
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    const ImVec2 icon_center(row_pos.x + 14.0f * scale, row_pos.y + row_h * 0.5f);
    draw.AddCircle(icon_center, 12.0f * scale, Pack(palette.border), 24, 1.0f * scale);
    const char glyph[2] = {AppGlyph(row.name), '\0'};
    ImGui::PushFont(nullptr, studio_metrics::font_glyph_px);
    const ImVec2 icon_size = ImGui::CalcTextSize(glyph);
    draw.AddText(ImVec2(icon_center.x - icon_size.x * 0.5f, icon_center.y - icon_size.y * 0.5f),
                 Pack(palette.accent), glyph);
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(row_pos.x + 32.0f * scale, row_pos.y));
    widgets::ProgressPill(pill_id, row.fraction, PillLabel(row).c_str(), scale, palette);
    // Trailing cursor restore (the ItemSpacing-compensated Dummy) - same
    // trick the pre-port rows used.
    ImGui::SetCursorScreenPos(
        ImVec2(row_pos.x, row_pos.y + row_h + 8.0f * scale - ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

// Every card opens with the same trio: big value, info button with tooltip,
// caps caption below - the chrome DrawStatCard set for the averages.
void DrawValueCaption(const char* info_id, const std::string& value, const char* caption,
                      const char* tooltip, float scale, const lwf::ui::Palette& palette) {
    ImGui::PushFont(nullptr, studio_metrics::font_page_title_px);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopFont();
    ImGui::SameLine(0.0f, studio_metrics::gap_inline * scale);
    widgets::IconButton(info_id, "i", scale, palette);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
    }
    ImGui::PushFont(nullptr, studio_metrics::font_caps_px);
    ImGui::TextColored(Color(palette.muted), "%s", caption);
    ImGui::PopFont();
}

}  // namespace

void InsightsPage::Draw(float scale, const lwf::ui::Palette& palette) {
    SyncIfStale();
    DrawHeader(scale, palette);
    DrawAveragesRow(scale, palette);
    // Honest empty: with no recorded dictations the averages read "-" and
    // the note under them is the whole page - the usage and activity cards
    // are skipped rather than showing fabricated rows or an empty grid.
    if (summary_.has_data) {
        DrawUsageActivityRow(scale, palette);
    }
}

void InsightsPage::DrawHeader(float scale, const lwf::ui::Palette& palette) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    ImGui::PushFont(nullptr, studio_metrics::font_page_title_px);
    draw.AddText(origin, Pack(palette.text), kPageTitle);
    const ImVec2 title_size = ImGui::CalcTextSize(kPageTitle);
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(
        ImVec2(origin.x, origin.y + title_size.y + studio_metrics::gap_block * scale));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void InsightsPage::DrawAveragesRow(float scale, const lwf::ui::Palette& palette) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float gap = studio_metrics::gap_block * scale;
    const float card_w = (avail - gap) * 0.5f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    float bottom = origin.y;
    ImGui::SetCursorScreenPos(origin);
    DrawStatCard("##insights_spoken", WpmLabel(summary_.spoken_wpm), kSpokenCaption, kSpokenTooltip,
                 card_w, scale, palette);
    bottom = std::max(bottom, ImGui::GetCursorScreenPos().y);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + card_w + gap, origin.y));
    DrawStatCard("##insights_written", WpmLabel(summary_.written_wpm), kWrittenCaption,
                 kWrittenTooltip, card_w, scale, palette);
    bottom = std::max(bottom, ImGui::GetCursorScreenPos().y);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, bottom + gap));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    if (!summary_.has_data) {
        ImGui::TextColored(Color(palette.muted), "%s", kEmptyHint);
    } else if (!summary_.spoken_wpm.has_value() || !summary_.written_wpm.has_value()) {
        ImGui::TextColored(Color(palette.muted), "%s", kFloorHint);
    }
    ImGui::PopFont();
}

void InsightsPage::DrawStatCard(const char* id, const std::string& value, const char* caption,
                                const char* tooltip, float width, float scale,
                                const lwf::ui::Palette& palette) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(palette.bg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, studio_metrics::radius_card * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(studio_metrics::gap_block * scale, studio_metrics::gap_block * scale));
    ImGui::BeginChild(id, ImVec2(width, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    DrawValueCaption((std::string(id) + "_info").c_str(), value, caption, tooltip, scale, palette);
    ImGui::EndChild();
}

void InsightsPage::DrawUsageActivityRow(float scale, const lwf::ui::Palette& palette) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float gap = studio_metrics::gap_block * scale;
    const float left_w = (avail - gap) * 0.55f;
    const float right_w = avail - gap - left_w;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    float bottom = origin.y;
    ImGui::SetCursorScreenPos(origin);
    DrawUsageCard(left_w, scale, palette);
    bottom = std::max(bottom, ImGui::GetCursorScreenPos().y);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + left_w + gap, origin.y));
    DrawActivityCard(right_w, scale, palette);
    bottom = std::max(bottom, ImGui::GetCursorScreenPos().y);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, bottom + gap));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void InsightsPage::DrawUsageCard(float width, float scale, const lwf::ui::Palette& palette) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(palette.bg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, studio_metrics::radius_card * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(studio_metrics::gap_block * scale, studio_metrics::gap_block * scale));
    ImGui::BeginChild("##insights_usage", ImVec2(width, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    DrawValueCaption("##insights_usage_info", std::to_string(summary_.total_dictations),
                     kDictationsCaption, kDictationsTooltip, scale, palette);
    DrawDivider(scale, palette);
    if (summary_.top_apps.empty()) {
        // Honest note: words exist but no app rows survive (a stats.json
        // written before the per-app map, or empty process names) - never
        // fabricated rows.
        ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
        ImGui::TextColored(Color(palette.muted), "%s", kNoAppsHint);
        ImGui::PopFont();
    } else {
        ImGui::PushFont(nullptr, studio_metrics::font_caps_px);
        ImGui::TextColored(Color(palette.muted), "%s", kTopAppsCaption);
        ImGui::PopFont();
        for (std::size_t i = 0; i < summary_.top_apps.size(); ++i) {
            const std::string pill_id = "##insights_app_" + std::to_string(i);
            DrawAppRow(pill_id.c_str(), summary_.top_apps[i], scale, palette);
        }
    }
    ImGui::EndChild();
}

void InsightsPage::DrawActivityCard(float width, float scale, const lwf::ui::Palette& palette) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(palette.bg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, studio_metrics::radius_card * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(studio_metrics::gap_block * scale, studio_metrics::gap_block * scale));
    ImGui::BeginChild("##insights_activity", ImVec2(width, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    DrawValueCaption("##insights_activity_info", std::to_string(summary_.activity.window_words),
                     kActivityCaption, kActivityTooltip, scale, palette);
    DrawDivider(scale, palette);
    if (summary_.activity.window_words <= 0) {
        // Honest note: dictations exist overall but none inside the window -
        // an all-zero grid would read as a bug, so say it instead.
        ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
        ImGui::TextColored(Color(palette.muted), "%s", kNoRecentHint);
        ImGui::PopFont();
    } else {
        // Levels were precomputed with core lwf::CalendarLevel; the grid
        // renders them verbatim via month_max = kCalendarLevelMax.
        widgets::ActivityGrid("##insights_grid", summary_.activity.levels, kCalendarLevelMax,
                              scale, palette);
        DrawLegend(scale, palette);
    }
    ImGui::EndChild();
}

}  // namespace lwf::ui::insights
