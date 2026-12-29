#pragma once

#include "core/IActiveWindow.h"

#include <string>
#include <unordered_map>
#include <vector>

// Issue #87: AppProfile::newline_policy values. "keep" (the default)
// delivers line breaks as text; "join" replaces them with spaces so the
// dictation arrives as a single line (for terminals that would run each
// pasted line, or apps that treat a pasted line break as Enter).
inline constexpr const char* kNewlinePolicyKeep = "keep";
inline constexpr const char* kNewlinePolicyJoin = "join";

struct AppProfile {
    std::string name;
    std::string prompt_addendum;
    bool casual = false;
    bool trailing_period = true;
    bool use_llm = true;
    std::string paste_chord = "ctrl+v";
    std::string newline_policy = kNewlinePolicyKeep;
};

class AppContextResolver {
public:
    bool Load(const std::string& path);
    void UseBuiltInProfiles();

    const AppProfile& Resolve(const std::string& process_name,
                              const std::string& window_title) const;
    const AppProfile& ProfileByName(const std::string& name) const;
    std::vector<std::string> ProfileNames() const;
    const std::vector<std::string>& Warnings() const;
    bool Loaded() const;

    static std::string BuildCleanupPrompt(const std::string& base, const AppProfile& profile);

private:
    struct Rule {
        std::string process_regex;
        std::string title_contains;
        std::string title_regex;
        std::string profile;
        bool disabled = false;
    };

    std::vector<Rule> rules_;
    std::unordered_map<std::string, AppProfile> profiles_;
    std::vector<std::string> warnings_;
    bool loaded_ = false;
};
