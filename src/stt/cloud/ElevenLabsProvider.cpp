#include "stt/cloud/ElevenLabsProvider.h"

#include "core/Log.h"
#include "core/Redact.h"
#include "stt/cloud/ClipSplitter.h"
#include "stt/cloud/ElevenLabsResponse.h"

#include <chrono>
#include <stdexcept>
#include <utility>

namespace {

void AppendText(std::string& target, const std::string& addition) {
    if (addition.empty()) {
        return;
    }
    if (!target.empty()) {
        target += " ";
    }
    target += addition;
}

std::string RequestIdOf(const HttpResponse& response) {
    for (std::size_t i = 0; i < ElevenLabsContract::kRequestIdHeaderCount; ++i) {
        const std::string value = response.Header(ElevenLabsContract::kRequestIdHeaders[i]);
        if (!value.empty()) {
            return value;
        }
    }
    return {};
}

void LogAttempt(const SttAttemptStats& attempt) {
    // W07-5: the attempt stats go to the lwf::Log file sink (rotation, the
    // tail `report`/doctor read) - stderr is invisible on the Windows GUI
    // build, the only wiring with cloud STT enabled. Same field set as
    // always: no key, no transcript.
    lwf::Log::Info("[stt] provider=" + attempt.provider + " request_id=" +
                   (attempt.request_id.empty() ? std::string("-") : attempt.request_id) +
                   " status=" + std::to_string(attempt.http_status) +
                   " error=" + ToString(attempt.error) +
                   " bytes=" + std::to_string(attempt.bytes_sent) + "/" +
                   std::to_string(attempt.bytes_received) +
                   " latency_ms=" + std::to_string(attempt.latency.count()));
}

}  // namespace

ElevenLabsProvider::ElevenLabsProvider(IHttpTransport& transport,
                                       ElevenLabsProviderSettings settings)
    : transport_(transport), settings_(std::move(settings)) {}

SttTranscription ElevenLabsProvider::Transcribe(const std::vector<float>& audio_pcm,
                                                const SttCancelCheck& cancel_check) {
    SttTranscription result;
    if (audio_pcm.empty()) {
        result.success = true;
        return result;
    }
    const std::vector<AudioClip> clips =
        SplitIntoClips(audio_pcm, settings_.sample_rate, ElevenLabsContract::kMaxClipMs);
    ElevenLabsRequestOptions options;
    options.api_key = settings_.api_key;
    options.model = settings_.model;
    options.language_code = settings_.language_code;
    options.keyterms = settings_.keyterms;
    std::string text;
    std::size_t requests = 0;
    // Issue #38: mark the utterance boundary so the retry/deadline transport
    // (when one is wrapped around the client) re-arms its utterance budget
    // for this clip loop. Plain clients ignore the call.
    transport_.BeginUtterance();
    for (const AudioClip& clip : clips) {
        if (requests >= settings_.max_clips) {
            // Issue #36: audio is left but the stt_max_clips budget is spent.
            // The old code broke out here and returned the partial text as
            // success - a silent truncation. Fail instead so the router
            // re-transcribes the FULL audio on local Whisper. The warning
            // carries counts only, never transcript content.
            lwf::Log::Warning("[stt] provider=elevenlabs error=clip_budget_exceeded clips=" +
                              std::to_string(clips.size()) +
                              " budget=" + std::to_string(settings_.max_clips) +
                              " untranscribed_clips=" + std::to_string(clips.size() - requests));
            result.error = SttErrorCategory::ClipBudgetExceeded;
            result.text.clear();
            return result;
        }
        if (cancel_check && cancel_check()) {
            result.cancelled = true;
            result.error = SttErrorCategory::Cancelled;
            result.text.clear();
            return result;
        }
        const std::vector<float> clip_pcm(audio_pcm.begin() + static_cast<std::ptrdiff_t>(clip.begin),
                                          audio_pcm.begin() +
                                              static_cast<std::ptrdiff_t>(clip.begin + clip.frames));
        HttpRequest request = BuildElevenLabsRequest(clip_pcm, settings_.sample_rate, options);
        request.timeout_ms = settings_.timeout_ms;
        SttAttemptStats attempt;
        attempt.provider = "elevenlabs";
        attempt.bytes_sent = request.body.size();
        const auto started = std::chrono::steady_clock::now();
        HttpResponse response;
        try {
            // W07-2: pass the cancel check down so a cancel that lands while
            // Post blocks aborts the in-flight request (the R19-2 token
            // seam - see the poll-function Post in IHttpTransport) instead
            // of being noticed only between clips.
            response = transport_.Post(request, cancel_check);
        } catch (const HttpTransportError& error) {
            // W07-2: an aborted transfer must surface as Cancelled, not as
            // a cloud failure (same shape as OpenRouterProvider, R19-2).
            const bool cancelled = cancel_check && cancel_check();
            attempt.error = cancelled
                                ? SttErrorCategory::Cancelled
                                : (error.Kind() == HttpTransportErrorKind::Timeout
                                       ? SttErrorCategory::Timeout
                                       : SttErrorCategory::Network);
            attempt.latency = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started);
            attempt.detail = lwf::RedactSecret(lwf::RedactAuthValues(error.what()),
                                               settings_.api_key);
            result.attempts.push_back(attempt);
            LogAttempt(attempt);
            result.error = attempt.error;
            if (cancelled) {
                result.cancelled = true;
            }
            result.text.clear();
            return result;
        } catch (const std::exception& error) {
            const bool cancelled = cancel_check && cancel_check();
            attempt.error =
                cancelled ? SttErrorCategory::Cancelled : SttErrorCategory::Network;
            attempt.latency = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started);
            attempt.detail = lwf::RedactSecret(lwf::RedactAuthValues(error.what()),
                                               settings_.api_key);
            result.attempts.push_back(attempt);
            LogAttempt(attempt);
            result.error = attempt.error;
            if (cancelled) {
                result.cancelled = true;
            }
            result.text.clear();
            return result;
        }
        attempt.http_status = response.status;
        attempt.bytes_received = response.body.size();
        attempt.latency = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        attempt.request_id = RequestIdOf(response);
        ElevenLabsSuccess success;
        ElevenLabsFailure failure;
        if (ParseElevenLabsResponse(response.status, response.body, attempt.request_id, success,
                                    failure)) {
            attempt.error = SttErrorCategory::None;
            result.attempts.push_back(attempt);
            LogAttempt(attempt);
            AppendText(text, success.text);
            ++requests;
            continue;
        }
        attempt.error = failure.category;
        attempt.detail = lwf::RedactSecret(lwf::RedactAuthValues(failure.detail),
                                           settings_.api_key);
        result.attempts.push_back(attempt);
        LogAttempt(attempt);
        result.error = failure.category;
        result.text.clear();
        return result;
    }
    result.text = text;
    result.success = true;
    result.error = SttErrorCategory::None;
    return result;
}
