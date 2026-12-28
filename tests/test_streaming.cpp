#include "Fakes.h"

#include "EngineHarness.h"
#include "core/IToneFeedback.h"
#include "core/StreamingDictation.h"

#include <doctest/doctest.h>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lwf_test;

// Drive-loop note (P1-5, TSan): every case here that asserts exact
// commit/transcription counts drives the engine entirely through
// ProcessOne() on the test thread - no Start()ed worker thread. The
// started-worker Run() loop keeps coverage in test_resilience ("mic lost")
// and test_privacy (no order-sensitive assertions). Since R21-1 serialized
// the streaming commit decision (engine commit_mutex_), a started worker is
// deterministic too: "started worker commits a pause exactly once and
// preserves the tail" below drives a commit-inducing pause while the worker
// runs and asserts the no-duplicate/no-loss invariant under both ticking
// threads. The remaining single-threaded cases stay as they are - exact
// count assertions on the same thread remain the tightest regression
// harness for the commit/fallback logic itself. The N-5 quit/restart cases
// at the bottom of this file also run a started worker; they only poll
// states and atomic/mutex-guarded counters and read the plain test-fake
// vectors after engine.Stop() (join happens-before).

class ScriptedSegmentStt final : public IInferenceProvider {
public:
    std::vector<std::string> replies;
    std::vector<int> sleep_ms;
    std::vector<std::string> prompts;
    int fail_at = -1;
    int calls = 0;
    std::atomic<bool> cancel_requested{false};

    std::string Transcribe(const std::vector<float>&) override {
        const int index = calls++;
        if (index < static_cast<int>(sleep_ms.size()) && sleep_ms[index] > 0) {
            int remaining = sleep_ms[index];
            while (remaining > 0) {
                if (cancel_requested.load()) {
                    throw std::runtime_error("segment cancelled");
                }
                const int slice = remaining < 10 ? remaining : 10;
                std::this_thread::sleep_for(std::chrono::milliseconds(slice));
                remaining -= slice;
            }
        }
        if (index == fail_at) {
            throw std::runtime_error("segment failed");
        }
        return index < static_cast<int>(replies.size()) ? replies[index] : std::string();
    }

    std::string TranscribeWithPrompt(const std::vector<float>& pcm,
                                     const std::string& prompt) override {
        prompts.push_back(prompt);
        return Transcribe(pcm);
    }

    std::string ProcessText(const std::string& text, const std::string&) override { return text; }

    void RequestCancel() override { cancel_requested.store(true); }
};

TEST_CASE("join texts handles empty sides punctuation and spacing") {
    CHECK(StreamingDictator::JoinTexts("", "") == "");
    CHECK(StreamingDictator::JoinTexts("hello", "") == "hello");
    CHECK(StreamingDictator::JoinTexts("", "world") == "world");
    CHECK(StreamingDictator::JoinTexts("hello", "world") == "hello world");
    CHECK(StreamingDictator::JoinTexts("  hello  ", "  world  ") == "hello world");
    CHECK(StreamingDictator::JoinTexts("hello", ".") == "hello.");
    CHECK(StreamingDictator::JoinTexts("is it here", "?") == "is it here?");
    CHECK(StreamingDictator::JoinTexts("wait", ", then go") == "wait, then go");
    CHECK(StreamingDictator::JoinTexts("hello   ", "world") == "hello world");
}

TEST_CASE("truncate context keeps the tail and caps length") {
    CHECK(StreamingDictator::TruncateContext("") == "");
    CHECK(StreamingDictator::TruncateContext("short") == "short");
    const std::string long_text = "word0 word1 word2 word3 word4 word5 word6 word7";
    const std::string cut = StreamingDictator::TruncateContext(long_text, 20);
    CHECK(cut.size() <= 20);
    CHECK(cut.find("word0") == std::string::npos);
    CHECK(long_text.find(cut) != std::string::npos);
    CHECK(StreamingDictator::TruncateContext("exactlytwentychars!", 20) == "exactlytwentychars!");
}

