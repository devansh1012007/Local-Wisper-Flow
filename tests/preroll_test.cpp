#include <doctest/doctest.h>

#include "audio/PreRollBuffer.h"

#include <vector>

TEST_CASE("pre-roll buffer keeps the most recent samples in order") {
    PreRollBuffer ring(4);
    const float a[] = {1.0f, 2.0f, 3.0f};
    ring.Write(a, 3);
    std::vector<float> out = ring.Snapshot();
    REQUIRE(out.size() == 3);
    CHECK(out[0] == 1.0f);
    CHECK(out[1] == 2.0f);
    CHECK(out[2] == 3.0f);
}

TEST_CASE("pre-roll buffer wraps and drops the oldest samples") {
    PreRollBuffer ring(4);
    const float a[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    ring.Write(a, 6);
    CHECK(ring.Size() == 4);
    std::vector<float> out = ring.Snapshot();
    REQUIRE(out.size() == 4);
    CHECK(out[0] == 3.0f);
    CHECK(out[1] == 4.0f);
    CHECK(out[2] == 5.0f);
    CHECK(out[3] == 6.0f);
}

TEST_CASE("pre-roll buffer snapshot of an empty ring is empty") {
    PreRollBuffer ring(300);
    CHECK(ring.Snapshot().empty());
    CHECK(ring.Size() == 0);
    CHECK(ring.Capacity() == 300);
}

TEST_CASE("pre-roll buffer clear resets contents") {
    PreRollBuffer ring(4);
    const float a[] = {9.0f, 8.0f};
    ring.Write(a, 2);
    ring.Clear();
    CHECK(ring.Size() == 0);
    CHECK(ring.Snapshot().empty());
    const float b[] = {7.0f};
    ring.Write(b, 1);
    std::vector<float> out = ring.Snapshot();
    REQUIRE(out.size() == 1);
    CHECK(out[0] == 7.0f);
}

// ---------------------------------------------------------------------------
// Issue #47 engine pins (FakeAudioCapture drive, same-thread ProcessOne):
// speak-before-press surviving with the pre-roll on, lost with it off, the
// snapshot's order and bound, cancel resetting the ring, FSM onset staying
// post-press only, the keep-open indicator, the tone-window interplay and
// the rolling-recovery seam. The harness defaults mirror EngineTypes
// (preroll off), so every "on" case flips it explicitly.
// ---------------------------------------------------------------------------

#include "EngineHarness.h"

#include "core/DictationEngine.h"
#include "core/EngineTypes.h"
#include "core/ErrorCode.h"
#include "core/IToneFeedback.h"
#include "core/ToneGenerator.h"

#include <memory>

namespace {

using namespace lwf_test;

// 350 ms at the harness capture's 16 kHz rate - the default ring bound.
constexpr std::size_t kPrerollDefaultSamples = 350 * 16000 / 1000;
// 1000 ms at 16 kHz - the clamped ceiling for any configured window.
constexpr std::size_t kPrerollMaxSamples = 1000 * 16000 / 1000;
// IB-33 (#33): the start/stop tone window in samples (both tones are 60 ms).
const std::size_t kToneWindowSamples =
    static_cast<std::size_t>(ToneGenerator::StopTone().duration_ms) * 16000 / 1000;

class RecordingTones final : public IToneFeedback {
public:
    void Play(const ToneGenerator::ToneSpec& spec, double volume) override {
        specs.push_back(spec);
        volumes.push_back(volume);
    }

    std::vector<ToneGenerator::ToneSpec> specs;
    std::vector<double> volumes;
};

// One distinct-valued chunk into the (rolling) capture - the chunk still
// flows to the engine's chunk sink, so with the pre-roll on it lands in the
// ring and a later press prepends it.
void FeedChunk(Harness& h, float value) {
    h.capture.Append(std::vector<float>(kChunkSamples, value));
}

}  // namespace

TEST_CASE("preroll on: the speech before the press reaches stt and the mic stays open") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);

    // The first Tick at IDLE opens the rolling capture and states it.
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load() == true);
    CHECK(h.capture.rolling_count.load() == 1);
    CHECK(CountStatusExact(h.sink.statuses, "pre-roll: microphone stays open between dictations") == 1);

    // Simultaneous press-and-speak: the first syllable lands BEFORE the
    // press, into the ring (never VAD-scored - see the FSM onset case).
    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::ARMED);  // not armed by the pre-roll
    h.Speak();  // four 0.3f chunks while the key is down
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    // The pre-press chunk survives at the head of the STT audio; the session
    // follows it. Default harness has no tone feedback, so nothing is trimmed.
    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    REQUIRE(pcm.size() == 5 * kChunkSamples);
    CHECK(pcm.front() == doctest::Approx(0.5f));
    CHECK(pcm[kChunkSamples - 1] == doctest::Approx(0.5f));
    CHECK(pcm[kChunkSamples] == doctest::Approx(0.3f));
    CHECK(pcm.back() == doctest::Approx(0.3f));
    REQUIRE(h.injector.injected.size() == 1);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);

    // Keep-open semantics: the session end returned to rolling mode - one
    // BeginRolling for the whole cycle, no Stop while the engine lives.
    CHECK(h.capture.rolling_count.load() == 1);
    CHECK(h.capture.stop_count.load() == 0);
    CHECK(h.capture.capturing.load() == true);
    CHECK(h.capture.start_count.load() == 0);  // never a classic Start()
}

