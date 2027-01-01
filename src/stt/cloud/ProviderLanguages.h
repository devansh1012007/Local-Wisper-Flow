#pragma once

#include "stt/cloud/IHttpTransport.h"

#include <string>
#include <vector>

namespace lwf::stt {

struct LanguageOption {
    std::string code;   // persisted setting value (e.g. "auto", "indic-auto", "en", "hi-IN")
    std::string label;  // human-readable display name (e.g. "English", "Hindi (India)")
};

struct ProviderLanguageList {
    std::string provider;                 // normalized: "local", "gnani", "elevenlabs", "muse"
    std::string settings_key;             // "whisper_language" for local, "stt_language" for cloud
    std::vector<LanguageOption> options;  // provider options (custom entry is added by UI)
    bool fetched_from_api = false;        // true when live provider API call returned HTTP 200
    bool api_key_present = false;         // true when a non-empty API key was provided
    std::string status_note;              // short user-facing provenance / error summary
};

// Normalizes a provider string ("" or unrecognized -> "local").
std::string NormalizeProviderName(const std::string& provider);

// Human-readable provider display name ("Local Whisper", "Gnani Vachana",
// "ElevenLabs", "Meta Muse").
std::string ProviderDisplayName(const std::string& provider);

// SettingsStore key for the provider's language setting ("whisper_language"
// for local Whisper, "stt_language" for cloud providers).
std::string LanguageSettingsKeyForProvider(const std::string& provider);

// Environment variable name holding the provider's API key ("" for local).
std::string ApiKeyEnvForProvider(const std::string& provider);

// Documented fallback language options for a provider (no network call).
std::vector<LanguageOption> FallbackLanguagesForProvider(const std::string& provider);

// Queries the active provider's API (when a cloud provider is active, an API
// key is present, and transport != nullptr) to fetch/verify supported
// languages, falling back gracefully to the provider's documented catalog on
// missing keys, unsupported discovery endpoints, auth errors, or transport
// failures. For "local", never performs a network call and returns the local
// Whisper default ("auto") plus standard Whisper languages.
ProviderLanguageList FetchProviderLanguages(const std::string& provider,
                                            const std::string& api_key,
                                            IHttpTransport* transport,
                                            int timeout_ms = 5000);

}  // namespace lwf::stt
