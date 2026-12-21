#pragma once

#include "core/IInferenceProvider.h"

#include <grpcpp/grpcpp.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "inference.grpc.pb.h"

class GrpcInferenceProvider : public IInferenceProvider {
public:
    explicit GrpcInferenceProvider(const std::string& endpoint);

    std::string Transcribe(const std::vector<float>& audio_pcm) override;
    std::string TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                     const std::string& prompt) override;
    std::string ProcessText(const std::string& text,
                            const std::string& system_prompt) override;
    void RequestCancel() override;

    // R17-5: language hint carried by the request's language field (same
    // contract as LocalWhisperProvider::SetLanguage; "" lets the remote
    // auto-detect, matching the server's `language or "auto"` handling).
    void SetLanguage(const std::string& language);

private:
    std::string DoTranscribe(const std::vector<float>& audio_pcm, const std::string& prompt);

    std::shared_ptr<grpc::Channel> channel_;
    std::unique_ptr<inference::InferenceService::Stub> stub_;
    std::mutex language_mutex_;
    std::string language_ = "en";  // guarded by language_mutex_
    // R17-5: the in-flight RPC's context (guarded by cancel_mutex_), so
    // RequestCancel can TryCancel it from another thread.
    std::mutex cancel_mutex_;
    grpc::ClientContext* active_context_ = nullptr;
};