TEST_CASE("preroll off (default): the speech before the press is lost") {
    Harness h;  // preroll_enabled defaults to false
    auto engine = MakeEngine(h);

    engine->ProcessOne(0);  // Tick at IDLE: nothing opens with the pre-roll off
    CHECK(h.capture.rolling_count.load() == 0);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.sink.statuses.empty());

    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);  // pre-press audio - no ring exists, dropped

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    // Only the post-press audio reaches STT - the first syllable is lost.
    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    REQUIRE(pcm.size() == 4 * kChunkSamples);
    CHECK(pcm.front() == doctest::Approx(0.3f));
    CHECK(pcm.back() == doctest::Approx(0.3f));
    CHECK(h.capture.start_count.load() == 1);  // the classic per-session Start()
}

TEST_CASE("the pre-roll snapshot is prepended oldest-first ahead of the session") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling

    // Two pre-press chunks with distinct values: the older (0.1) must come
    // first, the newer (0.2) second, the post-press audio last.
    h.vad.SetSpeech(true);
    FeedChunk(h, 0.1f);
    FeedChunk(h, 0.2f);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();  // 0.3f chunks
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    REQUIRE(pcm.size() == 6 * kChunkSamples);
    CHECK(pcm.front() == doctest::Approx(0.1f));
    CHECK(pcm[kChunkSamples - 1] == doctest::Approx(0.1f));
    CHECK(pcm[kChunkSamples] == doctest::Approx(0.2f));
    CHECK(pcm[2 * kChunkSamples - 1] == doctest::Approx(0.2f));
    CHECK(pcm[2 * kChunkSamples] == doctest::Approx(0.3f));
    CHECK(pcm.back() == doctest::Approx(0.3f));
}

TEST_CASE("the pre-roll ring is bounded by the 350 ms default window") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);

    // 20 chunks = 10240 samples through a 5600-sample ring: only the last
    // 5600 survive, and the snapshot's head lands inside chunk 9 (the 17th
    // dropped chunk's successor boundary math: 10240 - 5600 = 4640).
    h.vad.SetSpeech(true);
    for (int i = 0; i < 20; ++i) {
        FeedChunk(h, 0.1f * static_cast<float>(i + 1));
    }

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    REQUIRE(pcm.size() == kPrerollDefaultSamples + 4 * kChunkSamples);
    // Sample 4640 sits inside chunk 9 (value 1.0f): the oldest kept audio.
    CHECK(pcm.front() == doctest::Approx(1.0f));
    CHECK(pcm[kPrerollDefaultSamples - 1] == doctest::Approx(2.0f));
    CHECK(pcm[kPrerollDefaultSamples] == doctest::Approx(0.3f));
}

