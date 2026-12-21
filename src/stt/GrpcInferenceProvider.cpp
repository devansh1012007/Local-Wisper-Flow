#include "stt/GrpcInferenceProvider.h"

#include "core/Log.h"

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace {

constexpr auto kProcessTextTimeout = std::chrono::seconds(15);

// R17-4: the old flat 5s deadline could never hold for a 30-120s dictation
// clip. Scale with clip length instead: 10s base + 0.5s per second of 16 kHz
// audio - transcription on the remote runs well ahead of real time, so
// half-real-time plus base headroom covers queueing and model load - capped
// at 300s so a runaway clip cannot pin the engine forever.
constexpr auto kTranscribeBaseTimeout = std::chrono::seconds(10);
constexpr double kTranscribePerAudioSecond = 0.5;
constexpr auto kTranscribeMaxTimeout = std::chrono::seconds(300);
constexpr double kWhisperSampleRate = 16000.0;

std::chrono::system_clock::time_point TranscribeDeadline(std::size_t sample_count) {
    const double audio_seconds = static_cast<double>(sample_count) / kWhisperSampleRate;
    auto timeout = std::chrono::duration_cast<std::chrono::system_clock::duration>(
        kTranscribeBaseTimeout +
        std::chrono::duration<double>(kTranscribePerAudioSecond * audio_seconds));
    if (timeout > kTranscribeMaxTimeout) {
        timeout = kTranscribeMaxTimeout;
    }
    return std::chrono::system_clock::now() + timeout;
}

void ThrowOnFailure(const grpc::Status& status) {
    if (!status.ok()) {
        throw std::runtime_error("gRPC failed");
    }
}

// R17-5: publishes the in-flight ClientContext for RequestCancel's TryCancel
// and clears the slot on scope exit (even on exceptions).
class ActiveContextGuard {
public:
    ActiveContextGuard(std::mutex& mutex, grpc::ClientContext*& slot, grpc::ClientContext& context)
        : mutex_(mutex), slot_(slot), context_(context) {
        const std::lock_guard<std::mutex> lock(mutex_);
        slot_ = &context_;
    }

    ~ActiveContextGuard() {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (slot_ == &context_) {
            slot_ = nullptr;
        }
    }

    ActiveContextGuard(const ActiveContextGuard&) = delete;
    ActiveContextGuard& operator=(const ActiveContextGuard&) = delete;

private:
    std::mutex& mutex_;
    grpc::ClientContext*& slot_;
    grpc::ClientContext& context_;
};

}  // namespace

GrpcInferenceProvider::GrpcInferenceProvider(const std::string& endpoint)
    : channel_(grpc::CreateChannel(endpoint, grpc::InsecureChannelCredentials())),
      stub_(inference::InferenceService::NewStub(channel_)) {}

void GrpcInferenceProvider::SetLanguage(const std::string& language) {
    const std::lock_guard<std::mutex> lock(language_mutex_);
    language_ = language;
}

void GrpcInferenceProvider::RequestCancel() {
    // R17-5: TryCancel aborts the in-flight RPC; the blocked Transcribe /
    // ProcessText call wakes with a cancellation status instead of running
    // to completion.
    const std::lock_guard<std::mutex> lock(cancel_mutex_);
    if (active_context_ != nullptr) {
        active_context_->TryCancel();
    }
}

std::string GrpcInferenceProvider::Transcribe(const std::vector<float>& audio_pcm) {
    return DoTranscribe(audio_pcm, {});
}

std::string GrpcInferenceProvider::TranscribeWithPrompt(const std::vector<float>& audio_pcm,
                                                         const std::string& prompt) {
    return DoTranscribe(audio_pcm, prompt);
}

std::string GrpcInferenceProvider::DoTranscribe(const std::vector<float>& audio_pcm,
                                                 const std::string& prompt) {
    inference::TranscribeRequest request;
    request.set_audio_data(audio_pcm.data(), audio_pcm.size() * sizeof(float));
    {
        const std::lock_guard<std::mutex> lock(language_mutex_);
        request.set_language(language_);
    }
    // R17-5: the wire contract (proto/inference.proto TranscribeRequest)
    // has no initial-context / prompt field, so the prompt cannot be
    // forwarded without a proto change (outside this cluster's files).
    // Surface the drop rather than discarding it silently.
    if (!prompt.empty()) {
        lwf::Log::Debug("grpc transcribe dropped prompt: wire format has no prompt field");
    }

    inference::TranscribeResponse response;
    grpc::ClientContext context;
    ActiveContextGuard cancel_guard(cancel_mutex_, active_context_, context);
    // R17-4: deadline scales with the clip duration (see kTranscribe* above).
    context.set_deadline(TranscribeDeadline(audio_pcm.size()));

    grpc::Status status = stub_->Transcribe(&context, request, &response);
    ThrowOnFailure(status);
    return response.text();
}

std::string GrpcInferenceProvider::ProcessText(const std::string& text,
                                               const std::string& system_prompt) {
    inference::ProcessRequest request;
    request.set_text(text);
    request.set_system_prompt(system_prompt);

    inference::ProcessResponse response;
    grpc::ClientContext context;
    ActiveContextGuard cancel_guard(cancel_mutex_, active_context_, context);
    context.set_deadline(std::chrono::system_clock::now() + kProcessTextTimeout);

    grpc::Status status = stub_->ProcessText(&context, request, &response);
    ThrowOnFailure(status);
    return response.result();
}
