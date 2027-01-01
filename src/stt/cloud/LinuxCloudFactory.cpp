#include "stt/cloud/LinuxCloudFactory.h"

#include "core/ConsentGate.h"
#include "stt/cloud/CurlHttpClient.h"
#include "stt/cloud/ElevenLabsContract.h"
#include "stt/cloud/ElevenLabsProvider.h"
#include "stt/cloud/GnaniContract.h"
#include "stt/cloud/GnaniProvider.h"
#include "stt/cloud/LanguageMap.h"
#include "stt/cloud/MuseContract.h"
#include "stt/cloud/MuseProvider.h"
#include "stt/cloud/RetryingTransport.h"

#include <chrono>

namespace lwf::cloud {

LinuxCloudProviderBundle::LinuxCloudProviderBundle() = default;
LinuxCloudProviderBundle::~LinuxCloudProviderBundle() = default;
LinuxCloudProviderBundle::LinuxCloudProviderBundle(LinuxCloudProviderBundle&&) noexcept = default;
LinuxCloudProviderBundle& LinuxCloudProviderBundle::operator=(
    LinuxCloudProviderBundle&&) noexcept = default;

std::string CloudProviderHost(const std::string& provider_name) {
    if (provider_name == "gnani") {
        return GnaniContract::kHost;
    }
    if (provider_name == "elevenlabs") {
        return ElevenLabsContract::kHost;
    }
    if (provider_name == "muse") {
        return MuseContract::kHost;
    }
    return {};
}

LinuxCloudProviderBundle BuildLinuxCloudProvider(
    const std::string& provider_name,
    bool consent_accepted,
    const std::string& api_key,
    const std::string& language,
    int timeout_ms,
    std::size_t max_clips,
    const std::vector<std::string>& keyterms) {
    LinuxCloudProviderBundle bundle;

    if (provider_name == "local") {
        bundle.status_message = "local provider selected";
        return bundle;
    }
    if (!IsKnownCloudProvider(provider_name)) {
        bundle.status_message = "unknown stt_provider '" + provider_name + "'; using local";
        return bundle;
    }

#ifdef LWF_HAVE_CURL
    SttConsentInputs consent_inputs;
    consent_inputs.provider = provider_name;
    consent_inputs.consent_accepted = consent_accepted;
    consent_inputs.api_key_present = !api_key.empty();
    const SttConsentVerdict verdict = EvaluateCloudConsent(consent_inputs);
    if (verdict.decision != SttConsentDecision::CloudAllowed) {
        bundle.status_message =
            "stt_provider=" + provider_name + " ignored: " + verdict.reason;
        return bundle;
    }

    const int effective_timeout_ms =
        timeout_ms <= 0 ? curlhttp::kDefaultTimeoutMs
                        : (timeout_ms < 1000 ? 1000 : (timeout_ms > 60000 ? 60000 : timeout_ms));
    const std::size_t effective_max_clips =
        max_clips == 0 ? 40 : (max_clips > 200 ? 200 : max_clips);
    const long long retry_total_ms =
        static_cast<long long>(effective_timeout_ms) *
        (static_cast<long long>(effective_max_clips) + 1);

    bundle.http_client = std::make_unique<CurlHttpClient>();
    bundle.transport = std::make_unique<RetryingTransport>(
        *bundle.http_client,
        std::chrono::milliseconds(retry_total_ms),
        std::chrono::milliseconds(250));

    if (provider_name == "gnani") {
        GnaniProviderSettings settings;
        settings.api_key_id = api_key;
        settings.language = language;
        settings.timeout_ms = effective_timeout_ms;
        settings.max_clips = effective_max_clips;
        settings.keyterms = keyterms;
        bundle.provider = std::make_unique<GnaniProvider>(*bundle.transport, settings);
        bundle.status_message = "cloud provider gnani enabled (language " + language + ")";
    } else if (provider_name == "elevenlabs") {
        ElevenLabsProviderSettings settings;
        settings.api_key = api_key;
        settings.language_code = sttlang::ElevenLabsLanguageCode(language);
        settings.timeout_ms = effective_timeout_ms;
        settings.max_clips = effective_max_clips;
        settings.keyterms = keyterms;
        bundle.provider = std::make_unique<ElevenLabsProvider>(*bundle.transport, settings);
        bundle.status_message = "cloud provider elevenlabs enabled";
    } else if (provider_name == "muse") {
        MuseProviderSettings settings;
        settings.api_key = api_key;
        settings.language_bias = sttlang::MuseLanguageBias(language);
        settings.keywords = keyterms;
        settings.timeout_ms = effective_timeout_ms;
        settings.max_clips = effective_max_clips;
        bundle.provider = std::make_unique<MuseProvider>(*bundle.transport, settings);
        bundle.status_message = "cloud provider muse enabled";
    }
#else
    (void)consent_accepted;
    (void)api_key;
    (void)language;
    (void)timeout_ms;
    (void)max_clips;
    (void)keyterms;
    bundle.status_message =
        "stt_provider=" + provider_name +
        " ignored: this build has no cloud transport (libcurl dev headers were absent at "
        "configure time; install libcurl4-openssl-dev and rebuild, see docs/UBUNTU_DEPS.md)";
#endif

    return bundle;
}

}  // namespace lwf::cloud
