#pragma once

#include "core/IInferenceProvider.h"
#include "core/ILlmProvider.h"

#include <string>
#include <vector>

// The composition root's local-chain adapter: the engine, the router and
// the cleanup pipeline all talk to IInferenceProvider, so the local stack is
// presented as one provider that routes the Transcribe* surface to the STT
// provider and ProcessText to the (optional) cleanup LLM. This class used
// to be hand-duplicated in the two src/main.cpp platform blocks (Windows
// and Linux); it lives here as the single definition so the two wirings
// cannot drift apart again.
class LocalProviderStack final : public IInferenceProvider {
public:
    LocalProviderStack(IInferenceProvider& stt, ILlmProvider& llm) : stt_(stt), llm_(llm) {}

    std::string Transcribe(const std::vector<float>& audio_pcm) override {
        return stt_.Transcribe(audio_pcm);
    }

    // #23: forward the streaming prompt. The IInferenceProvider default
    // silently discards the prompt and calls Transcribe(audio), so without
    // this override every streamed segment was transcribed without the
    // previous text (punctuation, casing and names across pauses). The
    // actual prompt merge (dictionary prefix + rolling context, 600-char
    // cap) stays in LocalWhisperProvider - the adapter forwards, it does
    // not re-implement.
    std::string TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                     const std::string& prompt) override {
        return stt_.TranscribeWithPrompt(audio_pcm, prompt);
    }

    std::string ProcessText(const std::string& text, const std::string& system_prompt) override {
        return llm_.Process(text, system_prompt);
    }

    // W07-1 (2026-12-21 post-fix review): forward the router's cancel to
    // the local provider. Without this override the no-op default from
    // IInferenceProvider swallowed SttRouter::RequestCancel, so the R17-2
    // abort machinery never fired in either production wiring - a cancel
    // (Escape / --trigger cancel / app quit) ran whisper_full to
    // completion and StreamingDictation's dtor join could block on it.
    void RequestCancel() override { stt_.RequestCancel(); }

private:
    IInferenceProvider& stt_;
    ILlmProvider& llm_;
};
