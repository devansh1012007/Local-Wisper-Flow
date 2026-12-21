#include "core/SttRouter.h"

#include "core/ConsentGate.h"
#include "core/Log.h"

#include <chrono>
#include <utility>

namespace {

// W07-5: one summary line per Transcribe decision. The router used to
// discard result.attempts entirely; this aggregates them (provider that
// actually ran, worst category, total wire latency) so a failed attempt is
// diagnosable from lwf.log without per-clip spam - the providers' own [stt]
// lines keep the per-request detail (request ids, byte counts).
std::string AttemptSummary(const SttRoutingConfig& config, const SttTranscription& result) {
    std::string provider = config.provider;
    if (!result.attempts.empty() && !result.attempts[0].provider.empty()) {
        provider = result.attempts[0].provider;
    }
    std::chrono::milliseconds latency{0};
    for (const SttAttemptStats& attempt : result.attempts) {
        latency += attempt.latency;
    }
    return "provider=" + provider + " attempts=" + std::to_string(result.attempts.size()) +
           " category=" + std::string(ToString(result.error)) +
           " latency_ms=" + std::to_string(latency.count());
}

}  // namespace

SttRouter::SttRouter(std::unique_ptr<IInferenceProvider> local,
                     std::unique_ptr<ISttProvider> cloud, SttRoutingConfig config)
    : local_(std::move(local)), cloud_(std::move(cloud)), config_(std::move(config)) {}

SttRouter::~SttRouter() = default;

bool SttRouter::CloudAllowed() const {
    if (config_.provider == "local" || cloud_ == nullptr) {
        return false;
    }
    if (!IsKnownCloudProvider(config_.provider)) {
        return false;
    }
    SttConsentInputs inputs;
    inputs.provider = config_.provider;
    inputs.consent_accepted = config_.consent_accepted;
    inputs.api_key_present =
        config_.api_key_source != nullptr && !config_.api_key_source().empty();
    return EvaluateCloudConsent(inputs).decision == SttConsentDecision::CloudAllowed;
}

std::string SttRouter::Transcribe(const std::vector<float>& audio_pcm) {
    return TranscribeWithPrompt(audio_pcm, std::string());
}

std::string SttRouter::TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                            const std::string& prompt) {
    cancel_requested_.store(false, std::memory_order_relaxed);
    if (CloudAllowed()) {
        if (cloud_blocked_.load(std::memory_order_relaxed)) {
            // W03-5: an earlier call of THIS utterance already failed in the
            // cloud - keep the whole utterance on local (never upgrade a
            // local result back to cloud mid-utterance).
            lwf::Log::Debug(
                "cloud stt skipped: an earlier attempt failed in this utterance; using local "
                "whisper for this segment");
        } else {
            // W07-6: the cloud wire contract (ISttProvider::Transcribe) has
            // no prompt field, so the streaming rolling context cannot be
            // forwarded - surface the drop rather than discarding it
            // silently (same shape as GrpcInferenceProvider, R17-5).
            if (!prompt.empty()) {
                lwf::Log::Debug(
                    "cloud stt dropped streaming prompt: provider Transcribe has no prompt "
                    "field");
            }
            const SttTranscription result =
                cloud_->Transcribe(audio_pcm, [this] { return cancel_requested_.load(); });
            if (result.cancelled) {
                // A cancelled dictation is not a cloud failure: surface it as an
                // empty transcript instead of re-running the local model.
                lwf::Log::Debug("cloud stt decision: " + AttemptSummary(config_, result) +
                                " (cancelled; no local re-run)");
                return {};
            }
            if (result.success) {
                lwf::Log::Debug("cloud stt decision: " + AttemptSummary(config_, result) +
                                " (transcribed in the cloud)");
                return result.text;
            }
            // W03-5: latch the failure for the rest of this utterance; the
            // next segments must not re-try cloud even though the gate
            // would allow it again.
            cloud_blocked_.store(true, std::memory_order_relaxed);
            // W07-5: the summary of the failed attempts (provider, worst
            // category, aggregated latency) rides on the existing fallback
            // warning so a failure is diagnosable from lwf.log.
            lwf::Log::Warning("cloud stt failed: " + AttemptSummary(config_, result) +
                              "; falling back to local whisper for this utterance");
        }
    }
    if (prompt.empty()) {
        return local_->Transcribe(audio_pcm);
    }
    return local_->TranscribeWithPrompt(audio_pcm, prompt);
}

std::string SttRouter::ProcessText(const std::string& text, const std::string& instruction) {
    // Cleanup and spoken commands never leave the machine; only STT routes.
    return local_->ProcessText(text, instruction);
}

void SttRouter::RequestCancel() {
    cancel_requested_.store(true, std::memory_order_relaxed);
    local_->RequestCancel();
}

void SttRouter::OnUtteranceBegin() {
    // W03-5: new utterance - clear the per-utterance cloud latch so the
    // fresh utterance may try the configured cloud provider again. A cancel
    // (RequestCancel) deliberately does NOT touch the latch: a cancelled
    // dictation is not a cloud failure.
    cloud_blocked_.store(false, std::memory_order_relaxed);
}
