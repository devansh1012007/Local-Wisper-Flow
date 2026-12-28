#pragma once

#include "core/IInferenceProvider.h"
#include "core/ISttProvider.h"
// Issue #54: the router's per-utterance "last engine used" record - the
// source for every cloud-vs-local status surface.
#include "core/SttEngineStatus.h"
// W03-5: SttRouter keeps per-utterance routing state (the cloud latch), so
// it implements the streaming layer's utterance-begin hook.
#include "core/StreamingDictation.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// How the router should decide between the local Whisper stack and the
// configured cloud provider. All three inputs are live sources read at call
// time (the shape `api_key_source` always had), so the gate reflects the
// current settings/environment instead of a startup snapshot: revoking
// consent or switching provider takes effect at the next utterance, not at
// the next launch (issue #20).
struct SttRoutingConfig {
    // "local" | "gnani" | "elevenlabs" | "muse". A null source routes local:
    // audio never leaves the machine without an explicit live provider.
    std::function<std::string()> provider_source;
    // Live cloud consent; a null source counts as not consented.
    std::function<bool()> consent_source;
    std::function<std::string()> api_key_source;
    // Fixed name of the provider the `cloud` object was constructed for ("")
    // when the cloud stack is absent. The live provider must still select
    // it: the instance cannot be swapped mid-run, so a switch to a DIFFERENT
    // cloud provider routes local until restart - never upload under the
    // startup vendor's name while the user selected another one.
    std::string cloud_provider_name;
};

// Routes dictation STT between the local stack and a cloud provider.
//
// The engine keeps talking to an IInferenceProvider; this class decides per
// utterance whether the configured cloud provider is allowed (known provider
// + recorded consent + key present in the environment, core/ConsentGate.h).
// Provider and consent are read live through the config's sources on every
// call, so a settings change made while the app runs applies at the next
// utterance; a cloud failure, cancellation or missing consent falls back to
// the local provider for that utterance; cleanup (ProcessText) always stays
// local.
//
// W03-5: the fallback is scoped to the whole utterance. In streaming mode
// every committed segment (and the tail) is its own TranscribeWithPrompt
// call, so the router keeps an utterance latch: once a cloud attempt
// failed, the remaining calls of THAT utterance go straight to local - a
// local result is never upgraded back to cloud mid-utterance (README's
// fallback promise). The latch resets when the next utterance starts;
// StreamingDictator signals that via IUtteranceListener::OnUtteranceBegin
// (see core/StreamingDictation.h), which the engine's always-constructed
// streamer fires from BeginCapture in both one-shot and streaming mode.
class SttRouter final : public IInferenceProvider, public IUtteranceListener {
public:
    SttRouter(std::unique_ptr<IInferenceProvider> local, std::unique_ptr<ISttProvider> cloud,
              SttRoutingConfig config);
    ~SttRouter() override;

    std::string Transcribe(const std::vector<float>& audio_pcm) override;
    std::string TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                     const std::string& prompt) override;
    std::string ProcessText(const std::string& text, const std::string& instruction) override;
    void RequestCancel() override;

    // IUtteranceListener (W03-5): a new dictation utterance started - clear
    // the per-utterance cloud latch so the fresh utterance may try cloud
    // again.
    void OnUtteranceBegin() override;

    // Issue #54: the last routing decision, redacted (engine name, failure
    // category, consent-gate reason - never a key or transcript). The
    // fallback to local used to be visible only in lwf.log; surfaces read
    // this instead. A cancelled dictation records nothing, so the record
    // always answers "what handled the last completed dictation".
    SttEngineStatus LastEngine() const;

    // Issue #54: the app glue subscribes the router's routing decisions
    // (each decision is recorded AND pushed). The glue forwards the
    // formatted line to IEngineSink::OnStatus and persists the record
    // (the Linux daemon's stats.json) - the router stays pure over its
    // providers.
    void SetStatusSink(std::function<void(const SttEngineStatus&)> sink);

private:
    // The live provider name for this call; a null source means "local".
    std::string CurrentProvider() const;
    // The live gate for this call: provider, consent and api key are read
    // through the config's sources, mirroring api_key_source's live reads.
    bool CloudAllowed(const std::string& provider) const;
    // Issue #54: the redacted reason a configured cloud provider was not
    // used (ConsentGate's reason, the vendor-mismatch rule, or the missing
    // cloud stack); "" when the provider choice is plain "local" (not a
    // gate block - nothing to explain).
    std::string CloudGateReason(const std::string& provider) const;
    // Issue #54: store the decision as the router's last-engine record and
    // push it to the subscribed sink (if any).
    void RecordEngineStatus(SttEngineStatus status);

    std::unique_ptr<IInferenceProvider> local_;
    std::unique_ptr<ISttProvider> cloud_;
    SttRoutingConfig config_;
    // Issue #54: the last routing decision + the sink push (mutex: the
    // streamer's worker thread records, UI/CLI threads read LastEngine).
    mutable std::mutex status_mutex_;
    SttEngineStatus last_status_;
    std::function<void(const SttEngineStatus&)> status_sink_;
    // Issue #35 (the R17-2 generation shape LocalWhisperProvider uses):
    // RequestCancel() bumps this generation instead of setting a bool the
    // next call would have to clear at entry - that entry reset is what
    // erased a cancel posted just before the request. Nothing ever lowers
    // the counter; the token below defines what counts as cancelled.
    // Atomic: bumped on whichever thread posts the cancel (the engine's),
    // polled by the cloud call running on the streamer's worker.
    std::atomic<std::uint64_t> cancel_generation_{0};
    // Issue #35: the current utterance's cancel token, snapshotted in
    // OnUtteranceBegin (0 until the first utterance - nothing to cancel
    // yet). A call is cancelled iff the generation moved past this token, so
    // a cancel that lands between OnUtteranceBegin and any of the
    // utterance's calls - before the request or mid-flight - is honoured,
    // while the next utterance starts clean because its begin snapshots the
    // bumped value.
    std::atomic<std::uint64_t> utterance_cancel_token_{0};
    // W03-5: cloud is blocked for the rest of the current utterance once a
    // cloud attempt failed; only OnUtteranceBegin clears it (a successful
    // attempt does not - the promise is one-directional). Atomic: set on
    // whichever thread calls Transcribe (the streamer's worker in streaming
    // mode), cleared on the engine thread that starts the utterance.
    std::atomic<bool> cloud_blocked_{false};
    // Issue #54: the category of the failure that tripped the latch, so the
    // latch-skipped segments of the same utterance report the SAME
    // fell-back reason as the failed segment. Atomic (relaxed, like
    // cloud_blocked_): written in TranscribeWithPrompt on the streamer's
    // worker thread, reset in OnUtteranceBegin on the engine thread that
    // starts the utterance - the same cross-thread access that forced the
    // sibling latch to be atomic.
    std::atomic<SttErrorCategory> latch_error_{SttErrorCategory::None};
};
