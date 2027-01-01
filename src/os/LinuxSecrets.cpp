#include "os/LinuxSecrets.h"

#include "core/AtomicFile.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace lwf::secrets {
namespace {

std::string TrimAscii(const std::string& input) {
    const std::size_t first = input.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = input.find_last_not_of(" \t\r\n");
    return input.substr(first, last - first + 1);
}

bool IsValidEnvName(const std::string& name) {
    if (name.empty()) {
        return false;
    }
    for (unsigned char ch : name) {
        const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string SanitizeValue(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (char ch : value) {
        if (ch == '\r' || ch == '\n') {
            continue;
        }
        out.push_back(ch);
    }
    return TrimAscii(out);
}

}  // namespace

const std::vector<ApiKeySpec>& KnownApiKeys() {
    static const std::vector<ApiKeySpec> kSpecs = {
        {"GNANI_API_KEY", "Gnani STT API Key", "gnani"},
        {"ELEVENLABS_API_KEY", "ElevenLabs STT API Key", "elevenlabs"},
        {"META_MODEL_API_KEY", "Muse STT API Key", "muse"},
        {"OPENROUTER_API_KEY", "OpenRouter LLM API Key", "openrouter"},
    };
    return kSpecs;
}

std::string SecretsPath(const std::string& data_dir) {
    if (data_dir.empty()) {
        return "secrets.env";
    }
    if (data_dir.back() == '/' || data_dir.back() == '\\') {
        return data_dir + "secrets.env";
    }
#ifdef _WIN32
    return data_dir + "\\secrets.env";
#else
    return data_dir + "/secrets.env";
#endif
}

std::vector<std::pair<std::string, std::string>> ParseSecretsContent(const std::string& content) {
    std::vector<std::pair<std::string, std::string>> entries;
    std::istringstream stream(content);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string trimmed = TrimAscii(line);
        if (trimmed.empty() || trimmed[0] == '#') {
            continue;
        }
        const std::size_t eq = trimmed.find('=');
        if (eq == std::string::npos || eq == 0) {
            continue;
        }
        std::string key = TrimAscii(trimmed.substr(0, eq));
        std::string val = TrimAscii(trimmed.substr(eq + 1));
        if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') ||
                                (val.front() == '\'' && val.back() == '\''))) {
            val = val.substr(1, val.size() - 2);
        }
        if (!IsValidEnvName(key) || val.empty()) {
            continue;
        }
        bool updated = false;
        for (auto& existing : entries) {
            if (existing.first == key) {
                existing.second = val;
                updated = true;
                break;
            }
        }
        if (!updated) {
            entries.emplace_back(std::move(key), std::move(val));
        }
    }
    return entries;
}

std::string SerializeSecretsContent(
    const std::vector<std::pair<std::string, std::string>>& entries) {
    std::ostringstream out;
    out << "# Local WisperFlow API keys (managed by TUI; mode 0600)\n";
    for (const auto& entry : entries) {
        if (!IsValidEnvName(entry.first)) {
            continue;
        }
        const std::string clean = SanitizeValue(entry.second);
        if (clean.empty()) {
            continue;
        }
        out << entry.first << "=" << clean << "\n";
    }
    return out.str();
}

std::string ReadStoredSecret(const std::string& env_name, const std::string& secrets_path) {
    if (!IsValidEnvName(env_name) || secrets_path.empty()) {
        return {};
    }
    std::ifstream in(secrets_path);
    if (!in.is_open()) {
        return {};
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    for (const auto& entry : ParseSecretsContent(buffer.str())) {
        if (entry.first == env_name) {
            return entry.second;
        }
    }
    return {};
}

std::string ResolveSecret(const std::string& env_name, const std::string& secrets_path) {
    if (!IsValidEnvName(env_name)) {
        return {};
    }
    if (const char* env_val = std::getenv(env_name.c_str())) {
        if (env_val[0] != '\0') {
            return std::string(env_val);
        }
    }
    return ReadStoredSecret(env_name, secrets_path);
}

bool HasSecret(const std::string& env_name, const std::string& secrets_path) {
    return !ResolveSecret(env_name, secrets_path).empty();
}

bool SaveSecret(const std::string& env_name, const std::string& value,
                const std::string& secrets_path) {
    if (!IsValidEnvName(env_name) || secrets_path.empty()) {
        return false;
    }
    std::vector<std::pair<std::string, std::string>> entries;
    {
        std::ifstream in(secrets_path);
        if (in.is_open()) {
            std::ostringstream buffer;
            buffer << in.rdbuf();
            entries = ParseSecretsContent(buffer.str());
        }
    }

    const std::string clean = SanitizeValue(value);
    auto it = std::find_if(entries.begin(), entries.end(),
                           [&](const auto& item) { return item.first == env_name; });
    if (clean.empty()) {
        if (it != entries.end()) {
            entries.erase(it);
        }
    } else if (it != entries.end()) {
        it->second = clean;
    } else {
        entries.emplace_back(env_name, clean);
    }

    std::error_code ec;
    const std::filesystem::path p(secrets_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    const std::string body = SerializeSecretsContent(entries);
    if (!lwf::WriteAtomic(secrets_path, body)) {
        return false;
    }
#ifndef _WIN32
    ::chmod(secrets_path.c_str(), 0600);
#endif
    return true;
}

std::string MaskSecret(const std::string& value) {
    const std::string clean = SanitizeValue(value);
    if (clean.empty()) {
        return "(not set)";
    }
    if (clean.size() <= 4) {
        return "set (****)";
    }
    return "set (****" + clean.substr(clean.size() - 4) + ")";
}

}  // namespace lwf::secrets
