#include "stt/cloud/ProviderLanguages.h"

#include "stt/cloud/ElevenLabsContract.h"
#include "stt/cloud/GnaniContract.h"
#include "stt/cloud/IHttpTransport.h"
#include "stt/cloud/MuseContract.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

class FakeGetTransport final : public IHttpTransport {
public:
    HttpResponse next_response;
    bool throw_timeout = false;
    int get_calls = 0;
    HttpRequest last_request;

    HttpResponse Post(const HttpRequest&) override {
        return HttpResponse{500, {}, {}};
    }

    HttpResponse Get(const HttpRequest& request) override {
        ++get_calls;
        last_request = request;
        if (throw_timeout) {
            throw HttpTransportError(HttpTransportErrorKind::Timeout, "timed out");
        }
        return next_response;
    }
};

HttpResponse JsonResponse(int status, const std::string& body) {
    HttpResponse r;
    r.status = status;
    r.body.assign(body.begin(), body.end());
    return r;
}

bool HasCode(const std::vector<lwf::stt::LanguageOption>& options, const std::string& code) {
    return std::any_of(options.begin(), options.end(),
                       [&](const lwf::stt::LanguageOption& o) { return o.code == code; });
}

std::string FindHeader(const HttpRequest& req, const std::string& name) {
    for (const auto& h : req.headers) {
        if (h.first == name) {
            return h.second;
        }
    }
    return {};
}

}  // namespace

TEST_CASE("ProviderLanguages: normalization, display names, keys, and env vars") {
    CHECK(lwf::stt::NormalizeProviderName("") == "local");
    CHECK(lwf::stt::NormalizeProviderName("  LOCAL ") == "local");
    CHECK(lwf::stt::NormalizeProviderName("unknown") == "local");
    CHECK(lwf::stt::NormalizeProviderName("Gnani") == "gnani");
    CHECK(lwf::stt::NormalizeProviderName("ElevenLabs") == "elevenlabs");
    CHECK(lwf::stt::NormalizeProviderName("MUSE") == "muse");

    CHECK(lwf::stt::LanguageSettingsKeyForProvider("local") == "whisper_language");
    CHECK(lwf::stt::LanguageSettingsKeyForProvider("gnani") == "stt_language");
    CHECK(lwf::stt::LanguageSettingsKeyForProvider("elevenlabs") == "stt_language");
    CHECK(lwf::stt::LanguageSettingsKeyForProvider("muse") == "stt_language");

    CHECK(lwf::stt::ApiKeyEnvForProvider("local").empty());
    CHECK(lwf::stt::ApiKeyEnvForProvider("gnani") == GnaniContract::kApiKeyEnv);
    CHECK(lwf::stt::ApiKeyEnvForProvider("elevenlabs") == ElevenLabsContract::kApiKeyEnv);
    CHECK(lwf::stt::ApiKeyEnvForProvider("muse") == MuseContract::kApiKeyEnv);
}

TEST_CASE("ProviderLanguages: local provider makes zero network calls and keeps auto default") {
    FakeGetTransport fake;
    const auto list = lwf::stt::FetchProviderLanguages("local", "ignored-key", &fake);
    CHECK(fake.get_calls == 0);
    CHECK(list.provider == "local");
    CHECK(list.settings_key == "whisper_language");
    CHECK_FALSE(list.fetched_from_api);
    REQUIRE_FALSE(list.options.empty());
    CHECK(list.options.front().code == "auto");
    CHECK(HasCode(list.options, "en"));
    CHECK(HasCode(list.options, "hi"));
}

TEST_CASE("ProviderLanguages: ElevenLabs parses Scribe model languages from GET /v1/models") {
    FakeGetTransport fake;
    fake.next_response = JsonResponse(200, R"([
        {
            "model_id": "eleven_multilingual_v2",
            "languages": [{"language_id": "en", "name": "English"}]
        },
        {
            "model_id": "scribe_v2",
            "languages": [
                {"language_id": "en", "name": "English"},
                {"language_id": "hi", "name": "Hindi"},
                {"language_id": "ja", "name": "Japanese"}
            ]
        }
    ])");

    const auto list = lwf::stt::FetchProviderLanguages("elevenlabs", "el-test-key", &fake, 3500);
    CHECK(fake.get_calls == 1);
    CHECK(fake.last_request.host == ElevenLabsContract::kHost);
    CHECK(fake.last_request.path == "/v1/models");
    CHECK(FindHeader(fake.last_request, ElevenLabsContract::kApiKeyHeader) == "el-test-key");
    CHECK(fake.last_request.timeout_ms == 3500);

    CHECK(list.provider == "elevenlabs");
    CHECK(list.settings_key == "stt_language");
    CHECK(list.fetched_from_api);
    CHECK(list.api_key_present);
    REQUIRE(list.options.size() == 4);
    CHECK(list.options[0].code == "auto");
    CHECK(list.options[1].code == "en");
    CHECK(list.options[2].code == "hi");
    CHECK(list.options[3].code == "ja");
}

TEST_CASE("ProviderLanguages: ElevenLabs merges documented Scribe catalog when /v1/models lists TTS only") {
    FakeGetTransport fake;
    fake.next_response = JsonResponse(200, R"([
        {
            "model_id": "eleven_multilingual_v2",
            "languages": [{"language_id": "en", "name": "English"}]
        }
    ])");

    const auto list = lwf::stt::FetchProviderLanguages("elevenlabs", "el-test-key", &fake);
    CHECK(fake.get_calls == 1);
    CHECK(list.fetched_from_api);
    CHECK(list.options.front().code == "auto");
    CHECK(HasCode(list.options, "en"));
    CHECK(HasCode(list.options, "hi"));
    CHECK(HasCode(list.options, "yue"));
    CHECK(list.options.size() > 50);
}