TEST_CASE("the pre-roll window clamps to 1000 ms when configured beyond it") {
    Harness h;
    h.settings.preroll_enabled = true;
    h.settings.preroll_ms = 2000;  // ClampPrerollMs caps the ring at 1000 ms
    auto engine = MakeEngine(h);

    h.vad.SetSpeech(true);
    for (int i = 0; i < 40; ++i) {  // 20480 samples > the 16000-sample cap
        FeedChunk(h, 0.1f * static_cast<float>(i + 1));
    }

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    // 16000 ring samples (not 32000), then the session audio.
    REQUIRE(pcm.size() == kPrerollMaxSamples + 4 * kChunkSamples);
    // 20480 - 16000 = 4480 -> sample 4480 lands inside chunk 8 (0.9f).
    CHECK(pcm.front() == doctest::Approx(0.9f));
}

TEST_CASE("preroll_ms zero never holds the mic open and keeps no ring") {
    Harness h;
    h.settings.preroll_enabled = true;
    h.settings.preroll_ms = 0;  // a zero window disables the feature
    auto engine = MakeEngine(h);

    engine->ProcessOne(0);  // Tick at IDLE: PreRollActive is false
    CHECK(h.capture.rolling_count.load() == 0);
    CHECK(h.capture.capturing.load() == false);
    CHECK_FALSE(HasStatus(h.sink.statuses, "pre-roll"));

    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);  // no ring: dropped

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].size() == 4 * kChunkSamples);
    CHECK(h.capture.start_count.load() == 1);  // classic session begin
}

TEST_CASE("a cancelled session resets the ring so its audio cannot leak forward") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling

    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);  // pre-roll for the doomed session

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::Cancel);  // mid-session cancel
    engine->ProcessOne(0);
    CHECK(HasStatus(h.sink.statuses, "cancelled"));
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.capture.capturing.load() == true);  // cancel returned to rolling

    // Between-session audio AFTER the cancel becomes the next pre-roll - the
    // cancelled session's 0.5f audio (ring and snapshot) must be gone.
    FeedChunk(h, 0.7f);

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    REQUIRE(pcm.size() == 5 * kChunkSamples);
    CHECK(pcm.front() == doctest::Approx(0.7f));  // the post-cancel audio
    CHECK(pcm[kChunkSamples] == doctest::Approx(0.3f));
    // The cancelled session's audio never reached STT.
    CHECK(pcm.front() != doctest::Approx(0.5f));
}

TEST_CASE("pre-roll audio never arms the fsm and cannot rescue a silent hold") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling

    // Loud SPEECH before the press - with VAD speech scripted true. If the
    // engine ever scored ring audio, the FSM would arm retroactively.
    h.vad.SetSpeech(true);
    FeedChunk(h, 0.3f);
    CHECK(h.vad.calls() == 0);  // ring audio is never handed to the VAD

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    // ARMED - the pre-roll's speech did not (and cannot) arm the FSM.
    CHECK(h.fsm.GetCurrentState() == State::ARMED);
    CHECK(h.vad.calls() == 0);  // still nothing scored: onset is post-press only

    // A hold over true silence: no post-press speech, no session energy - the
    // pre-roll's loud audio must not count as session audio_energy (#32).
    h.vad.SetSpeech(false);
    h.Silence();
    h.clock.Advance(300);  // past min_hold_ms so only the speech gate remains
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);

    CHECK(HasStatus(h.sink.statuses, "dictation discarded: no speech detected"));
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    // Only the two silence chunks were ever scored (windows), never the ring.
    CHECK(h.vad.calls() == 2);
}

