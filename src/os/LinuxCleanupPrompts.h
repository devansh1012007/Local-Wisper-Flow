#pragma once

#include <string>
#include <vector>

namespace lwf::prompts {

struct CleanupPromptEntry {
    std::string id;
    std::string name;
    std::string prompt;
    bool built_in = false;
};

struct CleanupPromptStore {
    std::string active_id = "default";
    std::vector<CleanupPromptEntry> custom;
};

// Path to the user's cleanup prompts file under <data_dir>.
std::string PromptsPath(const std::string& data_dir);

// Built-in cleanup prompt modes (always available, read-only).
std::vector<CleanupPromptEntry> BuiltInPrompts();

// Returns built-in modes followed by user-defined custom prompts.
std::vector<CleanupPromptEntry> AllPrompts(const CleanupPromptStore& store);

// Pure JSON parse/serialize helpers (testable without touching the filesystem).
CleanupPromptStore ParsePromptsJson(const std::string& content);
std::string SerializePromptsJson(const CleanupPromptStore& store);

// Loads <data_dir>/cleanup_prompts.json. Missing or invalid files fall back
// cleanly to the built-in default mode.
CleanupPromptStore LoadPrompts(const std::string& data_dir);

// Atomically writes <data_dir>/cleanup_prompts.json (0600 permissions).
bool SavePrompts(const std::string& data_dir, const CleanupPromptStore& store,
                 std::string& error);

// Returns the active prompt text (empty for the built-in "default" mode).
std::string ActivePromptText(const CleanupPromptStore& store);

// Returns the display name of the active prompt mode.
std::string ActivePromptName(const CleanupPromptStore& store);

// Adds a new custom prompt (generating a unique id), sets it active, and
// returns its id. Empty prompt text fails with an error message.
std::string AddCustomPrompt(CleanupPromptStore& store, const std::string& name,
                            const std::string& prompt, std::string& error);

// Updates an existing custom prompt's text by id. Built-in entries cannot be
// modified.
bool UpdateCustomPrompt(CleanupPromptStore& store, const std::string& id,
                        const std::string& prompt, std::string& error);

// Deletes a custom prompt by id (built-in entries cannot be deleted). If the
// deleted prompt was active, active_id resets to "default".
bool DeleteCustomPrompt(CleanupPromptStore& store, const std::string& id,
                        std::string& error);

// Sets active_id if it matches a built-in or custom prompt id.
bool SetActivePrompt(CleanupPromptStore& store, const std::string& id,
                     std::string& error);

}  // namespace lwf::prompts
