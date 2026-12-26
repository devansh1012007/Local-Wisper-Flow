// Issue #53: keep the last recording and retry after a failure. Engine-level
// pins with the shared fakes (ProcessOne-driven, same-thread) for the holder
// lifecycle: a SttFailed session holds its STT-bound clip (bounded, single
// slot, content-exact), the Retry event re-transcribes through the CURRENT
// provider and delivers through the normal pipeline, deliberate discards
// (cancel) and successful sessions hold nothing, a later failed session
// replaces the clip, Stop clears the memory, and a router-backed engine
// re-routes at retry time after a live provider switch.

#include "EngineHarness.h"
#include "Fakes.h"

#include "core/DictationEngine.h"
#include "core/SttRouter.h"

#include <doctest/doctest.h>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace lwf_test;

constexpr std::size_t kSpeakSamples = 4 * kChunkSamples;          // Speak() default
constexpr std::int64_t kSpeakDurationMs = kSpeakSamples * 1000 / 16000;

// The scripted cloud provider for the router-backed retry tests: fail (a
// Server-category result) until the test flips it, then succeed with `reply`.
class ScriptedCloudStt final : public ISttProvider {
public:
    SttTranscription Transcribe(const std::vector<float>&, const SttCancelCheck&) override {
        ++calls;
        SttTranscription result;
        result.success = !fail;
        result.text = reply;
        if (fail) {
            result.error = SttErrorCategory::Server;
        }
        return result;
    }

    int calls = 0;
    bool fail = true;
    std::string reply;
};

}  // namespace

TEST_CASE("an stt failure holds the clip and surfaces retry availability (#53)") {
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::SttFailed);
    // The failed dictation's audio is unrecovered - the holder takes it.
    CHECK(engine->RetryAvailable());
    REQUIRE(h.sink.retry_available.size() == 1);
    CHECK(h.sink.retry_available[0] == true);
    CHECK(HasStatus(h.sink.statuses, "retry available: last failed dictation held in memory"));
    CHECK(h.injector.injected.empty());

    // Bounded content match: the held clip is the exact STT-bound slice the
    // failed call saw (default max_recording_ms far exceeds the 320 ms
    // session, so nothing is clamped).
    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].size() == kSpeakSamples);
}

TEST_CASE("retry re-transcribes the held clip and injects the result (#53)") {
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(engine->RetryAvailable());

    // The provider recovers (a restart, a model swap, a transient stall) -
    // FakeStt returns text this time.
    h.stt.fail_transcribe = false;
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK(engine->LastText() == "hello world");
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.stt.transcribe_count == 2);  // the failed call + the retry
    // Same clip, byte for byte - the retry is deterministic over held audio.
    REQUIRE(h.stt.received_pcm.size() == 2);
    CHECK(h.stt.received_pcm[1] == h.stt.received_pcm[0]);
    // The recovery went through the normal pipeline: history report, delivery
    // signal, honest duration from the clip's own span. `raw` is the
    // hallucination-filtered transcript (trimmed, inner spacing kept) - the
    // same shape a live session reports.
    REQUIRE(h.sink.results.size() == 1);
    CHECK(h.sink.results[0].text == "hello world");
    CHECK(h.sink.results[0].raw == "hello   world");
    CHECK(h.sink.results[0].duration_ms == kSpeakDurationMs);
    CHECK(HasStatus(h.sink.statuses, "injected: text ready"));
    // The slot is released and the availability toggle flipped off.
    CHECK_FALSE(engine->RetryAvailable());
    REQUIRE(h.sink.retry_available.size() == 2);
    CHECK(h.sink.retry_available[1] == false);
}

TEST_CASE("a failed retry keeps the clip for another attempt (#53)") {
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(engine->RetryAvailable());

    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);

    // Honest second failure; the clip stays held (single slot, bounded -
    // keep until replaced or engine stop) so another retry after another
    // provider/settings change remains possible.
    REQUIRE(h.sink.errors.size() == 2);
    CHECK(h.sink.errors[1] == ErrorCode::SttFailed);
    CHECK(engine->RetryAvailable());
    REQUIRE(h.sink.retry_available.size() == 1);  // no re-announce on keep
    CHECK(h.injector.injected.empty());
    CHECK(h.stt.transcribe_count == 2);

    // Third time succeeds - the same clip is still there to recover.
    h.stt.fail_transcribe = false;
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK_FALSE(engine->RetryAvailable());
}

