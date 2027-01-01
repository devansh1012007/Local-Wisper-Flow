#pragma once

#include <string>
#include <vector>

namespace lwf::secrets {

struct ApiKeySpec {
    std::string env_name;
    std::string label;
    std::string provider_hint;
};

// Known cloud STT / LLM API keys manageable from the TUI without editing
// config.json or shell profiles.
const std::vector<ApiKeySpec>& KnownApiKeys();

// Path to the owner-only (0600) secrets file inside the app data directory.
std::string SecretsPath(const std::string& data_dir);

// Parse a KEY=VALUE secrets.env body into key/value pairs (pure helper).
std::vector<std::pair<std::string, std::string>> ParseSecretsContent(const std::string& content);

// Serialize key/value pairs back to KEY=VALUE lines (pure helper).
std::string SerializeSecretsContent(
    const std::vector<std::pair<std::string, std::string>>& entries);

// Read a secret from <secrets_path> only (ignoring process environment).
std::string ReadStoredSecret(const std::string& env_name, const std::string& secrets_path);

// Resolve a secret: process environment wins when non-empty, otherwise falls
// back to <secrets_path>.
std::string ResolveSecret(const std::string& env_name, const std::string& secrets_path);

// True when ResolveSecret returns a non-empty value.
bool HasSecret(const std::string& env_name, const std::string& secrets_path);

// Atomically save (or, when value is empty, delete) env_name in secrets_path
// with owner-only 0600 permissions. Never touches config.json.
bool SaveSecret(const std::string& env_name, const std::string& value,
                const std::string& secrets_path);

// Masked display string for the TUI (never reveals the full key).
std::string MaskSecret(const std::string& value);

}  // namespace lwf::secrets
