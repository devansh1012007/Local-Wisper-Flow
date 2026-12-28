#include "ui/pages/ProfilesPage.h"

#include "ui/theme/ThemePalette.h"
#include "ui/theme/ThemeStyle.h"
#include "ui/widgets/Widgets.h"

#include "imgui.h"

#include <cstddef>
#include <string>
#include <vector>

namespace lwf::ui::pages {

namespace {

using lwf::ui::Color;
using lwf::ui::Pack;

// Actual width the chord keycaps will occupy in a Row control slot:
// Keycap = text + 2 * 12px padding, gap_inline between keys (the same
// width math TransformsPage uses for its hotkey rows).
float ChordRowWidth(const std::vector<std::string>& tokens, float scale) {
    float width = 0.0f;
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const float text_w = ImGui::CalcTextSize(tokens[i].c_str()).x;
        width += text_w + 24.0f * scale;
        if (i + 1 < tokens.size()) {
            width += studio_metrics::gap_inline * scale;
        }
    }
    ImGui::PopFont();
    return width;
}

}  // namespace

void ProfilesPage::Draw(float scale, const lwf::ui::Palette& palette) {
    ImGui::PushFont(nullptr, studio_metrics::font_page_title_px);
    ImGui::TextUnformatted("Profiles");
    ImGui::PopFont();
    ImGui::SameLine(0.0f, studio_metrics::gap_block * scale);
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::TextDisabled("How dictation adapts to each app.");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));

    // Honest note where the in-app editor used to be: this is the spot that
    // carried the editing state ("Applies after restart." after
    // AssignCategory/SetEnabled + Save - all gone with the profile-category
    // model). The dropped category combo and per-profile enable toggle are
    // both covered here; the rows below are read-only.
    ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
    ImGui::TextDisabled(
        "Profiles are managed by editing app_profiles.json - the in-app "
        "editor was removed with the profile-category model.");
    if (!data_dir_.empty()) {
        const std::string where = ProfileFilePath(data_dir_);
        ImGui::TextDisabled("%s", where.c_str());
    }
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));

    // Read-only surface for the warnings Load() collects (a rule with an
    // invalid regex etc.): the core reports them but nothing else shows
    // them, and this is the page about the file they came from.
    const std::vector<std::string>& warnings = resolver_.Warnings();
    for (const std::string& warning : warnings) {
        ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
        ImGui::TextColored(Color(palette.err), "%s", warning.c_str());
        ImGui::PopFont();
    }
    if (!warnings.empty()) {
        ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap_section * scale));
    }

    const std::vector<std::string> names = ProfileNames(resolver_);
    if (!resolver_.Loaded() || names.empty()) {
        ImGui::PushFont(nullptr, studio_metrics::font_card_title_px);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList& draw = *ImGui::GetWindowDrawList();
        draw.AddText(ImVec2(pos.x, pos.y), Pack(palette.muted), "No profiles.");
        ImGui::Dummy(ImVec2(0.0f, studio_metrics::row_height * scale));
        ImGui::PopFont();
        return;
    }

    for (const std::string& name : names) {
        const AppProfile& profile = resolver_.ProfileByName(name);

        // Inspector row (the old category row): profile name and prompt
        // addendum on the left, the paste chord as read-only keycaps in the
        // control slot where the category combo used to be - AppProfile::
        // category is gone, paste_chord is a field that survived.
        {
            const std::string row_id = "##profile_" + name;
            const std::vector<std::string> tokens = PasteChordTokens(profile.paste_chord);
            lwf::ui::widgets::Row(row_id.c_str(), name.c_str(),
                                  profile.prompt_addendum.empty() ? "\xE2\x80\x94"
                                                                  : profile.prompt_addendum.c_str(),
                                  ChordRowWidth(tokens, scale), scale, palette);
            for (std::size_t i = 0; i < tokens.size(); ++i) {
                if (i > 0) {
                    ImGui::SameLine(0.0f, studio_metrics::gap_inline * scale);
                }
                lwf::ui::widgets::Keycap(tokens[i].c_str(), scale, palette);
            }
            lwf::ui::widgets::RowEnd(scale);
        }

        // Behavior row (the old "Enabled" toggle row): the flags that
        // survived the port, read-only, in the toggle's slot. Enable /
        // disable itself was dropped with the editing API - per-rule
        // disabled flags live in app_profiles.json and stay core-private,
        // so the page cannot and does not pretend to show them.
        {
            const std::string row_id = "##profile_behavior_" + name;
            const std::string summary = BehaviorSummary(profile);
            ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
            const ImVec2 text_size = ImGui::CalcTextSize(summary.c_str());
            ImGui::PopFont();
            lwf::ui::widgets::Row(row_id.c_str(), "Behavior", nullptr, text_size.x, scale,
                                  palette);
            const ImVec2 slot = ImGui::GetCursorScreenPos();
            const float band_h = studio_metrics::hit_size * scale;
            ImGui::PushFont(nullptr, studio_metrics::font_helper_px);
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(slot.x, slot.y + (band_h - text_size.y) * 0.5f),
                Pack(palette.muted), summary.c_str());
            ImGui::PopFont();
            lwf::ui::widgets::RowEnd(scale);
        }

        // hairline separator
        {
            const ImVec2 sep = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddLine(
                sep, ImVec2(sep.x + ImGui::GetContentRegionAvail().x, sep.y),
                Pack(palette.border), 1.0f * scale);
        }
        ImGui::Dummy(ImVec2(0.0f, studio_metrics::gap * scale));
    }
}

}  // namespace lwf::ui::pages
