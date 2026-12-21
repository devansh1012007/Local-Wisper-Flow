#pragma once

#include "core/IInferenceProvider.h"
#include "core/ISttProvider.h"
// W03-5: SttRouter keeps per-utterance routing state (the cloud latch), so
// it implements the streaming layer's utterance-begin hook.
#include "core/StreamingDictation.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// How the router should decide between the local Whisper stack and the
// configured cloud provider. `api_key_source` is read at call time so the
// gate reflects the live environment instead of a startup snapshot.
struct SttRoutingConfig {
    std::string provider;  // "local" | "gnani" | "elevenlabs" | "muse"
    bool consent_accepted = false;
    std::function<std::string()> api_key_source;
};

// Routes dictation STT between the local stack and a cloud provider.
//
// The engine keeps talking to an IInferenceProvider; this class decides per
// utterance whether the configured cloud provider is allowed (known provider
// + recorded consent + key present in the environment, core/ConsentGate.h).
// A cloud failure, cancellation or missing consent falls back to the local
// provider for that utterance; cleanup (ProcessText) always stays local.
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

private:
    bool CloudAllowed() const;

    std::unique_ptr<IInferenceProvider> local_;
    std::unique_ptr<ISttProvider> cloud_;
    SttRoutingConfig config_;
    std::atomic<bool> cancel_requested_{false};
    // W03-5: cloud is blocked for the rest of the current utterance once a
    // cloud attempt failed; only OnUtteranceBegin clears it (a successful
    // attempt does not - the promise is one-directional). Atomic: set on
    // whichever thread calls Transcribe (the streamer's worker in streaming
    // mode), cleared on the engine thread that starts the utterance.
    std::atomic<bool> cloud_blocked_{false};
};
