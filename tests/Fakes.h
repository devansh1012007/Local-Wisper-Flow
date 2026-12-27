#pragma once

// Test fakes' concurrency contract (kink 4, 2026-12-19 - extends P1-5):
//
// SAFE TO TOUCH WHILE THE ENGINE WORKER THREAD RUNS:
//   FakeClock::Advance            (atomic now_ms_)
//   FakeAudioCapture::Append      (mutex-guarded buffer_, atomic counters)
//   FakeAudioCapture::RecordedAudio / RecordedSampleCount / GetRecordedAudio
//   FakeAudioCapture::Start/Stop/start_count/stop_count/capturing
//   FakeAudioCapture::recording/rolling_count (#47 rolling-capture pins -
//     the session-recording gate and the BeginRolling call counter)
//   FakeAudioCapture::start_failures / reinit_count / reinit_result
//     (#26 mic-recovery scripting - atomics, see the members below)
//   FakeAudioCapture::set_device_count (atomic; #48 mic-switch pin);
//     FakeAudioCapture::device_name is written by SetDeviceName on the
//     ENGINE WORKER thread (BeginCapture applies the pending switch) - read
//     it only after a synchronous ProcessOne() return or once the engine
//     is joined, same discipline as FakeStt::prompts
//   FakeAudioCapture::Start/Stop/start_count/stop_count/capturing/fail_start
//     (fail_start makes Start() throw - staging the engine's MicUnavailable
//     path - and flips back to let the next session succeed)
//   FakeAudioCapture::SetChunkSink (mutex-guarded sink_)
//   ScriptedVad::SetSpeech        (atomic speech_)
//   ScriptedVad::Reset / reset_count (atomic resets_, issue #21 pin)
//   FakeStt::transcribe_count / fail_transcribe (atomics)
//   FakeStt::prompts / last_audio / received_pcm (pushed on the caller's
//     thread only: the engine worker or the StreamingDictator thread - read
//     them after a synchronous ProcessOne() return or once the engine and
//     its streamer are joined/destroyed, same as RecordingSink::statuses)
//   FakeAudioCapture::device_lost (atomic; DeviceLost() reads it)
//   FakeAudioCapture::SetChunkSink (mutex-guarded sink_)
//   ScriptedVad::SetSpeech        (atomic speech_)
//   FakeStt::transcribe_count / fail_transcribe / last_pcm_samples (atomics)
//   FakeStt::prompts              (pushed on the caller's thread only)
//   ScriptedHttpTransport::Requests / Release / WaitForEntered / entered
//     (mutex- or atomic-guarded; the script and steps are set-before-use)
//
// SET-BEFORE-START ONLY (plain fields; the engine worker reads them -
// mutating them mid-run would be a real data race, so don't):
//   FakeStt::transcript, FakeStt::on_transcribe
//   RecordingInjector::fail / injected (read after the engine is stopped)
//   RecordingSink::statuses / errors / error_details / results (pushed by
//     the engine thread, read by the test after the worker is joined or
//     after a synchronous ProcessOne return - happens-before via join; the
//     issue #27 busy cue is the one status pushed synchronously by
//     whichever thread calls PostEvent, so a test that posts from another
//     thread must treat the vectors accordingly)
//   RecordingSink::Partials() / OnPartialTranscript (issue #52: partial
//     transcripts are pushed by the StreamingDictator worker thread - NOT
//     the engine thread - so the list is mutex-guarded and read through the
//     Partials() snapshot; safe to poll while a session runs, and an empty
//     entry is the clear callback)
//   ScriptedLlm::reply / fail / call_count / last_text / last_prompt
//   FakeAudioCapture::buffer_ is shared with the worker only via the
//     mutex-guarded methods above.

#include "core/ErrorCode.h"
#include "core/IAudioCapture.h"
#include "core/IClock.h"
#include "core/IEngineSink.h"
#include "core/HistoryStore.h"
#include "core/ILlmProvider.h"
#include "core/IInferenceProvider.h"
#include "core/ITextInjector.h"
#include "core/IVadProvider.h"
#include "stt/cloud/IHttpTransport.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace lwf_test {

