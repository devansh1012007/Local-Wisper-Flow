#include "cli/SttTest.h"

#include "core/ConsentGate.h"

#include <chrono>
#include <exception>
#include <utility>

namespace lwf::cli {

SttTestResult EvaluateSttTestGate(const std::string& provider, bool consent_accepted,
                                  bool api_key_present) {
    SttTestResult result;
    result.provider = provider;
    if (provider.empty() || provider == "local") {
        result.gate = SttTestGate::NoProvider;
        result.detail = "no cloud provider configured (stt_provider=local)";
        return result;
    }
    // The same authority the router uses (core/ConsentGate.h), so the test
    // button can never bypass the consent gate.
    SttConsentInputs inputs;
    inputs.provider = provider;
    inputs.consent_accepted = consent_accepted;
    inputs.api_key_present = api_key_present;
    const SttConsentVerdict verdict = EvaluateCloudConsent(inputs);
    switch (verdict.decision) {
        case SttConsentDecision::CloudAllowed:
            result.gate = SttTestGate::CloudConfigured;
            break;
        case SttConsentDecision::ConsentMissing:
            result.gate = SttTestGate::ConsentMissing;
            break;
        case SttConsentDecision::ApiKeyMissing:
            result.gate = SttTestGate::ApiKeyMissing;
            break;
        case SttConsentDecision::ProviderUnknown:
            result.gate = SttTestGate::ProviderUnknown;
            break;
    }
    result.detail = verdict.reason;
    return result;
}

SttTestResult RunProviderConnectivityTest(const std::string& provider, ISttProvider& impl) {
    SttTestResult result;
    result.provider = provider;
    result.gate = SttTestGate::CloudConfigured;
    result.attempted = true;

    const auto begin = std::chrono::steady_clock::now();
    // 0.1 s of silence: 1600 zero samples at the providers' 16 kHz sample
    // rate. Nothing real is recorded, nothing intelligible can leave the
    // machine, and the never-firing cancel check keeps the provider's loop
    // contract.
    SttTranscription outcome;
    bool threw = false;
    try {
        outcome = impl.Transcribe(std::vector<float>(1600, 0.0f), SttCancelCheck{});
    } catch (const std::exception&) {
        // Providers return wire failures on the result and never throw for
        // them; a throw here is a construction/contract error (e.g. a
        // missing key at transport build time). The exception text stays
        // untrusted - it is NOT echoed (it could carry a key), the fixed
        // category below is the whole answer.
        threw = true;
    }
    const auto end = std::chrono::steady_clock::now();
    result.latency_ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(end - begin).count());
    result.ok = !threw && outcome.success && !outcome.cancelled;
    result.category = threw ? SttErrorCategory::Unknown : outcome.error;
    return result;
}

std::vector<std::string> FormatSttTestLines(const SttTestResult& result) {
    if (!result.attempted) {
        const std::string who = result.provider.empty() ? std::string("stt")
                                                        : result.provider;
        return {"stt test: " + who + " not tested - " + result.detail};
    }
    if (result.ok) {
        return {"stt test: " + result.provider + " ok (0.1 s silence round-trip, latency " +
                std::to_string(result.latency_ms) + " ms)"};
    }
    return {"stt test: " + result.provider + " failed (category=" + ToString(result.category) +
            ", latency " + std::to_string(result.latency_ms) + " ms)",
            "  dictations fall back to local whisper with the same category"};
}

}  // namespace lwf::cli