TEST_CASE("ProviderLanguages: ElevenLabs handles 401, missing key, and transport timeout") {
    FakeGetTransport fake;
    fake.next_response = JsonResponse(401, R"({"detail":{"status":"invalid_api_key"}})");
    const auto auth_fail = lwf::stt::FetchProviderLanguages("elevenlabs", "bad-key", &fake);
    CHECK(fake.get_calls == 1);
    CHECK_FALSE(auth_fail.fetched_from_api);
    CHECK(auth_fail.status_note.find("401") != std::string::npos);
    CHECK(HasCode(auth_fail.options, "auto"));
    CHECK(HasCode(auth_fail.options, "en"));

    const auto no_key = lwf::stt::FetchProviderLanguages("elevenlabs", "", &fake);
    CHECK(fake.get_calls == 1);  // did not call transport without key
    CHECK_FALSE(no_key.api_key_present);
    CHECK(no_key.status_note.find("ELEVENLABS_API_KEY") != std::string::npos);

    fake.throw_timeout = true;
    const auto timed_out = lwf::stt::FetchProviderLanguages("elevenlabs", "key", &fake);
    CHECK(fake.get_calls == 2);
    CHECK_FALSE(timed_out.fetched_from_api);
    CHECK(HasCode(timed_out.options, "en"));
}

TEST_CASE("ProviderLanguages: Meta Muse queries GET /v1/models with Bearer auth") {
    FakeGetTransport fake;
    fake.next_response = JsonResponse(200, R"({
        "object": "list",
        "data": [
            {"id": "muse-voice-transcribe-1.0", "object": "model", "created": 1700000000, "owned_by": "meta"}
        ]
    })");

    const auto list = lwf::stt::FetchProviderLanguages("muse", "LLM_123_secret", &fake);
    CHECK(fake.get_calls == 1);
    CHECK(fake.last_request.host == MuseContract::kHost);
    CHECK(fake.last_request.path == "/v1/models");
    CHECK(FindHeader(fake.last_request, MuseContract::kApiKeyHeader) == "Bearer LLM_123_secret");

    CHECK(list.provider == "muse");
    CHECK(list.fetched_from_api);
    CHECK(list.status_note.find("muse-voice-transcribe-1.0") != std::string::npos);
    CHECK(list.options.size() == 27);  // auto + indic-auto + 25 Muse languages
    CHECK(list.options[0].code == "auto");
    CHECK(list.options[1].code == "indic-auto");
    CHECK(HasCode(list.options, "en"));
    CHECK(HasCode(list.options, "hi"));
    CHECK(HasCode(list.options, "zh"));
}

TEST_CASE("ProviderLanguages: Meta Muse parses dynamic metadata.languages when provided") {
    FakeGetTransport fake;
    fake.next_response = JsonResponse(200, R"({
        "object": "list",
        "data": [
            {
                "id": "muse-voice-transcribe-1.0",
                "metadata": {
                    "languages": [
                        {"code": "en", "name": "English"},
                        {"code": "fr", "name": "French"}
                    ]
                }
            }
        ]
    })");

    const auto list = lwf::stt::FetchProviderLanguages("muse", "LLM_123_secret", &fake);
    CHECK(list.fetched_from_api);
    REQUIRE(list.options.size() == 4);
    CHECK(list.options[0].code == "auto");
    CHECK(list.options[1].code == "indic-auto");
    CHECK(list.options[2].code == "en");
    CHECK(list.options[3].code == "fr");
}

TEST_CASE("ProviderLanguages: Gnani parses dynamic list or falls back on 404/401") {
    FakeGetTransport fake;
    fake.next_response = JsonResponse(200, R"({
        "languages": [
            {"language_code": "hi-IN", "name": "Hindi"},
            {"language_code": "ta-IN", "name": "Tamil"}
        ]
    })");

    const auto live = lwf::stt::FetchProviderLanguages("gnani", "gnani-key", &fake);
    CHECK(fake.get_calls == 1);
    CHECK(fake.last_request.host == GnaniContract::kHost);
    CHECK(fake.last_request.path == "/v1/asr/languages");
    CHECK(FindHeader(fake.last_request, GnaniContract::kApiKeyHeader) == "gnani-key");
    CHECK(live.fetched_from_api);
    REQUIRE(live.options.size() == 3);
    CHECK(live.options[0].code == "indic-auto");
    CHECK(live.options[1].code == "hi-IN");
    CHECK(live.options[2].code == "ta-IN");

    fake.next_response = JsonResponse(404, "");
    const auto fallback = lwf::stt::FetchProviderLanguages("gnani", "gnani-key", &fake);
    CHECK_FALSE(fallback.fetched_from_api);
    CHECK(fallback.options.size() == 11);  // indic-auto + 10 verified prisma-v3.0 locales
    CHECK(fallback.options[0].code == "indic-auto");
    CHECK(HasCode(fallback.options, "en-IN"));
    CHECK(HasCode(fallback.options, "hi-IN"));
    CHECK(HasCode(fallback.options, "te-IN"));

    fake.next_response = JsonResponse(401, R"({"detail":{"error_code":"INVALID_API_KEY"}})");
    const auto rejected = lwf::stt::FetchProviderLanguages("gnani", "bad-key", &fake);
    CHECK_FALSE(rejected.fetched_from_api);
    CHECK(rejected.status_note.find("401") != std::string::npos);
    CHECK(rejected.options.size() == 11);
}
