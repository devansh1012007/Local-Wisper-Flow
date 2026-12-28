#pragma once

#include "core/AppContextResolver.h"
#include "ui/theme/ThemePalette.h"

#include <string>
#include <vector>

namespace lwf::ui::pages {

// KINK-10 port: the resolver's editing API (ListProfiles, CategoryNames,
// AssignCategory, ProfileEnabled, SetEnabled, Save) went away with the
// profile-category model - app_profiles.json is file-managed now and
// profiles no longer carry a category. The page is a read-only inspector:
// ProfileNames() (the one enumeration getter the core still owns) feeds
// the list, ProfileByName() the rows. The helpers below stay pure (no
// ImGui) so they keep the header unit-testable, like the sibling pages.

// The profile set, sorted. The core sorts the map keys; the free function
// stays as the page-side seam callers and tests already share.
inline std::vector<std::string> ProfileNames(const AppContextResolver& resolver) {
    return resolver.ProfileNames();
}

// Paste chord ("ctrl+shift+v") split into per-key tokens for the Keycap
// row; a chord with no '+' stays whole ("f6" -> {"f6"}), an empty chord
// yields no tokens (nothing drawn).
inline std::vector<std::string> PasteChordTokens(const std::string& chord) {
    std::vector<std::string> tokens;
    std::string::size_type start = 0;
    while (start < chord.size()) {
        const std::string::size_type plus = chord.find('+', start);
        const std::string::size_type end =
            plus == std::string::npos ? chord.size() : plus;
        if (end > start) {
            tokens.push_back(chord.substr(start, end - start));
        }
        if (plus == std::string::npos) {
            break;
        }
        start = plus + 1;
    }
    return tokens;
}

// Read-only summary of the AppProfile flags that survived the port
// (category did not) for the behavior row's control slot.
inline std::string BehaviorSummary(const AppProfile& profile) {
    std::string summary = profile.casual ? "casual tone" : "formal tone";
    summary += profile.trailing_period ? ", trailing period" : ", no trailing period";
    summary += profile.use_llm ? ", llm cleanup" : ", no llm cleanup";
    return summary;
}

// Where the managed file lives, for the honest note; joins a path
// separator only when data_dir does not already end with one.
inline std::string ProfileFilePath(const std::string& data_dir) {
    if (data_dir.empty()) {
        return "app_profiles.json";
    }
    const char last = data_dir.back();
    const bool needs_sep = last != '\\' && last != '/';
    return data_dir + (needs_sep ? "\\" : "") + "app_profiles.json";
}

class ProfilesPage {
public:
    // KINK-10 port: the page is read-only, so the resolver reference is
    // const now. The old ctor also took SettingsStore& (never used by the
    // page) and a mutable resolver (AssignCategory/SetEnabled/Save are gone
    // with the editing API); data_dir only feeds the honest note that
    // points at app_profiles.json.
    ProfilesPage(const AppContextResolver& resolver, const std::string& data_dir)
        : resolver_(resolver), data_dir_(data_dir) {}

    ProfilesPage(const ProfilesPage&) = delete;
    ProfilesPage& operator=(const ProfilesPage&) = delete;

    void Draw(float scale, const lwf::ui::Palette& palette = lwf::ui::kDarkPalette);

private:
    const AppContextResolver& resolver_;
    std::string data_dir_;
};

}  // namespace lwf::ui::pages
