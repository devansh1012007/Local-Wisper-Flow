#include "stt/cloud/ProviderLanguages.h"

#include "core/Languages.h"
#include "stt/cloud/ElevenLabsContract.h"
#include "stt/cloud/GnaniContract.h"
#include "stt/cloud/MuseContract.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lwf::stt {

namespace {

constexpr const char* kElevenLabsModelsPath = "/v1/models";
constexpr const char* kMuseModelsPath = "/v1/models";
constexpr const char* kGnaniLanguagesPath = "/v1/asr/languages";

std::string ToLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string TrimAscii(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

bool StartsWith(const std::string& s, const char* prefix) {
    const std::string p(prefix);
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

void AppendUnique(std::vector<LanguageOption>& out,
                  std::set<std::string>& seen_codes,
                  const std::string& code,
                  const std::string& label) {
    const std::string clean_code = TrimAscii(code);
    if (clean_code.empty()) {
        return;
    }
    const std::string key = ToLowerAscii(clean_code);
    if (!seen_codes.insert(key).second) {
        return;
    }
    const std::string clean_label = TrimAscii(label);
    out.push_back({clean_code, clean_label.empty() ? clean_code : clean_label});
}

// Gnani prisma-v3.0 verified BCP-47 locales + indic-auto
// (https://docs.gnani.ai/api/STT/languages).
std::vector<LanguageOption> GnaniFallbackLanguages() {
    return {
        {"indic-auto", "Indic Auto-detect (default)"},
        {"en-IN", "English (India)"},
        {"hi-IN", "Hindi"},
        {"bn-IN", "Bengali"},
        {"gu-IN", "Gujarati"},
        {"kn-IN", "Kannada"},
        {"ml-IN", "Malayalam"},
        {"mr-IN", "Marathi"},
        {"pa-IN", "Punjabi"},
        {"ta-IN", "Tamil"},
        {"te-IN", "Telugu"},
    };
}

// Meta Muse Voice Transcribe 1.0 verified 25 languages + auto + indic-auto
// (https://dev.meta.ai/docs/speech-to-text; ISO codes match LanguageMap.cpp).
std::vector<LanguageOption> MuseFallbackLanguages() {
    return {
        {"auto", "Auto-detect (default)"},
        {"indic-auto", "Indic Auto-detect (bn, hi, kn, mr, ta, te)"},
        {"ar", "Arabic"},
        {"bn", "Bengali"},
        {"nl", "Dutch"},
        {"en", "English"},
        {"fr", "French"},
        {"de", "German"},
        {"he", "Hebrew"},
        {"hi", "Hindi"},
        {"id", "Indonesian"},
        {"it", "Italian"},
        {"ja", "Japanese"},
        {"kn", "Kannada"},
        {"ko", "Korean"},
        {"ms", "Malay"},
        {"zh", "Mandarin Chinese"},
        {"mr", "Marathi"},
        {"pl", "Polish"},
        {"pt", "Portuguese"},
        {"es", "Spanish"},
        {"tl", "Tagalog"},
        {"ta", "Tamil"},
        {"te", "Telugu"},
        {"th", "Thai"},
        {"tr", "Turkish"},
        {"vi", "Vietnamese"},
    };
}

// ElevenLabs Scribe v2/v3 documented languages (ISO-639-1 / ISO-639-3 + auto)
// (https://elevenlabs.io/docs/overview/capabilities/speech-to-text).
std::vector<LanguageOption> ElevenLabsFallbackLanguages() {
    return {
        {"auto", "Auto-detect (default)"},
        {"af", "Afrikaans"},
        {"am", "Amharic"},
        {"ar", "Arabic"},
        {"hy", "Armenian"},
        {"as", "Assamese"},
        {"ast", "Asturian"},
        {"az", "Azerbaijani"},
        {"be", "Belarusian"},
        {"bn", "Bengali"},
        {"bs", "Bosnian"},
        {"bg", "Bulgarian"},
        {"my", "Burmese"},
        {"yue", "Cantonese"},
        {"ca", "Catalan"},
        {"ceb", "Cebuano"},
        {"ny", "Chichewa"},
        {"hr", "Croatian"},
        {"cs", "Czech"},
        {"da", "Danish"},
        {"nl", "Dutch"},
        {"en", "English"},
        {"et", "Estonian"},
        {"fil", "Filipino"},
        {"fi", "Finnish"},
        {"fr", "French"},
        {"ff", "Fulah"},
        {"gl", "Galician"},
        {"lg", "Ganda"},
        {"ka", "Georgian"},
        {"de", "German"},
        {"el", "Greek"},
        {"gu", "Gujarati"},
        {"ha", "Hausa"},
        {"he", "Hebrew"},
        {"hi", "Hindi"},
        {"hu", "Hungarian"},
        {"is", "Icelandic"},
        {"ig", "Igbo"},
        {"id", "Indonesian"},
        {"ga", "Irish"},
        {"it", "Italian"},
        {"ja", "Japanese"},
        {"jv", "Javanese"},
        {"kea", "Kabuverdianu"},
        {"kn", "Kannada"},
        {"kk", "Kazakh"},
        {"km", "Khmer"},
        {"ko", "Korean"},
        {"ku", "Kurdish"},
        {"ky", "Kyrgyz"},
        {"lo", "Lao"},
        {"lv", "Latvian"},
        {"ln", "Lingala"},
        {"lt", "Lithuanian"},
        {"luo", "Luo"},
        {"lb", "Luxembourgish"},
        {"mk", "Macedonian"},
        {"ms", "Malay"},
        {"ml", "Malayalam"},
        {"mt", "Maltese"},
        {"zh", "Mandarin Chinese"},
        {"mi", "Maori"},
        {"mr", "Marathi"},
        {"mn", "Mongolian"},
        {"ne", "Nepali"},
        {"nso", "Northern Sotho"},
        {"no", "Norwegian"},
        {"oc", "Occitan"},
        {"or", "Odia"},
        {"ps", "Pashto"},
        {"fa", "Persian"},
        {"pl", "Polish"},
        {"pt", "Portuguese"},
        {"pa", "Punjabi"},
        {"ro", "Romanian"},
        {"ru", "Russian"},
        {"sr", "Serbian"},
        {"sn", "Shona"},
        {"sd", "Sindhi"},
        {"si", "Sinhala"},
        {"sk", "Slovak"},
        {"sl", "Slovenian"},
        {"so", "Somali"},
        {"es", "Spanish"},
        {"sw", "Swahili"},
        {"sv", "Swedish"},
        {"ta", "Tamil"},
        {"tg", "Tajik"},
        {"te", "Telugu"},
        {"th", "Thai"},
        {"tr", "Turkish"},
        {"uk", "Ukrainian"},
        {"umb", "Umbundu"},
        {"ur", "Urdu"},
        {"uz", "Uzbek"},
        {"vi", "Vietnamese"},
        {"cy", "Welsh"},
        {"wo", "Wolof"},
        {"xh", "Xhosa"},
        {"yo", "Yoruba"},
        {"zu", "Zulu"},
    };
}

std::vector<LanguageOption> LocalWhisperLanguages() {
    std::vector<LanguageOption> out;
    std::set<std::string> seen;
    AppendUnique(out, seen, "auto", "Auto-detect (default)");
    for (const auto& lang : Languages::WhisperLanguages()) {
        if (lang.code != nullptr && lang.name != nullptr) {
            AppendUnique(out, seen, lang.code, lang.name);
        }
    }
    return out;
}

void ExtractLanguageArray(const nlohmann::json& arr,
                          std::vector<LanguageOption>& out,
                          std::set<std::string>& seen) {
    if (!arr.is_array()) {
        return;
    }
    for (const auto& item : arr) {
        if (item.is_string()) {
            const std::string val = item.get<std::string>();
            AppendUnique(out, seen, val, val);
            continue;
        }
        if (!item.is_object()) {
            continue;
        }
        std::string code;
        for (const char* field : {"language_id", "language_code", "langId", "code", "id"}) {
            if (item.contains(field) && item[field].is_string()) {
                code = item[field].get<std::string>();
                if (!code.empty()) {
                    break;
                }
            }
        }
        std::string name;
        for (const char* field : {"name", "label", "display_name", "language"}) {
            if (item.contains(field) && item[field].is_string()) {
                name = item[field].get<std::string>();
                if (!name.empty()) {
                    break;
                }
            }
        }
        if (!code.empty()) {
            AppendUnique(out, seen, code, name.empty() ? code : name);
        } else if (!name.empty()) {
            AppendUnique(out, seen, name, name);
        }
    }
}

void FetchElevenLabs(const std::string& api_key,
                     IHttpTransport& transport,
                     int timeout_ms,
                     ProviderLanguageList& result) {
    HttpRequest req;
    req.host = ElevenLabsContract::kHost;
    req.path = kElevenLabsModelsPath;
    req.headers = {
        {ElevenLabsContract::kApiKeyHeader, api_key},
        {"Accept", "application/json"},
    };
    req.timeout_ms = timeout_ms;

    HttpResponse resp;
    try {
        resp = transport.Get(req);
    } catch (const HttpTransportError&) {
        result.options = ElevenLabsFallbackLanguages();
        result.status_note = "ElevenLabs API unreachable — showing documented languages";
        return;
    } catch (const std::exception&) {
        result.options = ElevenLabsFallbackLanguages();
        result.status_note = "ElevenLabs API error — showing documented languages";
        return;
    }

    if (resp.status == 401 || resp.status == 403) {
        result.options = ElevenLabsFallbackLanguages();
        result.status_note = "ElevenLabs API key rejected (HTTP " +
                             std::to_string(resp.status) +
                             ") — showing documented languages";
        return;
    }
    if (resp.status != 200) {
        result.options = ElevenLabsFallbackLanguages();
        result.status_note = "ElevenLabs API HTTP " + std::to_string(resp.status) +
                             " — showing documented languages";
        return;
    }

    const std::string body(resp.body.begin(), resp.body.end());
    nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
    if (parsed.is_discarded()) {
        result.options = ElevenLabsFallbackLanguages();
        result.status_note = "ElevenLabs API returned invalid JSON — showing documented languages";
        return;
    }

    const nlohmann::json* models = nullptr;
    if (parsed.is_array()) {
        models = &parsed;
    } else if (parsed.is_object() && parsed.contains("models") && parsed["models"].is_array()) {
        models = &parsed["models"];
    }

    if (models == nullptr) {
        result.options = ElevenLabsFallbackLanguages();
        result.status_note = "ElevenLabs API verified — showing documented Scribe languages";
        result.fetched_from_api = true;
        return;
    }

    // Prefer Scribe STT model entries if present in /v1/models.
    std::vector<LanguageOption> scribe_langs;
    std::set<std::string> scribe_seen;
    AppendUnique(scribe_langs, scribe_seen, "auto", "Auto-detect (default)");

    std::vector<LanguageOption> all_model_langs;
    std::set<std::string> all_seen;
    AppendUnique(all_model_langs, all_seen, "auto", "Auto-detect (default)");

    for (const auto& model : *models) {
        if (!model.is_object() || !model.contains("languages")) {
            continue;
        }
        const std::string model_id =
            model.contains("model_id") && model["model_id"].is_string()
                ? ToLowerAscii(model["model_id"].get<std::string>())
                : std::string();
        if (StartsWith(model_id, "scribe")) {
            ExtractLanguageArray(model["languages"], scribe_langs, scribe_seen);
        }
        ExtractLanguageArray(model["languages"], all_model_langs, all_seen);
    }

    result.fetched_from_api = true;
    if (scribe_langs.size() > 1) {
        result.options = std::move(scribe_langs);
        result.status_note = "Loaded from ElevenLabs API (" +
                             std::to_string(result.options.size() - 1) + " languages)";
        return;
    }

    // /v1/models often lists TTS models only; merge any API-reported languages
    // with the documented Scribe catalog so STT users still see full coverage.
    for (const auto& opt : ElevenLabsFallbackLanguages()) {
        AppendUnique(all_model_langs, all_seen, opt.code, opt.label);
    }
    result.options = std::move(all_model_langs);
    result.status_note = "ElevenLabs API verified (" +
                         std::to_string(result.options.size() - 1) + " languages)";
}

void FetchMuse(const std::string& api_key,
               IHttpTransport& transport,
               int timeout_ms,
               ProviderLanguageList& result) {
    HttpRequest req;
    req.host = MuseContract::kHost;
    req.path = kMuseModelsPath;
    req.headers = {
        {MuseContract::kApiKeyHeader, "Bearer " + api_key},
        {"Accept", "application/json"},
    };
    req.timeout_ms = timeout_ms;

    HttpResponse resp;
    try {
        resp = transport.Get(req);
    } catch (const HttpTransportError&) {
        result.options = MuseFallbackLanguages();
        result.status_note = "Meta Muse API unreachable — showing documented languages";
        return;
    } catch (const std::exception&) {
        result.options = MuseFallbackLanguages();
        result.status_note = "Meta Muse API error — showing documented languages";
        return;
    }

    if (resp.status == 401 || resp.status == 403) {
        result.options = MuseFallbackLanguages();
        result.status_note = "Meta API key rejected (HTTP " +
                             std::to_string(resp.status) +
                             ") — showing documented Muse languages";
        return;
    }
    if (resp.status != 200) {
        result.options = MuseFallbackLanguages();
        result.status_note = "Meta API HTTP " + std::to_string(resp.status) +
                             " — showing documented Muse languages";
        return;
    }

    const std::string body(resp.body.begin(), resp.body.end());
    nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        result.options = MuseFallbackLanguages();
        result.status_note = "Meta API returned invalid JSON — showing documented Muse languages";
        return;
    }

    bool muse_model_found = false;
    std::vector<LanguageOption> api_langs;
    std::set<std::string> seen;
    AppendUnique(api_langs, seen, "auto", "Auto-detect (default)");
    AppendUnique(api_langs, seen, "indic-auto", "Indic Auto-detect (bn, hi, kn, mr, ta, te)");

    if (parsed.contains("data") && parsed["data"].is_array()) {
        for (const auto& model : parsed["data"]) {
            if (!model.is_object()) {
                continue;
            }
            const std::string id =
                model.contains("id") && model["id"].is_string()
                    ? ToLowerAscii(model["id"].get<std::string>())
                    : std::string();
            if (StartsWith(id, "muse-voice-transcribe")) {
                muse_model_found = true;
                if (model.contains("languages")) {
                    ExtractLanguageArray(model["languages"], api_langs, seen);
                }
                if (model.contains("metadata") && model["metadata"].is_object() &&
                    model["metadata"].contains("languages")) {
                    ExtractLanguageArray(model["metadata"]["languages"], api_langs, seen);
                }
            }
        }
    }

    result.fetched_from_api = true;
    if (api_langs.size() > 2) {
        result.options = std::move(api_langs);
        result.status_note = "Loaded from Meta Muse API (" +
                             std::to_string(result.options.size() - 2) + " languages)";
        return;
    }

    result.options = MuseFallbackLanguages();
    result.status_note = muse_model_found
                             ? "Meta Muse API verified (muse-voice-transcribe-1.0, 25 languages)"
                             : "Meta API verified — showing 25 Muse Voice Transcribe languages";
}

void FetchGnani(const std::string& api_key,
                IHttpTransport& transport,
                int timeout_ms,
                ProviderLanguageList& result) {
    HttpRequest req;
    req.host = GnaniContract::kHost;
    req.path = kGnaniLanguagesPath;
    req.headers = {
        {GnaniContract::kApiKeyHeader, api_key},
        {"Accept", "application/json"},
    };
    req.timeout_ms = timeout_ms;

    HttpResponse resp;
    try {
        resp = transport.Get(req);
    } catch (const HttpTransportError&) {
        result.options = GnaniFallbackLanguages();
        result.status_note = "Gnani API unreachable — showing prisma-v3.0 languages";
        return;
    } catch (const std::exception&) {
        result.options = GnaniFallbackLanguages();
        result.status_note = "Gnani API error — showing prisma-v3.0 languages";
        return;
    }

    if (resp.status == 401 || resp.status == 403) {
        result.options = GnaniFallbackLanguages();
        result.status_note = "Gnani API key rejected (HTTP " +
                             std::to_string(resp.status) +
                             ") — showing prisma-v3.0 languages";
        return;
    }

    if (resp.status == 200) {
        const std::string body(resp.body.begin(), resp.body.end());
        nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
        if (!parsed.is_discarded()) {
            std::vector<LanguageOption> api_langs;
            std::set<std::string> seen;
            AppendUnique(api_langs, seen, "indic-auto", "Indic Auto-detect (default)");

            if (parsed.is_array()) {
                ExtractLanguageArray(parsed, api_langs, seen);
            } else if (parsed.is_object()) {
                if (parsed.contains("languages")) {
                    ExtractLanguageArray(parsed["languages"], api_langs, seen);
                } else if (parsed.contains("response") && parsed["response"].is_object() &&
                           parsed["response"].contains("languages")) {
                    ExtractLanguageArray(parsed["response"]["languages"], api_langs, seen);
                } else if (parsed.contains("data")) {
                    ExtractLanguageArray(parsed["data"], api_langs, seen);
                }
            }

            if (api_langs.size() > 1) {
                result.fetched_from_api = true;
                result.options = std::move(api_langs);
                result.status_note = "Loaded from Gnani API (" +
                                     std::to_string(result.options.size() - 1) + " languages)";
                return;
            }
        }
    }

    result.options = GnaniFallbackLanguages();
    if (resp.status == 404 || resp.status == 405) {
        result.status_note = "Gnani prisma-v3.0 supported languages (10 Indic locales + indic-auto)";
    } else {
        result.status_note = "Gnani API HTTP " + std::to_string(resp.status) +
                             " — showing prisma-v3.0 languages";
    }
}

}  // namespace

std::string NormalizeProviderName(const std::string& provider) {
    const std::string lower = ToLowerAscii(TrimAscii(provider));
    if (lower == "gnani" || lower == "elevenlabs" || lower == "muse") {
        return lower;
    }
    return "local";
}

std::string ProviderDisplayName(const std::string& provider) {
    const std::string norm = NormalizeProviderName(provider);
    if (norm == "gnani") {
        return "Gnani Vachana";
    }
    if (norm == "elevenlabs") {
        return "ElevenLabs";
    }
    if (norm == "muse") {
        return "Meta Muse";
    }
    return "Local Whisper";
}

std::string LanguageSettingsKeyForProvider(const std::string& provider) {
    return NormalizeProviderName(provider) == "local" ? "whisper_language" : "stt_language";
}

std::string ApiKeyEnvForProvider(const std::string& provider) {
    const std::string norm = NormalizeProviderName(provider);
    if (norm == "gnani") {
        return GnaniContract::kApiKeyEnv;
    }
    if (norm == "elevenlabs") {
        return ElevenLabsContract::kApiKeyEnv;
    }
    if (norm == "muse") {
        return MuseContract::kApiKeyEnv;
    }
    return {};
}

std::vector<LanguageOption> FallbackLanguagesForProvider(const std::string& provider) {
    const std::string norm = NormalizeProviderName(provider);
    if (norm == "gnani") {
        return GnaniFallbackLanguages();
    }
    if (norm == "elevenlabs") {
        return ElevenLabsFallbackLanguages();
    }
    if (norm == "muse") {
        return MuseFallbackLanguages();
    }
    return LocalWhisperLanguages();
}

ProviderLanguageList FetchProviderLanguages(const std::string& provider,
                                            const std::string& api_key,
                                            IHttpTransport* transport,
                                            int timeout_ms) {
    ProviderLanguageList result;
    result.provider = NormalizeProviderName(provider);
    result.settings_key = LanguageSettingsKeyForProvider(result.provider);

    const std::string trimmed_key = TrimAscii(api_key);
    result.api_key_present = !trimmed_key.empty();

    if (result.provider == "local") {
        result.options = LocalWhisperLanguages();
        result.status_note = "Local Whisper default (auto) + custom language code";
        return result;
    }

    if (trimmed_key.empty()) {
        result.options = FallbackLanguagesForProvider(result.provider);
        result.status_note = "No " + ApiKeyEnvForProvider(result.provider) +
                             " set — showing documented " +
                             ProviderDisplayName(result.provider) + " languages";
        return result;
    }

    if (transport == nullptr) {
        result.options = FallbackLanguagesForProvider(result.provider);
        result.status_note = "Offline — showing documented " +
                             ProviderDisplayName(result.provider) + " languages";
        return result;
    }

    const int effective_timeout = timeout_ms > 0 ? timeout_ms : 5000;
    if (result.provider == "elevenlabs") {
        FetchElevenLabs(trimmed_key, *transport, effective_timeout, result);
    } else if (result.provider == "muse") {
        FetchMuse(trimmed_key, *transport, effective_timeout, result);
    } else if (result.provider == "gnani") {
        FetchGnani(trimmed_key, *transport, effective_timeout, result);
    }
    return result;
}

}  // namespace lwf::stt