TEST_CASE("disabling the pre-roll closes the rolling mic and says so") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling
    CHECK(h.capture.capturing.load() == true);

    EngineSettings off = h.settings;
    off.preroll_enabled = false;
    engine->SetSettings(off);
    engine->ProcessOne(0);  // Tick at IDLE: the manager closes the mic

    CHECK(h.capture.capturing.load() == false);
    CHECK(h.capture.stop_count.load() == 1);
    CHECK(h.capture.rolling_count.load() == 1);  // no reopen after closing
    CHECK(CountStatusExact(h.sink.statuses, "pre-roll: microphone closed between dictations") == 1);

    // And the paused engine does not keep the mic open either: re-enable and
    // pause - the manager must close it again.
    EngineSettings paused = h.settings;
    paused.dictation_enabled = false;
    engine->SetSettings(paused);
    // (Nothing is open to close after the disable above; re-open first.)
    EngineSettings on = h.settings;
    engine->SetSettings(on);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load() == true);
    engine->SetSettings(paused);
    engine->ProcessOne(0);
    CHECK(h.capture.capturing.load() == false);
    CHECK(h.capture.stop_count.load() == 2);
}

TEST_CASE("SetSettings keeps the collected ring on a re-run and swaps it on a change") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);

    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);

    // A re-run of the same pre-roll keys must not drop the collected audio.
    engine->SetSettings(h.settings);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].front() == doctest::Approx(0.5f));

    // A changed window swaps the ring: contents dropped, restart empty.
    EngineSettings changed = h.settings;
    changed.preroll_ms = 500;
    engine->SetSettings(changed);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    REQUIRE(h.stt.received_pcm.size() == 2);
    CHECK(h.stt.received_pcm[1].front() == doctest::Approx(0.3f));  // no pre-roll left
}

TEST_CASE("the hands-free toggle start prepends the pre-roll too") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling

    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);  // speech starts as the toggle flips

    engine->PostEvent(EngineEventType::Toggle);  // hands-free begin
    engine->ProcessOne(0);
    CHECK(engine->HandsFree());
    h.Speak();
    engine->PostEvent(EngineEventType::Toggle);  // hands-free end -> transcribe
    engine->ProcessOne(0);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);

    REQUIRE(h.stt.received_pcm.size() == 1);
    const std::vector<float>& pcm = h.stt.received_pcm[0];
    REQUIRE(pcm.size() == 5 * kChunkSamples);
    CHECK(pcm.front() == doctest::Approx(0.5f));
    CHECK(pcm[kChunkSamples] == doctest::Approx(0.3f));
}

TEST_CASE("the first streaming segment carries the pre-roll and the tail does not") {
    // Streaming mode (#47 x streaming_stt): the first committed segment
    // originates at the session head, so like the one-shot path it carries the
    // pre-roll snapshot - and it is the only slice that does, so the audio
    // reaches STT exactly once across the segment and the tail.
    Harness h;
    h.settings.preroll_enabled = true;
    h.settings.streaming_stt = true;
    h.settings.streaming_min_segment_ms = 3000;
    h.settings.streaming_pause_ms = 700;
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling

    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);  // the first syllable is pre-press, into the ring

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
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
    CHECK(engine->StreamedSegments() == 1);  // the pause committed a segment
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

    // Two STT calls: the committed segment, then the tail at Finish.
    REQUIRE(h.stt.transcribe_count == 2);
    REQUIRE(h.stt.received_pcm.size() == 2);
    const std::vector<float>& seg = h.stt.received_pcm[0];
    // 512 pre-roll samples ahead of the 100-chunk voiced run.
    REQUIRE(seg.size() == kChunkSamples + 100 * kChunkSamples);
    CHECK(seg.front() == doctest::Approx(0.5f));
    CHECK(seg[kChunkSamples - 1] == doctest::Approx(0.5f));
    CHECK(seg[kChunkSamples] == doctest::Approx(0.3f));
    CHECK(seg.back() == doctest::Approx(0.3f));
    // The tail is strictly audio from the committed offset onward - the
    // pre-roll already reached STT with the first segment, exactly once.
    const std::vector<float>& tail = h.stt.received_pcm[1];
    REQUIRE(tail.size() == 50 * kChunkSamples);
    CHECK(tail.front() == doctest::Approx(0.0f));  // the silent run after the pause
    CHECK(tail.back() == doctest::Approx(0.0f));
}