TEST_CASE("segments are transcribed in strict fifo order despite reversed delays") {
    ScriptedSegmentStt stt;
    stt.replies = {"alpha", "beta", "gamma"};
    stt.sleep_ms = {150, 80, 0};

    StreamingDictator dictator(stt);
    dictator.Begin();
    dictator.CommitSegment(std::vector<float>(512, 0.1f));
    dictator.CommitSegment(std::vector<float>(512, 0.2f));
    dictator.CommitSegment(std::vector<float>(512, 0.3f));
    std::string out;
    const bool ok = dictator.Finish({}, out);
    CHECK(ok);
    CHECK(out == "alpha beta gamma");
    CHECK(dictator.CommittedCount() == 3);
}

TEST_CASE("context prompt carries the previous segment tail") {
    ScriptedSegmentStt stt;
    stt.replies = {"first segment result words", "second segment result"};

    StreamingDictator dictator(stt);
    dictator.Begin();
    dictator.CommitSegment(std::vector<float>(512, 0.1f));
    dictator.CommitSegment(std::vector<float>(512, 0.2f));
    std::vector<float> tail(512, 0.3f);
    std::string out;
    CHECK(dictator.Finish(tail, out));
    REQUIRE(stt.prompts.size() == 3);
    CHECK(stt.prompts[0].empty());
    CHECK(stt.prompts[1] == "first segment result words");
    CHECK(stt.prompts[2] == "second segment result");
    CHECK(out == "first segment result words second segment result");
}

TEST_CASE("segment failure makes finish fail so the engine can fall back") {
    ScriptedSegmentStt stt;
    stt.replies = {"alpha", "beta"};
    stt.fail_at = 1;

    StreamingDictator dictator(stt);
    dictator.Begin();
    dictator.CommitSegment(std::vector<float>(512, 0.1f));
    dictator.CommitSegment(std::vector<float>(512, 0.2f));
    std::string out;
    CHECK_FALSE(dictator.Finish({}, out));
}

TEST_CASE("cancel discards in-flight work and finish returns false quickly") {
    ScriptedSegmentStt stt;
    stt.replies = {"slow"};
    stt.sleep_ms = {400};

    StreamingDictator dictator(stt);
    dictator.Begin();
    dictator.CommitSegment(std::vector<float>(512, 0.1f));
    const auto begin = std::chrono::steady_clock::now();
    dictator.Cancel();
    std::string out;
    CHECK_FALSE(dictator.Finish({}, out));
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    // CI-safety margin (was 300ms): the bounded wait in Finish() must still
    // beat the 400ms in-flight sleep - that is the R06-4 invariant - but a
    // loaded runner needs headroom above the ~20ms wait slice.
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() < 380);
}

TEST_CASE("begin resets state between sessions") {
    ScriptedSegmentStt stt;
    stt.replies = {"one", "two"};

    StreamingDictator dictator(stt);
    dictator.Begin();
    dictator.CommitSegment(std::vector<float>(512, 0.1f));
    std::string out;
    REQUIRE(dictator.Finish({}, out));
    CHECK(out == "one");

    dictator.Begin();
    CHECK(dictator.CommittedCount() == 0);
    std::string out2;
    REQUIRE(dictator.Finish({}, out2));
    CHECK(out2.empty());
}

TEST_CASE("partial observer reports the accumulated committed text per segment") {
    // Issue #52 (#52 live partial transcript), streamer level: one
    // notification per committed segment, carrying the accumulated text of
    // the segments committed so far (never the in-flight segment, never
    // the tail). Finish() drains the queue before returning and the
    // observer runs inside the streamer's locked region, so every
    // notification has landed by the time Finish() returns; the destructor
    // joins the worker before the assertions read the vector.
    ScriptedSegmentStt stt;
    stt.replies = {"alpha", "beta", "gamma"};
    std::vector<std::string> observed;
    {
        StreamingDictator dictator(stt, [&observed](const std::string& text) {
            observed.push_back(text);
        });
        dictator.Begin();
        dictator.CommitSegment(std::vector<float>(512, 0.1f));
        dictator.CommitSegment(std::vector<float>(512, 0.2f));
        dictator.CommitSegment(std::vector<float>(512, 0.3f));
        std::string out;
        CHECK(dictator.Finish({}, out));
        CHECK(out == "alpha beta gamma");
        CHECK(dictator.CommittedCount() == 3);
    }
    REQUIRE(observed.size() == 3);
    CHECK(observed[0] == "alpha");
    CHECK(observed[1] == "alpha beta");
    CHECK(observed[2] == "alpha beta gamma");
}