TEST_CASE("cancel and successful sessions hold no clip (#53)") {
    // A cancel is a deliberate discard - nothing is held for it.
    Harness h;
    auto engine = MakeEngine(h);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::Cancel);
    engine->ProcessOne(0);

    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.sink.retry_available.empty());
    CHECK_FALSE(engine->RetryAvailable());
    CHECK_FALSE(HasStatus(h.sink.statuses, "retry available"));

    // A successful session injects its text - nothing is unrecovered.
    PressAndSpeak(h, *engine);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.sink.retry_available.empty());
    CHECK_FALSE(engine->RetryAvailable());
}

TEST_CASE("a later failed session replaces the held clip (#53)") {
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);  // 4 chunks -> 2048 samples held
    REQUIRE(engine->RetryAvailable());

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak(6);
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);  // 6 chunks -> 3072 samples held
    REQUIRE(h.sink.retry_available.size() == 2);
    CHECK(h.sink.retry_available[1] == true);
    h.stt.fail_transcribe = false;
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);
    REQUIRE(h.injector.injected.size() == 1);
    REQUIRE(h.stt.received_pcm.size() == 3);
    CHECK(h.stt.received_pcm[2].size() == 6 * kChunkSamples);
}

TEST_CASE("the held clip is bounded by max_recording_ms (#53)") {
    Harness h;
    h.settings.max_recording_ms = 320;  // 320 ms at 16 kHz = 5120 samples
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);

    // 16 chunks x 80 ms = 1280 ms of speech (8192 samples) - longer than
    // the cap, so the holder keeps the most recent cap-worth.
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    std::vector<float> session;
    for (int i = 0; i < 16; ++i) {
        h.clock.Advance(80);
        const std::vector<float> chunk(kChunkSamples, 0.05f * static_cast<float>(i + 1));
        session.insert(session.end(), chunk.begin(), chunk.end());
        h.capture.Append(chunk);
    }
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    REQUIRE(engine->RetryAvailable());

    h.stt.fail_transcribe = false;
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);

    REQUIRE(h.stt.received_pcm.size() == 2);
    REQUIRE(h.stt.received_pcm[1].size() == 5120);
    // The kept slice is the TAIL of the session (the final words), not the
    // head: the last 5120 of the 8192 samples, exact content.
    const std::vector<float> expected(session.end() - 5120, session.end());
    CHECK(h.stt.received_pcm[1] == expected);
}

TEST_CASE("engine Stop clears the held clip from memory (#53)") {
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(engine->RetryAvailable());

    engine->Stop();
    CHECK_FALSE(engine->RetryAvailable());
    // Privacy: nothing is re-announced at shutdown and no clip survives a
    // stopped engine - memory-only, gone with the engine.
    CHECK(h.sink.retry_available.size() == 1);
}

TEST_CASE("retry without a held clip is an honest no-op (#53)") {
    Harness h;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);

    CHECK(HasStatus(h.sink.statuses, "nothing to retry"));
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.injector.injected.empty());
    CHECK(h.sink.retry_available.empty());
}

TEST_CASE("mic loss whose partial also fails stt holds the clip (#53)") {
    // #26 keeps the partial and transcribes it; when THAT transcription
    // fails too, the partial is the unrecovered failed dictation - the
    // holder takes it, so a retry can recover even a mic-loss session.
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    h.capture.device_lost.store(true);
    engine->ProcessOne(0);  // Tick -> HandleMicLost -> StopAndTranscribe

    REQUIRE(h.sink.errors.size() == 2);
    CHECK(h.sink.errors[0] == ErrorCode::MicLost);
    CHECK(h.sink.errors[1] == ErrorCode::SttFailed);
    CHECK(engine->RetryAvailable());

    h.stt.fail_transcribe = false;
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
}

TEST_CASE("a paused engine drops the retry event (#53)") {
    // Retry injects text, so it rides the dictation_enabled gate like
    // PasteLast - a paused daemon must not inject.
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(engine->RetryAvailable());

    engine->SetDictationEnabled(false);  // posts the pause-cancel
    engine->ProcessOne(0);               // drains it (a no-op at IDLE)
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);  // dropped by the gate

    CHECK(h.stt.transcribe_count == 1);  // the retry never reached STT
    CHECK(h.injector.injected.empty());
    CHECK_FALSE(HasStatus(h.sink.statuses, "nothing to retry"));
    CHECK(engine->RetryAvailable());  // the clip survives the pause
}