TEST_CASE("the start tone stays in the session head and the stop tone is masked from the ring") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);
    RecordingTones tones;
    engine->SetToneFeedback(&tones);
    engine->ProcessOne(0);  // open rolling

    // Session 1 with no pre-press audio: the STT audio is the session alone,
    // with the start tone's window (960 samples) trimmed off its head.
    h.vad.SetSpeech(true);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();  // 4 x 512 = 2048 session samples
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    REQUIRE(tones.specs.size() == 2);  // start + stop
    REQUIRE(h.stt.received_pcm.size() == 1);
    REQUIRE(h.stt.received_pcm[0].size() == 4 * kChunkSamples - kToneWindowSamples);
    CHECK(h.stt.received_pcm[0].front() == doctest::Approx(0.3f));

    // The stop tone played AFTER the session path closed, with the mic still
    // rolling: the engine masked its window off the ring feed. Two chunks
    // (1024 samples) minus the 960-sample mask leave only the last 64.
    FeedChunk(h, 0.9f);
    FeedChunk(h, 0.8f);

    // Session 2: the pre-roll carries the tail of the second chunk only -
    // the beep-free remainder - ahead of ITS tone-trimmed session head.
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.vad.SetSpeech(true);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    REQUIRE(tones.specs.size() == 4);  // start/stop for both sessions
    REQUIRE(h.stt.received_pcm.size() == 2);
    const std::vector<float>& pcm2 = h.stt.received_pcm[1];
    // 64 surviving ring samples + 2048 session samples - 960 trimmed.
    REQUIRE(pcm2.size() == 64 + 4 * kChunkSamples - kToneWindowSamples);
    CHECK(pcm2.front() == doctest::Approx(0.8f));
    CHECK(pcm2[63] == doctest::Approx(0.8f));
    CHECK(pcm2[64] == doctest::Approx(0.3f));
}

TEST_CASE("no stop-tone ring mask when no tone feedback is attached") {
    Harness h;
    h.settings.preroll_enabled = true;
    auto engine = MakeEngine(h);  // sound_enabled defaults true, tones_ == null

    h.vad.SetSpeech(true);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);
    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].size() == 4 * kChunkSamples);  // no trim either

    // No beep can be in the ring (PlayTone is a no-op), so nothing is masked:
    // the post-session chunks reach the next pre-roll whole.
    FeedChunk(h, 0.9f);
    FeedChunk(h, 0.8f);
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 2);
    const std::vector<float>& pcm2 = h.stt.received_pcm[1];
    REQUIRE(pcm2.size() == 2 * kChunkSamples + 4 * kChunkSamples);
    CHECK(pcm2.front() == doctest::Approx(0.9f));
    CHECK(pcm2[kChunkSamples] == doctest::Approx(0.8f));
}

TEST_CASE("a device lost while rolling is reinitialized at the next press") {
    Harness h;
    h.settings.preroll_enabled = true;
    h.capture.reinit_result.store(true);
    auto engine = MakeEngine(h);
    engine->ProcessOne(0);  // open rolling
    CHECK(h.capture.rolling_count.load() == 1);

    h.capture.device_lost.store(true);  // unplugged between sessions
    h.vad.SetSpeech(true);
    FeedChunk(h, 0.5f);  // the dying device's last audio still lands in the ring

    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);
    // The #26 seam ran inside BeginCapture and the session opened rolling.
    CHECK(h.capture.reinit_count.load() == 1);
    CHECK(h.capture.rolling_count.load() == 2);
    CHECK(h.capture.device_lost.load() == false);  // the fake's reinit healed it
    CHECK(h.fsm.GetCurrentState() == State::ARMED);

    h.Speak();
    engine->PostEvent(EngineEventType::PttRelease);
    engine->ProcessOne(0);
    FinishReleaseHangover(h, *engine);

    REQUIRE(h.stt.received_pcm.size() == 1);
    CHECK(h.stt.received_pcm[0].size() == 5 * kChunkSamples);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
}