TEST_CASE("cancelled in-flight segment never reaches the partial observer") {
    // Issue #52: the cancel guard is what makes the clear final - once
    // Cancel() has taken the streamer's lock, the in-flight result is
    // discarded instead of notified, so no partial can arrive after it.
    ScriptedSegmentStt stt;
    stt.replies = {"slow"};
    stt.sleep_ms = {200};
    std::vector<std::string> observed;
    {
        StreamingDictator dictator(stt, [&observed](const std::string& text) {
            observed.push_back(text);
        });
        dictator.Begin();
        dictator.CommitSegment(std::vector<float>(512, 0.1f));
        dictator.Cancel();
        std::string out;
        CHECK_FALSE(dictator.Finish({}, out));
    }  // destructor joins: the in-flight transcription has returned and been
       // discarded by the cancel guard - the observer saw nothing.
    CHECK(observed.empty());
}

TEST_CASE("long utterance with a pause commits a segment and joins with the tail") {
    Harness h;
    h.stt.transcript = "hello world";
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    CHECK(engine->StreamedSegments() == 1);
    h.vad.SetSpeech(true);
    for (int i = 0; i < 20; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    for (int i = 0; i < 4; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE_FALSE(h.injector.injected.empty());
    CHECK(h.injector.injected.back() == "hello world hello world");
    CHECK(h.stt.transcribe_count == 2);
    CHECK(h.stt.prompts.size() == 2);
    CHECK(h.stt.prompts[0].empty());
    CHECK(h.stt.prompts[1] == "hello world");
}

TEST_CASE("short utterance never streams and runs a single one-shot transcription") {
    Harness h;
    h.settings.streaming_stt = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    CHECK(engine->StreamedSegments() == 0);
    CHECK(h.stt.transcribe_count == 1);
    REQUIRE_FALSE(h.injector.injected.empty());
}

TEST_CASE("pause shorter than the configured threshold does not commit a segment") {
    Harness h;
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 12; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(true);
    for (int i = 0; i < 10; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    for (int i = 0; i < 4; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    CHECK(engine->StreamedSegments() == 0);
    CHECK(h.stt.transcribe_count == 1);
}

TEST_CASE("streaming disabled keeps the one-shot path") {
    Harness h;
    h.settings.streaming_stt = false;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    CHECK(engine->StreamedSegments() == 0);
    CHECK(h.stt.transcribe_count == 1);
    REQUIRE_FALSE(h.injector.injected.empty());
}

// Issue #52 (#52 live partial transcript), engine level: bounded poll for
// committed-segment partials. The streamer transcribes on its own thread, so
// a mid-session partial (the issue's done-criterion: text appears while the
// dictation is still running, before the release) is awaited through the
// mutex-guarded RecordingSink::Partials() snapshot.
bool WaitForPartialCount(RecordingSink& sink, std::size_t non_empty_wanted,
                         int max_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        std::size_t non_empty = 0;
        for (const std::string& text : sink.Partials()) {
            if (!text.empty()) {
                ++non_empty;
            }
        }
        if (non_empty >= non_empty_wanted) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

TEST_CASE("live partial transcripts arrive per committed segment and only the final result is injected") {
    // Issue #52 engine pin: a long dictation split by pauses surfaces one
    // partial per committed segment (accumulated, mid-session), the session
    // end clears the line with an empty callback, and the injection path is
    // untouched - exactly one injection carrying the joined final result
    // (the partial text itself is never injected).
    Harness h;
    h.stt.transcript = "hello world";
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    CHECK(engine->StreamedSegments() == 1);
    // Text appears while the dictation is still running (before the release).
    REQUIRE(WaitForPartialCount(h.sink, 1));
    h.vad.SetSpeech(true);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    for (int i = 0; i < 26; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    CHECK(engine->StreamedSegments() == 2);
    REQUIRE(WaitForPartialCount(h.sink, 2));
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    const std::vector<std::string> partials = h.sink.Partials();
    REQUIRE(partials.size() == 3);
    CHECK(partials[0] == "hello world");
    CHECK(partials[1] == "hello world hello world");
    CHECK(partials[2].empty());  // session-end clear, before the injection
    // Final injection unaffected: one shot, the joined final text only.
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world hello world hello world");
    CHECK(h.stt.transcribe_count == 3);  // two committed segments plus the tail
}

TEST_CASE("cancel clears the live partial line and no partial follows the clear") {
    // Issue #52 done-criterion, cancel half: after a mid-session cancel the
    // sink observes the explicit clear callback (empty text) plus the
    // existing "cancelled" status, and no further partial arrives.
    Harness h;
    h.stt.transcript = "hello world";
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    CHECK(engine->StreamedSegments() == 1);
    REQUIRE(WaitForPartialCount(h.sink, 1));

    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);

    const std::vector<std::string> partials = h.sink.Partials();
    REQUIRE(partials.size() == 2);
    CHECK(partials[0] == "hello world");
    CHECK(partials[1].empty());  // the explicit clear callback
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
    // The clear is final: driving the (canceled) engine produces no further
    // partial, non-empty or otherwise.
    for (int i = 0; i < 20; ++i) {
        engine->ProcessOne(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(h.sink.Partials().size() == 2);
}

TEST_CASE("one-shot session without streaming never surfaces a partial callback") {
    // Issue #52: with streaming off nothing commits a segment, so the sink
    // sees no partial at all - not even the clear (the engine gates the
    // clear on a partial actually having been shown).
    Harness h;
    h.settings.streaming_stt = false;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    CHECK(h.sink.Partials().empty());
    CHECK(engine->StreamedSegments() == 0);
    REQUIRE_FALSE(h.injector.injected.empty());
}

TEST_CASE("segment failure falls back to one-shot transcription of the full buffer") {
    FakeClock clock;
    FakeAudioCapture capture;
    ScriptedVad vad{false};
    ScriptedSegmentStt stt;
    stt.replies = {"partial one", "partial two", "one-shot full text"};
    stt.fail_at = 1;
    PassthroughLlm llm;
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    RecordingInjector injector;
    DictationFSM fsm;
    RecordingSink sink;
    EngineSettings settings;
    settings.streaming_stt = true;
    settings.streaming_min_segment_ms = 3000;
    settings.streaming_pause_ms = 700;

    DictationEngine engine(capture, &vad, stt, pipeline, injector, fsm, clock, sink, settings);
    // Deterministic single-threaded drive (see the drive-loop note at the top
    // of this file): this case asserts exact counts, so no Start()ed worker.
    // The fallback it proves is fully exercised on this thread: commit 2
    // fails, Finish() fails, the engine re-transcribes the full buffer
    // one-shot and injects that text.
    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        capture.Append(voiced);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        capture.Append(silent);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(true);
    for (int i = 0; i < 100; ++i) {
        capture.Append(voiced);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(false);
    for (int i = 0; i < 26; ++i) {
        capture.Append(silent);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(true);
    for (int i = 0; i < 20; ++i) {
        capture.Append(voiced);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(false);
    for (int i = 0; i < 4; ++i) {
        capture.Append(silent);
        engine.ProcessOne(0);
    }
    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    // Issue #25: raw-fixture twin of FinishReleaseHangover - end the
    // session through the default 200 ms tail window.
    clock.Advance(201);
    engine.ProcessOne(0);

    CHECK(engine.StreamedSegments() == 2);
    CHECK(stt.calls == 3);
    REQUIRE_FALSE(injector.injected.empty());
    CHECK(injector.injected.back() == "one-shot full text");
    CHECK(fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("cancel during streaming discards partials and injects nothing") {
    Harness h;
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    h.stt.on_transcribe = [] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    };
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        h.capture.Append(voiced);
        engine->ProcessOne(0);
    }
    h.vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        h.capture.Append(silent);
        engine->ProcessOne(0);
    }
    CHECK(engine->StreamedSegments() == 1);
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(h.injector.injected.empty());
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
}

// R21-1: STT fake that records the sample count of every transcription call
// (streamed segments run on the StreamingDictator thread, the tail on the
// engine worker) so a test can assert committed + tail == total.
class SampleCountingStt final : public IInferenceProvider {
public:
    std::string reply = "hello world";

    std::string Transcribe(const std::vector<float>& pcm) override {
        std::lock_guard<std::mutex> lock(mutex_);
        sizes.push_back(pcm.size());
        return reply;
    }

    std::string TranscribeWithPrompt(const std::vector<float>& pcm,
                                     const std::string& prompt) override {
        std::lock_guard<std::mutex> lock(mutex_);
        prompts.push_back(prompt);
        sizes.push_back(pcm.size());
        return reply;
    }

    std::string ProcessText(const std::string& text, const std::string&) override { return text; }

    std::mutex mutex_;
    std::vector<std::size_t> sizes;
    std::vector<std::string> prompts;
};

// IB-33 (#33): the captured start-tone window in samples at the fake
// capture's 16 kHz rate - the head the engine masks out of every session
// whose start tone actually played (StartTone spec duration).
const std::size_t kStartToneWindowSamples =
    static_cast<std::size_t>(ToneGenerator::StartTone().duration_ms) * 16000 / 1000;

bool WaitForState(DictationFSM& fsm, State wanted, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (fsm.GetCurrentState() == wanted) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return fsm.GetCurrentState() == wanted;
}

// Tone sink whose count doubles as a "capture_.Start() has fully returned"
// barrier (the engine plays the start tone after Start) - it lets the test
// thread know the fake capture's recording buffer clear is complete before
// any audio is appended.
class BarrierTones final : public IToneFeedback {
public:
    void Play(const ToneGenerator::ToneSpec&, double) override {
        std::lock_guard<std::mutex> lock(mutex_);
        ++count_;
    }

    int Count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }

private:
    mutable std::mutex mutex_;
    int count_ = 0;
};

TEST_CASE("started worker commits a pause exactly once and preserves the tail") {
    // R21-1 regression: with the engine's worker thread running, Tick() runs
    // on two threads at once (the worker's Run() loop plus this thread's
    // ProcessOne() calls) and the streaming commit used to be an unguarded
    // check-then-act over silence_start_samples_/committed_samples_ - one
    // pause could commit twice. The commit decision is serialized in the
    // engine now, so exactly one segment commits, and the committed segment
    // plus the final tail account for every appended sample.
    FakeClock clock;
    FakeAudioCapture capture;
    ScriptedVad vad{false};
    SampleCountingStt stt;
    PassthroughLlm llm;
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    RecordingInjector injector;
    DictationFSM fsm;
    RecordingSink sink;
    EngineSettings settings;
    settings.streaming_stt = true;
    settings.streaming_min_segment_ms = 3000;
    settings.streaming_pause_ms = 700;

    DictationEngine engine(capture, &vad, stt, pipeline, injector, fsm, clock, sink, settings);
    BarrierTones tones;
    engine.SetToneFeedback(&tones);
    engine.Start();

    engine.PostEvent(EngineEventType::PttPress);
    REQUIRE(WaitForState(fsm, State::ARMED, std::chrono::seconds(2)));
    // The start tone fires after capture_.Start() returns, so once it lands
    // the fake capture's recording-buffer clear is complete and appends
    // cannot race it.
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (tones.Count() < 1 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(tones.Count() >= 1);
    }

    // 100 voiced chunks (3200 ms - clears streaming_min_segment_ms), then a
    // 26-chunk pause (832 ms - clears streaming_pause_ms).
    vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        capture.Append(voiced);
    }
    // Issue #31: the chunks sit in the transport ring until the worker's
    // Run() loop drains them (<=20 ms cadence). The fake VAD's speech flag
    // IS the chunk content, so it must stay speech until the drain has
    // scored EVERY voiced window: waiting for the ring to empty (with the
    // FSM already past onset) is the worker-side twin of the drain-point
    // turns the deterministic tests insert - only then may the flag flip
    // to the 26-chunk pause without misclassifying still-queued speech.
    {
        const auto drained = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((fsm.GetCurrentState() != State::CAPTURING || capture.RingSize() > 0) &&
               std::chrono::steady_clock::now() < drained) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(fsm.GetCurrentState() == State::CAPTURING);
        REQUIRE(capture.RingSize() == 0);
    }
    vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        capture.Append(silent);
    }

    // Ticking from this thread while the worker's Run() loop also Ticks is
    // the race the fix serializes; poll until the pause has committed.
    const auto commit_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (engine.StreamedSegments() != 1 &&
           std::chrono::steady_clock::now() < commit_deadline) {
        engine.ProcessOne(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(engine.StreamedSegments() == 1);

    engine.PostEvent(EngineEventType::PttRelease);
    // Issue #25: the release arms the tail window; only the worker's own
    // Tick() can end the session once the deadline passes, and the fake
    // clock never advances on its own - keep nudging it (atomic, safe while
    // the worker runs) until the FSM settles in IDLE.
    REQUIRE(AdvanceClockUntilIdle(clock, fsm));
    engine.Stop();

    // One streamed segment + one tail, disjoint, covering every sample. A
    // double commit would surface as a third transcription call whose size
    // overlaps the committed range (and as a duplicated "hello world").
    // IB-33 (#33): the first (head) segment drops the captured start-tone
    // window, so the slices cover every appended sample except that masked
    // head - the engine recorded the beep because the tone plays after
    // capture_.Start().
    REQUIRE(stt.sizes.size() == 2);
    CHECK(stt.sizes[0] == static_cast<std::size_t>(100) * kChunkSamples -
                               kStartToneWindowSamples);
    CHECK(stt.sizes[1] == static_cast<std::size_t>(26) * kChunkSamples);
    CHECK(stt.sizes[0] + stt.sizes[1] ==
          static_cast<std::size_t>(126) * kChunkSamples - kStartToneWindowSamples);
    REQUIRE(stt.prompts.size() == 2);
    CHECK(stt.prompts[0].empty());
    CHECK(stt.prompts[1] == "hello world");
    REQUIRE_FALSE(injector.injected.empty());
    CHECK(injector.injected.back() == "hello world hello world");
    CHECK(engine.StreamedSegments() == 1);
}

// IB-33 (#33): the tone-window trim lands where the head slice originates -
// the FIRST committed segment - and only there. The second segment and the
// tail start past a committed offset that already spans the window, so they
// arrive untouched. Deterministic single-threaded drive (see the drive-loop
// note at the top of this file): the exact sample counts are the assertion.
TEST_CASE("tone window is trimmed from the first streamed segment only") {
    FakeClock clock;
    FakeAudioCapture capture;
    ScriptedVad vad{false};
    SampleCountingStt stt;
    PassthroughLlm llm;
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    RecordingInjector injector;
    DictationFSM fsm;
    RecordingSink sink;
    EngineSettings settings;
    settings.streaming_stt = true;
    settings.streaming_min_segment_ms = 3000;
    settings.streaming_pause_ms = 700;

    DictationEngine engine(capture, &vad, stt, pipeline, injector, fsm, clock, sink, settings);
    BarrierTones tones;
    engine.SetToneFeedback(&tones);

    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    REQUIRE(tones.Count() == 1);  // the start tone played: the window is armed

    // First utterance: 100 voiced chunks (3200 ms) then a 26-chunk pause
    // (832 ms) commits the head segment [0, 51200).
    vad.SetSpeech(true);
    const std::vector<float> voiced(kChunkSamples, 0.3f);
    for (int i = 0; i < 100; ++i) {
        capture.Append(voiced);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(false);
    const std::vector<float> silent(kChunkSamples, 0.0f);
    for (int i = 0; i < 26; ++i) {
        capture.Append(silent);
        engine.ProcessOne(0);
    }
    CHECK(engine.StreamedSegments() == 1);

    // Second utterance commits [51200, 115712) - the inter-utterance
    // silence plus the voiced phase, all past the window: untrimmed.
    vad.SetSpeech(true);
    for (int i = 0; i < 100; ++i) {
        capture.Append(voiced);
        engine.ProcessOne(0);
    }
    vad.SetSpeech(false);
    for (int i = 0; i < 26; ++i) {
        capture.Append(silent);
        engine.ProcessOne(0);
    }
    CHECK(engine.StreamedSegments() == 2);

    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    // Issue #25 interplay: the tail STT call lands after the release window.
    clock.Advance(600);  // drain the default release_hangover_ms tail
    engine.ProcessOne(0);

    // 252 chunks recorded = 129024 samples; the only trim is the 960-sample
    // window off the first segment's head. The second segment spans the 26
    // trailing silent chunks of pause 1 plus the 100 voiced chunks (126
    // chunks); the tail is the final pause.
    REQUIRE(stt.sizes.size() == 3);
    CHECK(stt.sizes[0] == static_cast<std::size_t>(100) * kChunkSamples -
                               kStartToneWindowSamples);
    CHECK(stt.sizes[1] == static_cast<std::size_t>(126) * kChunkSamples);
    CHECK(stt.sizes[2] == static_cast<std::size_t>(26) * kChunkSamples);
    CHECK(stt.sizes[0] + stt.sizes[1] + stt.sizes[2] ==
          static_cast<std::size_t>(252) * kChunkSamples - kStartToneWindowSamples);
    REQUIRE_FALSE(injector.injected.empty());
    CHECK(fsm.GetCurrentState() == State::IDLE);
}

// N-5 helpers: bounded polls with the same convention as WaitForState above
// - deterministic outcome, generous deadline, 1 ms steps. Every counter they
// observe is atomic or mutex-guarded (Fakes.h concurrency contract).
bool WaitForToneCount(const BarrierTones& tones, int wanted) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (tones.Count() < wanted && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return tones.Count() >= wanted;
}

bool WaitForStopCount(const FakeAudioCapture& capture, int wanted) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    // RV-W7 N-5 nit: acquire pairs with Stop()'s release stores (see Fakes.h).
    while (capture.stop_count.load(std::memory_order_acquire) < wanted &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return capture.stop_count.load(std::memory_order_acquire) >= wanted;
}

// N-5 regression: a Quit event used to just break the Run() loop - running_
// stayed true, the worker was left finished-but-unjoined, the queue stayed
// open and the chunk sink stayed attached - so Start() after Quit
// early-returned on the running_ exchange and the engine looked alive while
// being dead (no worker, posted events never processed). The Quit path now
// performs the Stop()-equivalent teardown, which makes Quit-then-Start a
// defined restart: Start() joins the leftover worker, reopens the queue,
// re-attaches the sink and a full dictation works again.
TEST_CASE("quit stops the engine and start after quit restarts it") {
    Harness h;
    auto engine = MakeEngine(h);
    BarrierTones tones;
    engine->SetToneFeedback(&tones);
    engine->Start();

    // A full dictation first, so Quit arrives with the FSM idle - the state
    // callers quit from.
    engine->PostEvent(EngineEventType::PttPress);
    REQUIRE(WaitForState(h.fsm, State::ARMED, std::chrono::seconds(2)));
    REQUIRE(WaitForToneCount(tones, 1));
    h.Speak();
    REQUIRE(WaitForState(h.fsm, State::CAPTURING, std::chrono::seconds(2)));
    engine->PostEvent(EngineEventType::PttRelease);
    // Issue #25: keep nudging the fake clock past the tail-window deadline
    // until the worker's Tick ends the session.
    REQUIRE(AdvanceClockUntilIdle(h.clock, h.fsm));

    engine->PostEvent(EngineEventType::Quit);
    // The release path already stopped the device once; the Quit teardown
    // adds the second Stop() - the observable proof that the worker tore the
    // device down in-band instead of just exiting.
    REQUIRE(WaitForStopCount(h.capture, 2));

    // Restart with no intervening Stop(): Start() must join the finished
    // worker (a thread move-assign onto a joinable one would terminate),
    // reopen the queue and re-attach the chunk sink.
    engine->Start();

    engine->PostEvent(EngineEventType::PttPress);
    REQUIRE(WaitForState(h.fsm, State::ARMED, std::chrono::seconds(2)));
    REQUIRE(WaitForToneCount(tones, 2));
    h.Speak();
    REQUIRE(WaitForState(h.fsm, State::CAPTURING, std::chrono::seconds(2)));
    engine->PostEvent(EngineEventType::PttRelease);
    // Issue #25: keep nudging the fake clock past the tail-window deadline
    // until the worker's Tick ends the session.
    REQUIRE(AdvanceClockUntilIdle(h.clock, h.fsm));

    engine->Stop();  // joins the restarted worker; Fakes.h read barrier
    REQUIRE(h.injector.injected.size() == 2);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.injector.injected[1] == "hello world");
    CHECK(h.capture.start_count.load() == 2);
    CHECK_FALSE(h.capture.capturing.load());

    engine->Stop();  // a repeated Stop() after the restart cycle stays safe
    CHECK_FALSE(h.capture.capturing.load());
}

TEST_CASE("quit during capture releases the mic like stop does and stays restartable") {
    Harness h;
    auto engine = MakeEngine(h);
    BarrierTones tones;
    engine->SetToneFeedback(&tones);
    engine->Start();

    engine->PostEvent(EngineEventType::PttPress);
    REQUIRE(WaitForState(h.fsm, State::ARMED, std::chrono::seconds(2)));
    REQUIRE(WaitForToneCount(tones, 1));
    h.Speak();
    REQUIRE(WaitForState(h.fsm, State::CAPTURING, std::chrono::seconds(2)));

    engine->PostEvent(EngineEventType::Quit);
    // No release ran, so the ONLY capture stop so far is the Quit teardown's
    // own - pre-fix the mic stayed hot after an in-band quit.
    REQUIRE(WaitForStopCount(h.capture, 1));
    CHECK_FALSE(h.capture.capturing.load());
    // Same as Stop(): Quit does not unwind the FSM mid-session.
    CHECK(h.fsm.GetCurrentState() == State::CAPTURING);

    // Stop() directly after Quit joins the finished worker: the new Quit
    // teardown resets running_, so the pre-fix was_running-gated join (which
    // did join after a pre-fix Quit - Quit left running_ true) would skip it.
    engine->Stop();

    // The documented restart recipe for a warm FSM: a Cancel event returns
    // it to IDLE (ProcessOne still yields the pending event after Stop()
    // closed the queue), then the engine restarts cleanly.
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);
    REQUIRE(h.fsm.GetCurrentState() == State::IDLE);

    engine->Start();
    engine->PostEvent(EngineEventType::PttPress);
    REQUIRE(WaitForState(h.fsm, State::ARMED, std::chrono::seconds(2)));
    REQUIRE(WaitForToneCount(tones, 2));
    h.Speak();
    REQUIRE(WaitForState(h.fsm, State::CAPTURING, std::chrono::seconds(2)));
    engine->PostEvent(EngineEventType::PttRelease);
    // Issue #25: keep nudging the fake clock past the tail-window deadline
    // until the worker's Tick ends the session.
    REQUIRE(AdvanceClockUntilIdle(h.clock, h.fsm));
    engine->Stop();

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(h.capture.start_count.load() == 2);
    CHECK_FALSE(h.capture.capturing.load());
}

}
