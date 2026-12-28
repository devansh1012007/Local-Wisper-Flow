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
std::string AttemptSummary(const std::string& provider, const SttTranscription& result) {
    std::string provider_name = provider;
    if (!result.attempts.empty() && !result.attempts[0].provider.empty()) {
        provider_name = result.attempts[0].provider;
    }
    std::chrono::milliseconds latency{0};
    for (const SttAttemptStats& attempt : result.attempts) {
        latency += attempt.latency;
    }
    return "provider=" + provider_name + " attempts=" + std::to_string(result.attempts.size()) +
           " category=" + std::string(ToString(result.error)) +
           " latency_ms=" + std::to_string(latency.count());
}

}  // namespace

SttRouter::SttRouter(std::unique_ptr<IInferenceProvider> local,
                     std::unique_ptr<ISttProvider> cloud, SttRoutingConfig config)
    : local_(std::move(local)), cloud_(std::move(cloud)), config_(std::move(config)) {}

SttRouter::~SttRouter() = default;

std::string SttRouter::CurrentProvider() const {
    // Issue #20: the provider is a live source, so the router follows a
    // mid-run settings change (switch to local, vendor change). A null
    // source is the fail-safe "local" - audio never leaves the machine
    // without an explicit live provider.
    return config_.provider_source != nullptr ? config_.provider_source()
                                              : std::string("local");
}

bool SttRouter::CloudAllowed(const std::string& provider) const {
    if (cloud_ == nullptr) {
        return false;
    }
    if (provider == "local" || !IsKnownCloudProvider(provider)) {
        return false;
    }
    // The cloud object is the instance constructed at startup for
    // cloud_provider_name; it cannot be swapped mid-run. Routing to it is
    // only correct while the live provider still selects that name - a
    // switch to a DIFFERENT cloud provider routes local until restart
    // instead of uploading under the wrong vendor's name.
    if (provider != config_.cloud_provider_name) {
        return false;
    }
    // Issue #20: consent is a live source too (like api_key_source), so a
    // revocation applies at the next utterance. The decision still flows
    // through ConsentGate - it stays the single consent authority.
    SttConsentInputs inputs;
    inputs.provider = provider;
    inputs.consent_accepted = config_.consent_source != nullptr && config_.consent_source();
    inputs.api_key_present =
        config_.api_key_source != nullptr && !config_.api_key_source().empty();
    return EvaluateCloudConsent(inputs).decision == SttConsentDecision::CloudAllowed;
}

std::string SttRouter::CloudGateReason(const std::string& provider) const {
    // Issue #54: the redacted reason for the status record. Every branch
    // mirrors a CloudAllowed() refusal; the strings are config-key or
    // build vocabulary only (no keys, no transcripts, no endpoints).
    if (cloud_ == nullptr) {
        return "the cloud STT stack is not available in this build";
    }
    if (provider == "local") {
        return {};  // a plain local choice is not a gate block
    }
    if (!IsKnownCloudProvider(provider)) {
        return "unknown stt_provider '" + provider + "'";
    }
    if (provider != config_.cloud_provider_name) {
        return "the running cloud instance was built for '" +
               config_.cloud_provider_name + "' (restart to switch)";
    }
    SttConsentInputs inputs;
    inputs.provider = provider;
    inputs.consent_accepted = config_.consent_source != nullptr && config_.consent_source();
    inputs.api_key_present =
        config_.api_key_source != nullptr && !config_.api_key_source().empty();
    const SttConsentVerdict verdict = EvaluateCloudConsent(inputs);
    if (verdict.decision != SttConsentDecision::CloudAllowed) {
        return verdict.reason;
    }
    return {};
}

std::string SttRouter::Transcribe(const std::vector<float>& audio_pcm) {
    return TranscribeWithPrompt(audio_pcm, std::string());
}