TEST_CASE("a rolling open that cannot recover surfaces mic unavailable") {
    Harness h;
    h.settings.preroll_enabled = true;
    h.capture.reinit_result.store(false);
    h.capture.device_lost.store(true);
    auto engine = MakeEngine(h);

    // A press before any Tick finds the device dead: the recovery refuses
    // and the press surfaces MicUnavailable, exactly like a failed Start().
    engine->PostEvent(EngineEventType::PttPress);
    engine->ProcessOne(0);

    REQUIRE(h.sink.errors.size() == 1);
    CHECK(h.sink.errors[0] == ErrorCode::MicUnavailable);
    CHECK(h.fsm.GetCurrentState() == State::IDLE);
    CHECK(h.stt.transcribe_count == 0);
    CHECK(h.capture.reinit_count.load() == 1);
}

TEST_CASE("ClampPrerollMs pins the 0..1000 schema range") {
    CHECK(ClampPrerollMs(-100) == 0);
    CHECK(ClampPrerollMs(0) == 0);
    CHECK(ClampPrerollMs(350) == 350);
    CHECK(ClampPrerollMs(1000) == 1000);
    CHECK(ClampPrerollMs(1001) == 1000);
    CHECK(ClampPrerollMs(5000) == 1000);
}

// #47: the IAudioCapture default BeginRolling (no rolling path) - the
// degraded Windows fallback / light build's NullAudioCapture shape: with the
// pre-roll enabled, presses must keep the classic Start()/Stop() flow instead
// of failing with MicUnavailable (the "Start() is a no-op success, so
// BeginCapture never throws" degrade contract in main.cpp).
class NoRollingCapture final : public IAudioCapture {
public:
    void Start() override { ++start_count; }
    void Stop() override { ++stop_count; }
    std::vector<float> GetRecordedAudio() override { return {}; }

    int start_count = 0;
    int stop_count = 0;
};

TEST_CASE("a capture without a rolling path falls back to classic sessions") {
    NoRollingCapture capture;
    ScriptedVad vad{false};
    FakeStt stt;
    PassthroughLlm llm;
    DictationCleanup cleanup{&llm};
    TextPipeline pipeline{cleanup};
    RecordingInjector injector;
    DictationFSM fsm;
    FakeClock clock;
    RecordingSink sink;
    EngineSettings settings;
    settings.preroll_enabled = true;
    DictationEngine engine(capture, &vad, stt, pipeline, injector, fsm, clock, sink, settings);

    // Tick at IDLE: the manager finds no rolling path - nothing starts, no
    // error, and no "mic stays open" promise it cannot keep.
    engine.ProcessOne(0);
    CHECK(capture.start_count == 0);
    CHECK(sink.errors.empty());
    CHECK_FALSE(HasStatus(sink.statuses, "pre-roll: microphone stays open"));

    engine.PostEvent(EngineEventType::PttPress);
    engine.ProcessOne(0);
    // The session opened CLASSICALLY - a no-op-success Start(), no error -
    // exactly the degraded-mode contract a null capture promises.
    CHECK(capture.start_count == 1);
    CHECK(sink.errors.empty());
    CHECK(fsm.GetCurrentState() == State::ARMED);

    engine.PostEvent(EngineEventType::PttRelease);
    engine.ProcessOne(0);
    CHECK(capture.stop_count == 1);
    CHECK(fsm.GetCurrentState() == State::IDLE);
    CHECK(stt.transcribe_count == 0);  // nothing recorded, nothing transcribed
}