class FakeClock final : public IClock {
public:
    std::int64_t NowMs() const override {
        return now_ms_.load(std::memory_order_relaxed);
    }
    void Advance(std::int64_t ms) {
        now_ms_.fetch_add(ms, std::memory_order_relaxed);
    }

private:
    // Tests call Advance() on the test thread while a started engine's worker
    // thread reads NowMs() in Tick(); an atomic keeps both sides TSan-clean
    // (P1-5) without changing any call site.
    std::atomic<std::int64_t> now_ms_{1'000'000};
};

class FakeAudioCapture : public IAudioCapture {
public:
    void Start() override {
        start_count.fetch_add(1, std::memory_order_relaxed);
        // #26 mic-recovery scripting: consume one scripted failure before
        // any state flips, so a failed Start() leaves the capture exactly
        // like a real device-start failure (not capturing, buffer intact).
        // Zero (default) keeps every pre-#26 test's Start() behavior.
        if (start_failures.load(std::memory_order_relaxed) > 0) {
            start_failures.fetch_sub(1, std::memory_order_relaxed);
            throw std::runtime_error("capture device start failed");
        }
        // Mic-unavailable staging (#44): a device that cannot open throws from
        // Start(), routing the engine into its MicUnavailable failure path.
        // The counter counts attempts, failed or not, so tests can also pin
        // that a failed start was actually attempted.
        if (fail_start.load(std::memory_order_relaxed)) {
            throw std::runtime_error("no microphone");
        }
        capturing.store(true, std::memory_order_relaxed);
        // #47: Start() is the classic session begin - arm the session
        // recording (Append appends again) and reset its head.
        recording.store(true, std::memory_order_relaxed);
        const std::lock_guard<std::mutex> lock(mutex_);
        buffer_.clear();
    }

    // #26 mic-recovery scripting: counts calls and returns the scripted
    // verdict so a test can stage a device that re-opens on reinitialize
    // (true), fails to re-open (false), or supports no recovery at all (a
    // capture without the override - the IAudioCapture default is false).
    bool Reinitialize() override {
        reinit_count.fetch_add(1, std::memory_order_relaxed);
        const bool ok = reinit_result.load(std::memory_order_relaxed);
        // #47/#26 fidelity: a successful reinit ends with the device back and
        // healthy, exactly like MiniaudioCapture::Reinitialize() clears
        // device_lost_ (#47's rolling path reinitializes a device lost BETWEEN
        // sessions at the next press; without this the next Tick would
        // re-lose the freshly re-opened device).
        if (ok) {
            device_lost.store(false, std::memory_order_relaxed);
        }
        return ok;
    }

    // #48 (mic switch): mirrors MiniaudioCapture's shape - records the
    // requested device name, then re-opens through Reinitialize(), so the
    // existing reinit_result scripting also drives the switch verdict.
    // device_name is the observable "the device this capture is on now".
    bool SetDeviceName(const std::string& name) override {
        set_device_count.fetch_add(1, std::memory_order_relaxed);
        device_name = name;  // worker-thread write; see the contract above
        return Reinitialize();
    }

    void Stop() override {
        // RV-W7 N-5 nit: capture the flag (release) before the release counter bump.
        capturing.store(false, std::memory_order_release);
        // #47: Stop() closes the session-recording side with the device,
        // after the drain (the in-flight frames a Stop() delivers while the
        // engine still has the session path open still append, mirroring
        // MiniaudioCapture's #25 ordering).
        recording.store(false, std::memory_order_release);
        stop_count.fetch_add(1, std::memory_order_release);
    }

    // Issue #47 (pre-roll): the rolling-capture mirror of MiniaudioCapture's
    // BeginRolling() - the device stays "on" (capturing true, chunks keep
    // flowing to the sink so the engine's pre-roll ring keeps filling) while
    // nothing accumulates in the recorded buffer (the engine owns the
    // session audio while rolling). The cold path (device was stopped)
    // opens it and clears the buffer; the already-running path only closes
    // the recording side and leaves the buffer alone, so the ended
    // session's audio stays readable exactly like the real capture's.
    bool BeginRolling() override {
        rolling_count.fetch_add(1, std::memory_order_relaxed);
        if (!capturing.load(std::memory_order_relaxed)) {
            capturing.store(true, std::memory_order_relaxed);
            const std::lock_guard<std::mutex> lock(mutex_);
            buffer_.clear();
        }
        recording.store(false, std::memory_order_relaxed);
        return true;
    }