TEST_CASE("a stale pause cancel does not poison a later retry (#53 P1)") {
    // Pre-fixer: the pause posts its Cancel (RequestCancel flips the flag at
    // post time) and the drained event is a no-op at IDLE, so the flag
    // survives the pause; the next retry then discarded its recovered
    // transcript with "cancelled during retry". HandleRetry now clears the
    // flag at entry - the same reset rationale as BeginCapture.
    Harness h;
    h.stt.fail_transcribe = true;
    auto engine = MakeEngine(h);
    PressAndSpeak(h, *engine);
    REQUIRE(engine->RetryAvailable());

    engine->SetDictationEnabled(false);  // posts the pause-cancel, flag set
    engine->ProcessOne(0);                // drained - a no-op at IDLE, flag stays
    engine->SetDictationEnabled(true);    // unpause (posts nothing)

    h.stt.fail_transcribe = false;
    engine->PostEvent(EngineEventType::Retry);
    engine->ProcessOne(0);

    // The recovered transcript is injected, not discarded.
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "hello world");
    CHECK_FALSE(HasStatus(h.sink.statuses, "cancelled during retry"));
    CHECK_FALSE(engine->RetryAvailable());
}

TEST_CASE("retry re-routes through the current provider after a switch (#53)") {
    // The engine's stt_ reference is the live SttRouter; retry re-asks it, so
    // a provider switch made after the failure routes the held clip through
    // whatever is configured at retry time - here from the (failing) cloud
    // to local, without re-uploading.
    Harness h;
    std::string provider = "gnani";
    auto local = std::make_unique<FakeStt>();
    local->fail_transcribe = true;
    FakeStt* local_ptr = local.get();
    auto cloud = std::make_unique<ScriptedCloudStt>();
    ScriptedCloudStt* cloud_ptr = cloud.get();
    SttRoutingConfig config;
    config.cloud_provider_name = "gnani";
    config.provider_source = [&provider] { return provider; };
    config.consent_source = [] { return true; };
    config.api_key_source = [] { return std::string("key-1"); };
    SttRouter router(std::move(local), std::move(cloud), config);
    DictationEngine engine(h.capture, &h.vad, router, h.pipeline, h.injector, h.fsm, h.clock,
                           h.sink, h.settings);

    // Session: the cloud attempt fails (latched for the utterance), the
    // local fallback fails too - the both-providers-failed shape the issue
    // calls a failed dictation. The clip is held.
    PressAndSpeak(h, engine);
    REQUIRE(cloud_ptr->calls == 1);
    REQUIRE(local_ptr->transcribe_count == 1);
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::SttFailed);
    REQUIRE(engine.RetryAvailable());

    // The user switches stt_provider to local while the daemon runs (the
    // live source flips, exactly like a settings reload).
    provider = "local";
    local_ptr->fail_transcribe = false;
    local_ptr->transcript = "recovered by the local provider";
    engine.PostEvent(EngineEventType::Retry);
    engine.ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "recovered by the local provider");
    // Current routing honored: the retry went to local (which now
    // transcribes), and the cloud was not asked again after the switch.
    CHECK(cloud_ptr->calls == 1);
    CHECK(local_ptr->transcribe_count == 2);
    CHECK_FALSE(engine.RetryAvailable());
}

TEST_CASE("a same-provider retry can use the cloud again after it recovers (#53)") {
    // A retry is a fresh transcription attempt, not a continuation of the
    // failed utterance: the router's per-utterance cloud latch is reset at
    // retry time (OnUtteranceBegin), so a transient cloud failure does not
    // pin every future retry to the local provider.
    Harness h;
    auto local = std::make_unique<FakeStt>();
    local->fail_transcribe = true;  // local stays broken the whole time
    FakeStt* local_ptr = local.get();
    auto cloud = std::make_unique<ScriptedCloudStt>();
    ScriptedCloudStt* cloud_ptr = cloud.get();
    cloud_ptr->fail = true;
    cloud_ptr->reply = "cloud recovered the clip";
    SttRoutingConfig config;
    config.cloud_provider_name = "gnani";
    config.provider_source = [] { return std::string("gnani"); };
    config.consent_source = [] { return true; };
    config.api_key_source = [] { return std::string("key-1"); };
    SttRouter router(std::move(local), std::move(cloud), config);
    DictationEngine engine(h.capture, &h.vad, router, h.pipeline, h.injector, h.fsm, h.clock,
                           h.sink, h.settings);

    // Both providers fail - the clip is held with the cloud latched off.
    PressAndSpeak(h, engine);
    REQUIRE(cloud_ptr->calls == 1);
    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::SttFailed);
    REQUIRE(engine.RetryAvailable());

    // The cloud outage ends; the local model is still broken.
    cloud_ptr->fail = false;
    engine.PostEvent(EngineEventType::Retry);
    engine.ProcessOne(0);

    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.injector.injected[0] == "cloud recovered the clip");
    CHECK(cloud_ptr->calls == 2);  // retried in the cloud, not latched to local
    CHECK(local_ptr->transcribe_count == 1);  // local never called again
}
