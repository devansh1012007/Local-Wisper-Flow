#include "core/SettingsUiModel.h"
#include "core/Languages.h"
#include "core/SettingsStore.h"

#include <algorithm>
#include <set>

namespace SettingsUiModel {

SettingDiff ClassifyDiff(const SettingsStore& before, const SettingsStore& after) {
    SettingDiff diff;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        const std::string key = entry.key;
        bool changed = false;
        switch (entry.type) {
            case SettingsStore::Type::Int:
                changed = before.GetInt(key) != after.GetInt(key);
                break;
            case SettingsStore::Type::Double:
                changed = before.GetDouble(key) != after.GetDouble(key);
                break;
            case SettingsStore::Type::Bool:
                changed = before.GetBool(key) != after.GetBool(key);
                break;
            case SettingsStore::Type::String:
                changed = before.GetString(key) != after.GetString(key);
                break;
        }
        if (!changed) {
            continue;
        }
        if (entry.hot_apply) {
            diff.hot_keys.push_back(key);
        } else {
            diff.restart_keys.push_back(key);
        }
    }
    return diff;
}

std::string ValidateInt(const std::string& key, int value, int min_value, int max_value) {
    if (value < min_value || value > max_value) {
        return key + " must be between " + std::to_string(min_value) + " and " +
               std::to_string(max_value);
    }
    return {};
}

std::string ValidateModelPath(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    if (path.size() > 500) {
        return "model path is too long";
    }
    return {};
}

std::string ValidateLanguage(const std::string& code) {
    if (!Languages::IsSupported(code)) {
        return "unsupported language code: " + code;
    }
    return {};
}

int MatchMicDeviceIndex(const std::vector<std::string>& devices,
                        const std::string& configured_name) {
    if (configured_name.empty()) {
        return 0;
    }
    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (devices[i] == configured_name) {
            return static_cast<int>(i + 1);
        }
    }
    return 0;
}

void DictionaryEditorModel::AddWord(std::string value) {
    if (!value.empty()) {
        words.push_back({std::move(value)});
    }
}

void DictionaryEditorModel::RemoveWord(std::size_t index) {
    if (index < words.size()) {
        words.erase(words.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

void DictionaryEditorModel::AddReplacement(std::string from, std::string to) {
    if (!from.empty() && !to.empty()) {
        replacements.push_back({std::move(from), std::move(to)});
    }
}

void DictionaryEditorModel::RemoveReplacement(std::size_t index) {
    if (index < replacements.size()) {
        replacements.erase(replacements.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

namespace {
std::string FoldAsciiLower(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}
}  // namespace

std::size_t DictionaryEditorModel::Dedupe() {
    const std::size_t before = words.size() + replacements.size();
    std::set<std::string> seen_words;
    words.erase(std::remove_if(words.begin(), words.end(),
                               [&seen_words](const Word& word) {
                                   return !seen_words.insert(FoldAsciiLower(word.value)).second;
                               }),
                words.end());
    // Dedupe replacements by normalized 'from' so conflicting targets for the
    // same source phrase cannot both survive.
    std::set<std::string> seen_from;
    replacements.erase(std::remove_if(replacements.begin(), replacements.end(),
                                      [&seen_from](const Replacement& r) {
                                          return !seen_from.insert(FoldAsciiLower(r.from)).second;
                                      }),
                       replacements.end());
    return before - (words.size() + replacements.size());
}

void SnippetEditorModel::Add(std::string trigger, std::string expansion) {
    if (!trigger.empty()) {
        rows.push_back({std::move(trigger), std::move(expansion)});
    }
}

void SnippetEditorModel::Remove(std::size_t index) {
    if (index < rows.size()) {
        rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

std::size_t SnippetEditorModel::Dedupe() {
    const std::size_t before = rows.size();
    std::set<std::string> seen;
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&seen](const Row& row) {
                                  return !seen.insert(FoldAsciiLower(row.trigger)).second;
                              }),
               rows.end());
    return before - rows.size();
}

bool SnippetEditorModel::Valid(std::string& error) const {
    for (const Row& row : rows) {
        if (row.trigger.empty()) {
            error = "snippet trigger cannot be empty";
            return false;
        }
        if (row.expansion.size() > 4000) {
            error = "snippet '" + row.trigger + "' expansion exceeds 4000 characters";
            return false;
        }
    }
    return true;
}

}