    std::vector<float> GetRecordedAudio() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_;
    }

    void SetChunkSink(IAudioChunkSink* sink) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        sink_ = sink;
    }

    // SampleRate is read by the engine worker thread; atomic so a test can
    // retarget it without racing (kink 4).
    int SampleRate() const override { return sample_rate.load(std::memory_order_relaxed); }

    // Test-thread drive hook: appends the chunk to the recording and then
    // hands it to the engine's chunk sink. A started engine's worker thread
    // calls GetRecordedAudio()/Start() concurrently with this, so the buffer
    // itself is guarded by a mutex (P1-5).
    void Append(const std::vector<float>& samples) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            // #47: the session-recording gate mirrors MiniaudioCapture -
            // chunks land in the recorded buffer only while a classic
            // session has it armed; while rolling (or stopped) the chunk
            // still flows to the sink, which is what feeds the engine's
            // pre-roll ring between sessions.
            if (recording.load(std::memory_order_relaxed)) {
                buffer_.insert(buffer_.end(), samples.begin(), samples.end());
            }
        }
        IAudioChunkSink* sink = nullptr;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            sink = sink_;
        }
        if (sink != nullptr) {
            sink->OnAudioChunk(samples.data(), samples.size());
        }
    }

    // Test-thread readout helpers; snapshot under the same mutex the engine
    // thread's Start()/GetRecordedAudio() path takes.
    std::vector<float> RecordedAudio() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_;
    }
    std::size_t RecordedSampleCount() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_.size();
    }

    std::atomic<int> start_count{0};
    std::atomic<int> stop_count{0};
    std::atomic<bool> capturing{false};
    // #47: the session-recording gate (true = Append accumulates the
    // buffer; Start arms it, Stop/BeginRolling close it). True by default so
    // a fake that is never Started keeps the pre-#47 append behavior for
    // tests that drive it bare.
    std::atomic<bool> recording{true};
    // #47: BeginRolling() call counter, for pins that the engine keeps the
    // mic open between dictations.
    std::atomic<int> rolling_count{0};
    std::atomic<int> sample_rate{16000};
    // #26 mic-recovery scripting (see Start()/Reinitialize() above).
    std::atomic<int> start_failures{0};
    std::atomic<int> reinit_count{0};
    std::atomic<bool> reinit_result{false};
    // #48 (mic switch): SetDeviceName call count (atomic), plus the capture's
    // current device - written by SetDeviceName on the engine worker thread
    // (read after the engine settles, per the contract at the top).
    std::atomic<int> set_device_count{0};
    std::string device_name;
    // Make the next Start() throw (atomic: the engine worker calls Start()).
    std::atomic<bool> fail_start{false};
    // Issue #25: the release-hangover arm and Tick()'s mic-lost poll both
    // read DeviceLost(); the fake starts healthy and a test flips this to
    // pin the dead-mic corners (release on a lost mic, mic lost inside an
    // armed tail window).
    std::atomic<bool> device_lost{false};

    bool DeviceLost() const override {
        return device_lost.load(std::memory_order_relaxed);
    }

private:
    mutable std::mutex mutex_;
    std::vector<float> buffer_;
    IAudioChunkSink* sink_ = nullptr;
};

class ScriptedVad final : public IVadProvider {
public:
    explicit ScriptedVad(bool speech) : speech_(speech) {}

    bool IsSpeech(const std::vector<float>&) override {
        // #47: count scored windows so tests can pin that pre-roll (ring)
        // audio is never handed to the VAD.
        calls_.fetch_add(1, std::memory_order_relaxed);
        return speech_;
    }

    // issue #21: BeginCapture() resets the provider once per session; the
    // atomic counter lets tests pin that seam without changing scoring.
    void Reset() override { resets_.fetch_add(1, std::memory_order_relaxed); }

    void SetSpeech(bool speech) { speech_ = speech; }

    int reset_count() const { return resets_.load(std::memory_order_relaxed); }
    // #47: windows handed to IsSpeech (audio-thread writes, test reads -
    // atomic per the Fakes contract).
    int calls() const { return calls_.load(std::memory_order_relaxed); }

private:
    std::atomic<bool> speech_;
    std::atomic<int> resets_{0};
    std::atomic<int> calls_{0};
};