std::string SttRouter::TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                            const std::string& prompt) {
    // Issue #35: snapshot the utterance's cancel token (refreshed by
    // OnUtteranceBegin) instead of resetting a bool here - that entry reset
    // is what erased a cancel posted between the utterance begin and this
    // call, and the upload happened anyway. A call is cancelled iff
    // RequestCancel bumped the generation past the token (the
    // LocalWhisperProvider R17-2 shape, scoped to the utterance so a
    // pre-request cancel survives).
    const std::uint64_t cancel_token = utterance_cancel_token_.load(std::memory_order_acquire);
    // Issue #20: read the provider once per call (per segment/utterance)
    // from the live source so revoking consent or switching provider while
    // the app runs reaches this very decision - not the next launch.
    const std::string provider = CurrentProvider();
    if (CloudAllowed(provider)) {
        if (cloud_blocked_.load(std::memory_order_relaxed)) {
            // W03-5: an earlier call of THIS utterance already failed in the
            // cloud - keep the whole utterance on local (never upgrade a
            // local result back to cloud mid-utterance).
            lwf::Log::Debug(
                "cloud stt skipped: an earlier attempt failed in this utterance; using local "
                "whisper for this segment");
            // Issue #54: the latch-skipped segment reports the SAME
            // fell-back reason as the segment that tripped the latch.
            SttEngineStatus status;
            status.valid = true;
            status.engine = "local";
            status.provider = provider;
            status.fell_back = true;
            status.fallback_error = latch_error_.load(std::memory_order_relaxed);
            RecordEngineStatus(std::move(status));
        } else {
            if (cancel_generation_.load(std::memory_order_acquire) != cancel_token) {
                // Issue #35: the cancel arrived before this request started
                // (the race the entry reset used to erase). Same contract as a
                // mid-flight cancel: empty transcript, no upload, and no
                // local re-run for a cancelled dictation. The latch/local
                // paths below instead rely on RequestCancel forwarding to
                // local_ (same generation pattern), not this router-side check.
                lwf::Log::Debug(
                    "cloud stt skipped: cancel requested before the request; no local re-run");
                return {};
            }
            // W07-6: the cloud wire contract (ISttProvider::Transcribe) has
            // no prompt field, so the streaming rolling context cannot be
            // forwarded - surface the drop rather than discarding it
            // silently (same shape as the removed gRPC provider, R17-5).
            if (!prompt.empty()) {
                lwf::Log::Debug(
                    "cloud stt dropped streaming prompt: provider Transcribe has no prompt "
                    "field");
            }
            // Issue #35: the polled check carries the utterance's token, so
            // a cancel that lands while the provider is working (between
            // clips, or inside an in-flight POST) still aborts it.
            const SttTranscription result = cloud_->Transcribe(
                audio_pcm, [this, cancel_token] {
                    return cancel_generation_.load(std::memory_order_acquire) != cancel_token;
                });
            if (result.cancelled) {
                // A cancelled dictation is not a cloud failure: surface it as an
                // empty transcript instead of re-running the local model.
                lwf::Log::Debug("cloud stt decision: " + AttemptSummary(provider, result) +
                                " (cancelled; no local re-run)");
                // Issue #54: a cancelled dictation records no engine status
                // - it must not overwrite the last completed decision.
                return {};
            }
            if (result.success) {
                lwf::Log::Debug("cloud stt decision: " + AttemptSummary(provider, result) +
                                " (transcribed in the cloud)");
                SttEngineStatus status;
                status.valid = true;
                status.engine = provider;
                status.provider = provider;
                RecordEngineStatus(std::move(status));
                return result.text;
            }
            // W03-5: latch the failure for the rest of this utterance; the
            // next segments must not re-try cloud even though the gate
            // would allow it again.
            cloud_blocked_.store(true, std::memory_order_relaxed);
            latch_error_.store(result.error, std::memory_order_relaxed);
            // W07-5: the summary of the failed attempts (provider, worst
            // category, aggregated latency) rides on the existing fallback
            // warning so a failure is diagnosable from lwf.log.
            lwf::Log::Warning("cloud stt failed: " + AttemptSummary(provider, result) +
                              "; falling back to local whisper for this utterance");
            SttEngineStatus status;
            status.valid = true;
            status.engine = "local";
            status.provider = provider;
            status.fell_back = true;
            status.fallback_error = result.error;
            RecordEngineStatus(std::move(status));
        }
    } else {
        // Issue #54: the gate blocked the configured cloud provider (or the
        // choice is plain local) - record the local decision with the
        // redacted gate reason so the status surface can say WHY local.
        SttEngineStatus status;
        status.valid = true;
        status.engine = "local";
        status.provider = provider;
        status.gate_reason = CloudGateReason(provider);
        RecordEngineStatus(std::move(status));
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
    // Issue #35 (the R17-2 generation shape): bump the generation instead of
    // setting a bool some later call would have to clear. The in-flight
    // cloud call aborts on its next poll, and a call that has not started
    // yet sees the bump too, because its utterance's token was snapshotted
    // at OnUtteranceBegin - not at call entry.
    cancel_generation_.fetch_add(1, std::memory_order_acq_rel);
    local_->RequestCancel();
}

void SttRouter::OnUtteranceBegin() {
    // W03-5: new utterance - clear the per-utterance cloud latch so the
    // fresh utterance may try the configured cloud provider again. A cancel
    // (RequestCancel) deliberately does NOT touch the latch: a cancelled
    // dictation is not a cloud failure.
    cloud_blocked_.store(false, std::memory_order_relaxed);
    latch_error_.store(SttErrorCategory::None, std::memory_order_relaxed);
    // Issue #35: arm the fresh utterance's cancel token. Cancels that
    // predate this begin are absorbed by the snapshot, so the new
    // utterance starts clean; a RequestCancel from here on - before or
    // during any of this utterance's calls - cancels them. The benign
    // nanosecond window between the generation load and the token store
    // absorbs such a cancel at the router layer; the StreamingDictator's
    // canceled_/queue-clear still discards the utterance.
    utterance_cancel_token_.store(cancel_generation_.load(std::memory_order_acquire),
                                  std::memory_order_release);
}

SttEngineStatus SttRouter::LastEngine() const {
    const std::lock_guard<std::mutex> lock(status_mutex_);
    return last_status_;
}

void SttRouter::SetStatusSink(std::function<void(const SttEngineStatus&)> sink) {
    const std::lock_guard<std::mutex> lock(status_mutex_);
    status_sink_ = std::move(sink);
}

void SttRouter::RecordEngineStatus(SttEngineStatus status) {
    std::function<void(const SttEngineStatus&)> sink;
    SttEngineStatus pushed;
    {
        const std::lock_guard<std::mutex> lock(status_mutex_);
        last_status_ = std::move(status);
        sink = status_sink_;
        pushed = last_status_;  // copy out: the sink runs outside the mutex
    }
    if (sink) {
        // Outside the mutex: the sink (app glue - IEngineSink::OnStatus,
        // stats persistence) may call LastEngine() itself.
        sink(pushed);
    }
}
