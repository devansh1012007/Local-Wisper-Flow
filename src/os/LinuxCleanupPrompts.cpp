#include "os/LinuxCleanupPrompts.h"

#include "core/AtomicFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace lwf::prompts {
namespace {

constexpr std::size_t kMaxNameChars = 64;
constexpr std::size_t kMaxPromptChars = 2000;

std::string Trim(const std::string& text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

std::string Slugify(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool prev_dash = false;
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) != 0) {
            out.push_back(static_cast<char>(std::tolower(u)));
            prev_dash = false;
        } else if (!out.empty() && !prev_dash) {
            out.push_back('_');
            prev_dash = true;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    if (out.empty()) {
        out = "custom";
    }
    if (out.size() > 32) {
        out.resize(32);
    }
    return out;
}

bool IdExists(const CleanupPromptStore& store, const std::string& id) {
    for (const auto& entry : BuiltInPrompts()) {
        if (entry.id == id) {
            return true;
        }
    }
    for (const auto& entry : store.custom) {
        if (entry.id == id) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::string PromptsPath(const std::string& data_dir) {
    if (data_dir.empty()) {
        return "cleanup_prompts.json";
    }
    if (data_dir.back() == '/') {
        return data_dir + "cleanup_prompts.json";
    }
    return data_dir + "/cleanup_prompts.json";
}

std::vector<CleanupPromptEntry> BuiltInPrompts() {
    return {
        {"default", "Default (Grammar & Punctuation)", "", true},
        {"concise",
         "Concise",
         "Make the text concise and direct. Remove filler words and repetition while preserving "
         "the original meaning.",
         true},
        {"formal",
         "Formal / Professional",
         "Rewrite in a clear, polished, professional tone suitable for emails and documents.",
         true},
        {"bullets",
         "Bullet Points",
         "Format the dictated text as concise bullet points when it contains multiple items or "
         "steps.",
         true},
        {"technical",
         "Code / Technical",
         "Preserve technical terms, identifiers, flags, commands, and file paths verbatim. Keep "
         "sentences crisp.",
         true},
    };
}

std::vector<CleanupPromptEntry> AllPrompts(const CleanupPromptStore& store) {
    std::vector<CleanupPromptEntry> all = BuiltInPrompts();
    all.insert(all.end(), store.custom.begin(), store.custom.end());
    return all;
}

CleanupPromptStore ParsePromptsJson(const std::string& content) {
    CleanupPromptStore store;
    if (Trim(content).empty()) {
        return store;
    }
    try {
        const nlohmann::json doc = nlohmann::json::parse(content);
        if (!doc.is_object()) {
            return store;
        }
        if (doc.contains("custom") && doc["custom"].is_array()) {
            for (const auto& item : doc["custom"]) {
                if (!item.is_object()) {
                    continue;
                }
                const std::string id = Trim(item.value("id", std::string{}));
                const std::string name = Trim(item.value("name", std::string{}));
                const std::string prompt = Trim(item.value("prompt", std::string{}));
                if (id.empty() || prompt.empty() || IdExists(store, id)) {
                    continue;
                }
                CleanupPromptEntry entry;
                entry.id = id;
                entry.name = name.empty() ? id : name;
                entry.prompt = prompt;
                entry.built_in = false;
                store.custom.push_back(std::move(entry));
            }
        }
        const std::string active = Trim(doc.value("active_id", std::string{"default"}));
        if (!active.empty() && IdExists(store, active)) {
            store.active_id = active;
        }
    } catch (...) {
        return CleanupPromptStore{};
    }
    return store;
}

std::string SerializePromptsJson(const CleanupPromptStore& store) {
    nlohmann::json doc;
    doc["schema_version"] = 1;
    doc["active_id"] = store.active_id.empty() ? "default" : store.active_id;
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& entry : store.custom) {
        if (entry.built_in || entry.id.empty() || entry.prompt.empty()) {
            continue;
        }
        arr.push_back({
            {"id", entry.id},
            {"name", entry.name},
            {"prompt", entry.prompt},
        });
    }
    doc["custom"] = std::move(arr);
    return doc.dump(2) + "\n";
}

CleanupPromptStore LoadPrompts(const std::string& data_dir) {
    std::ifstream in(PromptsPath(data_dir), std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return CleanupPromptStore{};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ParsePromptsJson(ss.str());
}

bool SavePrompts(const std::string& data_dir, const CleanupPromptStore& store,
                 std::string& error) {
    error.clear();
    const std::string path = PromptsPath(data_dir);
    std::error_code ec;
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    const std::string content = SerializePromptsJson(store);
    if (!lwf::WriteAtomic(path, content)) {
        if (error.empty()) {
            error = "failed to write " + path;
        }
        return false;
    }
#ifndef _WIN32
    ::chmod(path.c_str(), 0600);
#endif
    return true;
}

std::string ActivePromptText(const CleanupPromptStore& store) {
    for (const auto& entry : AllPrompts(store)) {
        if (entry.id == store.active_id) {
            return entry.prompt;
        }
    }
    return {};
}

std::string ActivePromptName(const CleanupPromptStore& store) {
    for (const auto& entry : AllPrompts(store)) {
        if (entry.id == store.active_id) {
            return entry.name;
        }
    }
    return "Default (Grammar & Punctuation)";
}

std::string AddCustomPrompt(CleanupPromptStore& store, const std::string& name,
                            const std::string& prompt, std::string& error) {
    error.clear();
    const std::string trimmed_prompt = Trim(prompt);
    if (trimmed_prompt.empty()) {
        error = "prompt text cannot be empty";
        return {};
    }
    if (trimmed_prompt.size() > kMaxPromptChars) {
        error = "prompt text exceeds " + std::to_string(kMaxPromptChars) + " characters";
        return {};
    }
    std::string trimmed_name = Trim(name);
    if (trimmed_name.empty()) {
        trimmed_name = "Custom " + std::to_string(store.custom.size() + 1);
    }
    if (trimmed_name.size() > kMaxNameChars) {
        trimmed_name.resize(kMaxNameChars);
    }
    const std::string base_id = "custom_" + Slugify(trimmed_name);
    std::string id = base_id;
    int suffix = 2;
    while (IdExists(store, id)) {
        id = base_id + "_" + std::to_string(suffix++);
    }
    CleanupPromptEntry entry;
    entry.id = id;
    entry.name = std::move(trimmed_name);
    entry.prompt = trimmed_prompt;
    entry.built_in = false;
    store.custom.push_back(std::move(entry));
    store.active_id = id;
    return id;
}

bool UpdateCustomPrompt(CleanupPromptStore& store, const std::string& id,
                        const std::string& prompt, std::string& error) {
    error.clear();
    const std::string trimmed_prompt = Trim(prompt);
    if (trimmed_prompt.empty()) {
        error = "prompt text cannot be empty";
        return false;
    }
    if (trimmed_prompt.size() > kMaxPromptChars) {
        error = "prompt text exceeds " + std::to_string(kMaxPromptChars) + " characters";
        return false;
    }
    for (auto& entry : store.custom) {
        if (entry.id == id) {
            entry.prompt = trimmed_prompt;
            return true;
        }
    }
    error = "only custom prompts can be edited";
    return false;
}

bool DeleteCustomPrompt(CleanupPromptStore& store, const std::string& id,
                        std::string& error) {
    error.clear();
    const auto it = std::find_if(store.custom.begin(), store.custom.end(),
                                 [&](const CleanupPromptEntry& e) { return e.id == id; });
    if (it == store.custom.end()) {
        error = "only custom prompts can be deleted";
        return false;
    }
    store.custom.erase(it);
    if (store.active_id == id) {
        store.active_id = "default";
    }
    return true;
}

bool SetActivePrompt(CleanupPromptStore& store, const std::string& id,
                     std::string& error) {
    error.clear();
    if (!IdExists(store, id)) {
        error = "unknown cleanup prompt id: " + id;
        return false;
    }
    store.active_id = id;
    return true;
}

}  // namespace lwf::prompts