class FakeStt final : public IInferenceProvider {
public:
    std::string transcript = "  hello   world  ";  // set-before-start only (see contract above)
    std::atomic<bool> fail_transcribe{false};
    std::atomic<int> transcribe_count{0};
    // Issue #25: sample count of the last Transcribe call, so a test can pin
    // exactly how much audio the engine handed to the provider (tail frames
    // delivered during the release hangover must be included).
    std::atomic<std::size_t> last_pcm_samples{0};

    std::string Transcribe(const std::vector<float>& pcm) override {
        received_pcm.push_back(pcm);
        transcribe_count.fetch_add(1, std::memory_order_relaxed);
        last_pcm_samples.store(pcm.size(), std::memory_order_relaxed);
        if (fail_transcribe.load(std::memory_order_relaxed)) {
            throw std::runtime_error("stt exploded");
        }
        if (on_transcribe) {
            on_transcribe();
        }
        return transcript;
    }

    std::string TranscribeWithPrompt(const std::vector<float>& pcm, const std::string& prompt) override {
        prompts.push_back(prompt);
        // #23: recorded so wrapper tests can pin verbatim audio forwarding;
        // same single-caller-thread contract as prompts above.
        last_audio = pcm;
        return Transcribe(pcm);
    }

    std::string ProcessText(const std::string& text, const std::string&) override { return text; }

    std::function<void()> on_transcribe;
    std::vector<std::string> prompts;
    std::vector<float> last_audio;
    // IB-33 (#33): pcm copies of every Transcribe/TranscribeWithPrompt call
    // so tests can pin the exact sample counts (and head content) the engine
    // hands to STT. Push discipline per the contract at the top of this file.
    std::vector<std::vector<float>> received_pcm;
};

class PassthroughLlm final : public ILlmProvider {
public:
    std::string Process(const std::string& text, const std::string&) override { return text; }
};

class RecordingInjector final : public ITextInjector {
public:
    bool fail = false;
    std::vector<std::string> injected;

    void InjectText(const std::string& text) override {
        if (fail) {
            throw std::runtime_error("injector exploded");
        }
        injected.push_back(text);
    }
};

class RecordingSink final : public IEngineSink {
public:
    std::vector<std::string> statuses;
    std::vector<ErrorCode> errors;
    std::vector<std::string> error_details;
    std::vector<HistoryEntry> results;
    // Issue #53: the structured retry-availability toggle, in order - read
    // after the engine worker is joined or after a synchronous ProcessOne
    // return (same discipline as statuses above).
    std::vector<bool> retry_available;

    void OnStatus(const std::string& message) override { statuses.push_back(message); }

    void OnError(ErrorCode code, const std::string& detail) override {
        errors.push_back(code);
        error_details.push_back(detail);
    }

    void OnDictationResult(const HistoryEntry& entry) override { results.push_back(entry); }

    // Issue #52 (#52 live partial transcript): arrives on the streamer
    // thread, so the list is guarded and read via the snapshot below; an
    // empty entry is the clear callback (cancel / session end).
    void OnPartialTranscript(const std::string& text) override {
        const std::lock_guard<std::mutex> lock(partials_mutex_);
        partials_.push_back(text);
    }

    void OnRetryAvailable(bool available) override { retry_available.push_back(available); }

    std::vector<std::string> Partials() const {
        const std::lock_guard<std::mutex> lock(partials_mutex_);
        return partials_;
    }

private:
    mutable std::mutex partials_mutex_;
    std::vector<std::string> partials_;
};

class ScriptedLlm final : public ILlmProvider {
public:
    std::string reply;
    std::string last_prompt;
    std::string last_text;
    int call_count = 0;
    bool fail = false;

    std::string Process(const std::string& text, const std::string& system_prompt) override {
        ++call_count;
        last_text = text;
        last_prompt = system_prompt;
        if (fail) {
            throw std::runtime_error("llm exploded");
        }
        return reply;
    }
};

// R19-2 fake transport for the llm/cloud seams. The cancel-token overload
// honors the token by throwing the same Network-kind transport error the
// real client produces when a transfer is aborted, so provider-level cancel
// classification (which checks its own flag first) can be exercised.
// next_response / fail_transport are set-before-use only.
class FakeHttpTransport final : public IHttpTransport {
public:
    HttpResponse next_response;
    bool fail_transport = false;
    int post_count = 0;
    HttpRequest last_request;

    HttpResponse Post(const HttpRequest& request) override {
        ++post_count;
        last_request = request;
        if (fail_transport) {
            throw HttpTransportError(HttpTransportErrorKind::Network, "fake transport failed");
        }
        return next_response;
    }

    HttpResponse Post(const HttpRequest& request, const std::atomic<bool>* cancel) override {
        if (cancel != nullptr && cancel->load()) {
            throw HttpTransportError(HttpTransportErrorKind::Network, "fake transport cancelled");
        }
        return Post(request);
    }
};

// N-3 (Wave-3 burndown, 2026-12-21): scriptable multi-step fake transport
// for the OpenRouter provider tests (tests/test_openrouter.cpp). The single-
// shot FakeHttpTransport above cannot express canned sequences, GET, or the
// cancel/timeout staging those tests need, so this class adds that without
// touching any existing fake. Strictly additive.
struct ScriptedHttpStep {
    int status = 200;
    std::string body;
    bool throw_timeout = false;  // raises HttpTransportError(Timeout)
    bool throw_network = false;  // raises HttpTransportError(Network)
    // Blocks until the provider's cancel token flips, then aborts the
    // transfer with the Network-kind error the real client raises for an
    // aborted transfer (R19-2). The wait is bounded so a broken test fails
    // instead of hanging.
    bool abort_on_cancel = false;
    // Blocks until Release() is called (in-flight / Busy-path staging).
    bool wait_for_release = false;
};

class ScriptedHttpTransport final : public IHttpTransport {
public:
    explicit ScriptedHttpTransport(std::vector<ScriptedHttpStep> steps)
        : steps_(std::move(steps)) {}

    HttpResponse Post(const HttpRequest& request) override { return Run(request, nullptr); }

    HttpResponse Post(const HttpRequest& request, const std::atomic<bool>* cancel) override {
        return Run(request, cancel);
    }

    HttpResponse Get(const HttpRequest& request) override { return Run(request, nullptr); }

    // Requests recorded in call order (Post and Get share the record).
    std::vector<HttpRequest> Requests() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

    // Number of scripted calls that have started (Post and Get together).
    int entered() const { return entered_.load(std::memory_order_acquire); }

    // Resolves once any scripted call has started; bounded so a broken test
    // fails instead of hanging. Thread-safe: the scripted call runs on the
    // thread under test.
    bool WaitForEntered(int max_ms) {
        for (int waited = 0; waited < max_ms; ++waited) {
            if (entered_.load(std::memory_order_acquire) > 0) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return entered_.load(std::memory_order_acquire) > 0;
    }

    // Unblocks a step staged with wait_for_release. Thread-safe.
    void Release() {
        {
            const std::lock_guard<std::mutex> lock(release_mutex_);
            released_ = true;
        }
        release_cv_.notify_all();
    }

private:
    HttpResponse Run(const HttpRequest& request, const std::atomic<bool>* cancel) {
        entered_.fetch_add(1, std::memory_order_release);
        ScriptedHttpStep step;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            requests_.push_back(request);
            if (index_ >= steps_.size()) {
                throw std::runtime_error("ScriptedHttpTransport: script exhausted");
            }
            step = steps_[index_++];
        }
        if (step.throw_timeout) {
            throw HttpTransportError(HttpTransportErrorKind::Timeout, "timed out");
        }
        if (step.throw_network) {
            throw HttpTransportError(HttpTransportErrorKind::Network, "connection reset");
        }
        if (step.abort_on_cancel) {
            for (int waited = 0; waited < 10000; ++waited) {
                if (cancel != nullptr && cancel->load(std::memory_order_acquire)) {
                    throw HttpTransportError(HttpTransportErrorKind::Network,
                                             "transfer aborted by cancel");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            throw HttpTransportError(HttpTransportErrorKind::Network,
                                     "cancel never arrived in ScriptedHttpTransport");
        }
        if (step.wait_for_release) {
            std::unique_lock<std::mutex> lock(release_mutex_);
            release_cv_.wait(lock, [this] { return released_; });
        }
        HttpResponse response;
        response.status = step.status;
        response.body.assign(step.body.begin(), step.body.end());
        return response;
    }

    mutable std::mutex mutex_;
    std::vector<ScriptedHttpStep> steps_;
    std::vector<HttpRequest> requests_;
    std::size_t index_ = 0;
    std::mutex release_mutex_;
    std::condition_variable release_cv_;
    bool released_ = false;
    std::atomic<int> entered_{0};
};

}
