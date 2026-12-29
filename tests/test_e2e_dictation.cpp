// Issue #88 (part 2b): one guided dictation through the LIVE daemon -
// `local-wisper-flow doctor --e2e`. The daemon side is a one-shot
// controller (cli/E2eDictation.h) that arms a hands-free session on the
// engine's existing path, keeps the dry-run effects in the daemon's own
// injector gate and sink decorator, and answers a fixed-vocabulary reply.
// These tests pin the command and reply grammar, the controller's state
// machine with the REAL DictationEngine driven through the test fakes
// (words, no speech, timeout, busy, paused, cancel, expiry, error classes),
// and above all that a dry run never reaches the injector, the history or
// the delivery counters and never puts the transcript on a line.

#include "cli/E2eDictation.h"
#include "cli/TriggerSocket.h"
#include "EngineHarness.h"
#include "core/CommandModeController.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace {

using lwf::cli::e2e::Action;
using lwf::cli::e2e::Reason;
using lwf::cli::e2e::Request;
using State = ::State;
using Trigger = ::Trigger;

// The daemon's wiring around a real engine: the one-shot controller fed by
// the FSM listener, the injector gate in front of the real injector and the
// sink decorator in front of the daemon's sink - exactly what RunDaemon
// assembles, with the test fakes behind it. Build() runs after the test has
// adjusted the harness settings, the way RunDaemon constructs its engine
// after it has filled EngineSettings.
struct DryRunRig {
    lwf_test::Harness h;
    lwf::cli::e2e::OneShot oneshot;
    lwf::cli::e2e::DryRunInjector injector;
    lwf::cli::e2e::DryRunSink sink;
    std::unique_ptr<DictationEngine> engine;

    DryRunRig()
        : oneshot(h.clock), injector(h.injector, oneshot), sink(h.sink, oneshot) {}

    void Build() {
        REQUIRE(engine == nullptr);
        h.fsm.SetTransitionListener([this](State previous, Trigger trigger, State current) {
            oneshot.ObserveTransition(previous, trigger, current);
        });
        engine = std::make_unique<DictationEngine>(h.capture, &h.vad, h.stt, h.pipeline, injector,
                                                   h.fsm, h.clock, sink, h.settings);
    }

    // The daemon loop's per-tick step: the controller's deadline action is
    // posted to the engine exactly like RunDaemon does.
    Action TickAndPost() {
        const Action action = oneshot.Tick(h.fsm.CurrentState());
        Post(action);
        return action;
    }

    // Exactly what RunDaemon posts for a controller action: the cancel, or
    // the RELEASE for the window stop - never a Toggle, which a stale
    // CAPTURING read could turn into a second, non-dry-run session.
    void Post(Action action) {
        if (action == Action::Cancel) {
            engine->PostEvent(EngineEventType::Cancel);
        } else if (action == Action::Stop) {
            engine->PostEvent(EngineEventType::PttRelease);
        }
    }

    // The user's cancel (Escape, the cancel chord, `--trigger cancel`) as
    // the daemon loop posts it: recorded for the test first, then posted.
    void UserCancel() {
        oneshot.ObserveUserCancel();
        engine->PostEvent(EngineEventType::Cancel);
    }

    // The daemon loop's gate for the two actions that act on the engine's
    // last-result holders (PostLastResultEvent in src/main.cpp): true when
    // the event was posted, false when the loop dropped it.
    bool PostLastResultEvent(EngineEventType type) {
        const bool refused = type == EngineEventType::Retry ? oneshot.BlocksRetry()
                                                            : oneshot.BlocksPasteLast();
        if (refused) {
            return false;
        }
        engine->PostEvent(type);
        return true;
    }

    // The socket provider's arm: the one-shot arms, then the Toggle that
    // starts the hands-free session is posted from the same thread.
    Reason Arm(int seconds = 10) {
        lwf::cli::e2e::Preconditions pre;
        pre.fsm_state = h.fsm.CurrentState();
        const Reason reason = oneshot.Arm(pre, seconds);
        if (reason == Reason::None) {
            engine->PostEvent(EngineEventType::Toggle);
        }
        return reason;
    }

    // One complete dry run that ends in a result: arm, the Toggle opens the
    // session, speech moves it to CAPTURING, the silence auto-stop
    // transcribes it. The provider's transcript decides the verdict.
    void DryRunToResult() {
        REQUIRE(Arm() == Reason::None);
        Drain();
        h.Speak();
        Drain();
        REQUIRE(h.fsm.CurrentState() == State::CAPTURING);
        h.Silence(60);
        Drain();
        REQUIRE(h.fsm.CurrentState() == State::IDLE);
    }

    void Drain() { engine->ProcessOne(0); }
};

// A distinctive transcript: if any fragment of it reached a reply or a
// doctor line, the sweeps below would find it.
constexpr const char* kTranscript = "the quick brown fox jumps over the lazy dog seven times";

}  // namespace

// ---- grammar ----------------------------------------------------------------

TEST_CASE("the e2e command arms with one clamped integer and polls bare, refusing everything else (#88)") {
    using Kind = Request::Kind;
    const auto armed = [](const std::string& text, int seconds) {
        const Request request = lwf::cli::e2e::ParseRequest(text);
        CHECK(request.kind == Kind::Arm);
        CHECK(request.seconds == seconds);
    };
    armed("e2e 10", 10);
    armed("e2e 3", 3);
    armed("e2e 15", 15);
    // Clamping at both ends, saturating on overflow.
    armed("e2e 0", 3);
    armed("e2e 1", 3);
    armed("e2e 2", 3);
    armed("e2e 16", 15);
    armed("e2e 100", 15);
    armed("e2e 99999999999999999999999", 15);
    armed("e2e 007", 7);
    // The same leading/trailing whitespace ParseCommand tolerates (a
    // netcat user's trailing newline).
    armed(" e2e 7\r\n", 7);
    CHECK(lwf::cli::e2e::ParseRequest("e2e").kind == Kind::Poll);
    CHECK(lwf::cli::e2e::ParseRequest(" e2e\r\n").kind == Kind::Poll);
    CHECK(lwf::cli::e2e::ParseRequest("e2e\n").kind == Kind::Poll);
    CHECK(lwf::cli::e2e::ParseRequest("e2e ").kind == Kind::Poll);
    CHECK(lwf::cli::e2e::ParseRequest("e2e 5 ").kind == Kind::Arm);
    // Everything else is refused: a missing, second or trailing token, a
    // sign, a decimal, a non-digit, a tab separator, a double space, another
    // case, a longer word, an empty line, a queued command's name.
    for (const char* bad : {"e2e  5", "e2e 5 6", "e2e x", "e2e 5x", "e2e x5",
                            "e2e -1", "e2e +5", "e2e 5.0", "e2e 5,0", "e2e\t5", "e2e -", "E2E 5",
                            "E2E", "e2earm", "ee2 5", "e2ee", "e2e 0x10", "e2e 1e1", "",
                            "toggle 5", "status", "e2e 5\n6"}) {
        CHECK_MESSAGE(lwf::cli::e2e::ParseRequest(bad).kind == Kind::Invalid, bad);
    }
    // The request renders back to exactly what the parser accepts.
    CHECK(lwf::cli::e2e::FormatRequest({Kind::Arm, 10}) == "e2e 10");
    CHECK(lwf::cli::e2e::FormatRequest({Kind::Poll, 0}) == "e2e");
    // The queued-command parser never recognises an e2e line: the one-shot
    // is answered inline and never enters the command queue.
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("e2e").has_value());
    CHECK_FALSE(lwf::cli::trigger::ParseCommand("e2e 10").has_value());
    CHECK(lwf::cli::e2e::kMinSeconds == 3);
    CHECK(lwf::cli::e2e::kMaxSeconds == 15);
    CHECK(lwf::cli::e2e::kDefaultSeconds >= lwf::cli::e2e::kMinSeconds);
    CHECK(lwf::cli::e2e::kDefaultSeconds <= lwf::cli::e2e::kMaxSeconds);
}

TEST_CASE("the e2e reply is a strict grammar that round-trips every reason (#88)") {
    using lwf::cli::e2e::Reply;
    using Kind = Reply::Kind;
    const auto ok = [](std::size_t words, std::uint64_t ms) {
        const std::string line = lwf::cli::e2e::FormatOk(words, ms);
        const Reply reply = lwf::cli::e2e::ParseReply(line);
        REQUIRE(reply.kind == Kind::Ok);
        CHECK(reply.words == words);
        CHECK(reply.ms == ms);
    };
    ok(1, 0);
    ok(7, 1200);
    ok(123456, 987654321ull);
    for (const Reason reason : {Reason::TimedOut, Reason::SttError, Reason::SttEmpty,
                                Reason::NoEngine, Reason::MicUnavailable, Reason::Cancelled,
                                Reason::DictationInProgress, Reason::Paused, Reason::NoTest}) {
        const std::string line = lwf::cli::e2e::FormatError(reason);
        const Reply reply = lwf::cli::e2e::ParseReply(line);
        REQUIRE(reply.kind == Kind::Error);
        CHECK(reply.reason == reason);
        CHECK(reply.ms == 0);
        CHECK(line == "err: " + std::string(lwf::cli::e2e::ReasonToken(reason)));
    }
    // The arm refusal for a dictation in progress is its own token - never
    // the socket's "err: busy", which means a full queue or the client cap.
    CHECK(lwf::cli::e2e::ReasonToken(Reason::DictationInProgress) == "dictation-in-progress");
    CHECK(lwf::cli::e2e::FormatError(Reason::DictationInProgress) == "err: dictation-in-progress");
    CHECK(lwf::cli::e2e::ParseReply("err: dictation-in-progress").reason ==
          Reason::DictationInProgress);
    // No speech carries the listened time; it is the only reason that does.
    {
        const std::string line = lwf::cli::e2e::FormatError(Reason::NoSpeech, 10000);
        CHECK(line == "err: no-speech ms=10000");
        const Reply reply = lwf::cli::e2e::ParseReply(line);
        REQUIRE(reply.kind == Kind::Error);
        CHECK(reply.reason == Reason::NoSpeech);
        CHECK(reply.ms == 10000);
    }
    CHECK(lwf::cli::e2e::ParseReply("ok: e2e armed").kind == Kind::Armed);
    CHECK(lwf::cli::e2e::ParseReply("ok: e2e pending").kind == Kind::Pending);
    // Anything outside the vocabulary is refused: a missing or extra field,
    // a reordered or unknown key, a sign, a non-digit, a double or trailing
    // space, a transcript where a count should be, a reason that carries a
    // detail it does not define, a zero-word success, an "ok:" status line,
    // a second line in the same reply.
    for (const char* bad : {"ok: e2e words=3", "ok: e2e words=3 ms=", "ok: e2e words= ms=1200",
                            "ok: e2e words=a ms=1200", "ok: e2e words=-3 ms=1200",
                            "ok: e2e words=+3 ms=1200", "ok: e2e words=3 ms=1200 ms=1",
                            "ok: e2e words=3 ms=1200 extra=1", "ok: e2e ms=1200 words=3",
                            "ok: e2e words=3  ms=1200", "ok: e2e words=3 ms=1200 ",
                            " ok: e2e words=3 ms=1200", "ok: e2e words=0 ms=1200",
                            "ok: e2e words=3 ms=x", "ok: e2e words=3 ms=1.5",
                            "ok: e2e words=the quick brown fox ms=1200",
                            "ok: e2e words=99999999999999999999999 ms=1",
                            "ok: e2e armed extra", "ok: e2e pending ", "ok: e2e",
                            "err: no-speech", "err: no-speech ms=", "err: no-speech ms=abc",
                            "err: no-speech ms=-1", "err: no-speech s=10000",
                            "err: no-speech ms=10000 extra", "err: busy ms=1", "err: busy",
                            "err: dictation-in-progress ms=1", "err: dictation in progress",
                            "err: paused ms=10000", "err: stt-error class=provider",
                            "err: words=3", "err: the quick brown fox", "err:",
                            "err:  ", "ok: engine=ready", "no reply from the daemon", "",
                            "ok: e2e words=3 ms=1200\nok: e2e pending"}) {
        CHECK_MESSAGE(lwf::cli::e2e::ParseReply(bad).kind == Kind::Malformed, bad);
    }
    // Reason::None is not a wire token.
    CHECK(lwf::cli::e2e::ReasonToken(Reason::None).empty());
}

TEST_CASE("a final e2e reply maps to one doctor outcome and a pending reply maps to none (#88)") {
    using lwf::cli::e2e::Outcome;
    const auto outcome_of = [](const std::string& line) {
        return lwf::cli::e2e::FinalOutcome(lwf::cli::e2e::ParseReply(line));
    };
    CHECK(outcome_of("ok: e2e words=3 ms=1200") == Outcome::Words);
    CHECK(outcome_of("err: no-speech ms=10000") == Outcome::NoSpeech);
    CHECK(outcome_of("err: timed-out") == Outcome::TimedOut);
    CHECK(outcome_of("err: stt-error") == Outcome::SttError);
    CHECK(outcome_of("err: stt-empty") == Outcome::SttEmpty);
    CHECK(outcome_of("err: no-engine") == Outcome::NoEngine);
    CHECK(outcome_of("err: mic-unavailable") == Outcome::MicUnavailable);
    CHECK(outcome_of("err: cancelled") == Outcome::Cancelled);
    CHECK(outcome_of("err: dictation-in-progress") == Outcome::DictationInProgress);
    CHECK(outcome_of("err: paused") == Outcome::Paused);
    // A poll that finds no test after a successful arm is a daemon that lost
    // the test (it restarted): not a verdict doctor can name as a reason.
    CHECK(outcome_of("err: no-test") == Outcome::Malformed);
    // The socket's own "err: busy" (a full command queue, or the client
    // cap) is not part of the e2e vocabulary: it maps to no outcome, so
    // doctor classifies the raw line itself (an unusable reply) instead of
    // reading eight idle clients as a dictation in progress.
    CHECK_FALSE(outcome_of("err: busy").has_value());
    CHECK(lwf::cli::e2e::ParseReply("err: busy").kind ==
          lwf::cli::e2e::Reply::Kind::Malformed);
    // Pending shapes and an unusable line are not final.
    CHECK_FALSE(outcome_of("ok: e2e pending").has_value());
    CHECK_FALSE(outcome_of("ok: e2e armed").has_value());
    CHECK_FALSE(outcome_of("no reply from the daemon").has_value());
    CHECK_FALSE(outcome_of(lwf::cli::trigger::kErrUnknownCommand).has_value());
}

// ---- word counting ----------------------------------------------------------

TEST_CASE("the e2e word count counts whitespace-separated tokens in any language (#88)") {
    CHECK(lwf::cli::e2e::CountWords("") == 0);
    CHECK(lwf::cli::e2e::CountWords("   \t\n") == 0);
    CHECK(lwf::cli::e2e::CountWords("hello") == 1);
    CHECK(lwf::cli::e2e::CountWords("  hello   world  ") == 2);
    CHECK(lwf::cli::e2e::CountWords("testing one two three") == 4);
    // UTF-8 letters are word characters whatever their bytes; only ASCII
    // whitespace separates (the C locale never folds a non-ASCII byte).
    CHECK(lwf::cli::e2e::CountWords("namaste duniya") == 2);
    CHECK(lwf::cli::e2e::CountWords("\xe0\xa4\xa8\xe0\xa4\xae\xe0\xa4\xb8\xe0\xa5\x8d\xe0\xa4\xa4\xe0\xa5\x87 "
                                   "\xe0\xa4\xa6\xe0\xa5\x81\xe0\xa4\xa8\xe0\xa4\xbf\xe0\xa4\xaf\xe0\xa4\xbe") == 2);
    CHECK(lwf::cli::e2e::CountWords("a\r\nb") == 2);
}

// ---- the controller with the real engine ------------------------------------

TEST_CASE("a dry-run dictation through the real engine reports its words and never reaches the injector, history or delivery counters (#88)") {
    DryRunRig rig;
    rig.h.stt.transcript = kTranscript;  // 11 words
    rig.Build();
    rig.h.stt.on_transcribe = [&rig] { rig.h.clock.Advance(1200); };

    CHECK(rig.Arm() == Reason::None);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    rig.Drain();  // the Toggle: the FSM claims the one-shot, capture opens
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    CHECK(rig.h.capture.capturing.load());
    CHECK(rig.TickAndPost() == Action::None);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");

    rig.h.Speak();  // VAD speech: ARMED -> CAPTURING
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
    rig.h.Silence(60);  // 1.8 s of silence: the hands-free auto-stop
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);

    // The reply carries the count and the transcription time alone.
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=1200");
    // The engine ran its normal path: the provider was asked, the capture
    // was opened and closed...
    CHECK(rig.h.stt.transcribe_count.load() == 1);
    CHECK(rig.h.capture.start_count.load() == 1);
    CHECK(rig.h.capture.stop_count.load() == 1);
    // ... and the dry-run wiring swallowed every effect: the real injector
    // behind the gate, the history list, the delivery counters and the
    // delivery status lines.
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    CHECK(rig.h.sink.injected_count == 0);
    CHECK(rig.h.sink.copied_count == 0);
    CHECK_FALSE(lwf_test::HasStatus(rig.h.sink.statuses, "injected: text ready"));
    CHECK_FALSE(lwf_test::HasStatus(rig.h.sink.statuses, "copied to clipboard"));
    CHECK(rig.h.sink.errors.empty());
    // The transcript never reached the reply.
    CHECK(rig.oneshot.Reply().find("fox") == std::string::npos);

    // Control: the one-shot is over, so the NEXT dictation is a normal one -
    // the gate is open again and the sink records and delivers as before.
    rig.h.stt.on_transcribe = nullptr;
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.h.injector.injected[0] == kTranscript);
    REQUIRE(rig.h.sink.results.size() == 1);
    CHECK(rig.h.sink.results[0].text == kTranscript);
    CHECK(rig.h.sink.injected_count == 1);
    CHECK(lwf_test::HasStatus(rig.h.sink.statuses, "injected: text ready"));
    // The finished test still answers its last verdict until the next arm.
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=1200");
}

TEST_CASE("the injection gate passes a normal dictation's delivery mode through untouched (#88)") {
    // A Wayland daemon's injector reports ClipboardOnly after a copy; the
    // engine picks its delivery callback from that mode. The gate must not
    // turn it into "delivered" for a normal dictation.
    DryRunRig rig;
    rig.Build();
    rig.h.injector.outcome = InjectionOutcome::ClipboardOnly;
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.h.sink.copied_count == 1);
    CHECK(rig.h.sink.injected_count == 0);
    CHECK(lwf_test::HasStatus(rig.h.sink.statuses, "copied to clipboard; manual paste required"));
}

TEST_CASE("a second e2e arm while one is running, or during a normal dictation, is refused as a dictation in progress (#88)") {
    DryRunRig rig;
    rig.Build();
    CHECK(rig.Arm() == Reason::None);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    CHECK(rig.Arm() == Reason::DictationInProgress);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    // The refusal posted nothing: one capture, one session.
    rig.Drain();
    CHECK(rig.h.capture.start_count.load() == 1);
    rig.engine->PostEvent(EngineEventType::Cancel);
    rig.Drain();
    CHECK(rig.oneshot.Reply() == "err: cancelled");
    // A normal dictation in flight refuses the arm the same way, and the
    // one-shot keeps the finished test's verdict.
    rig.engine->PostEvent(EngineEventType::PttPress);
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
    CHECK(rig.Arm() == Reason::DictationInProgress);
    CHECK(rig.oneshot.Reply() == "err: cancelled");
}

TEST_CASE("an e2e arm is refused, and arms nothing, while dictation is paused, the daemon has no engine or the microphone is gone (#88)") {
    DryRunRig rig;
    rig.Build();
    lwf::cli::e2e::Preconditions pre;
    pre.fsm_state = State::IDLE;
    pre.dictation_enabled = false;
    CHECK(rig.oneshot.Arm(pre, 10) == Reason::Paused);
    pre.dictation_enabled = true;
    pre.engine_ready = false;
    CHECK(rig.oneshot.Arm(pre, 10) == Reason::NoEngine);
    pre.engine_ready = true;
    pre.capture_available = false;
    CHECK(rig.oneshot.Arm(pre, 10) == Reason::MicUnavailable);
    // Nothing was armed: the poll has no test to report, no deadline ever
    // fires, and a later normal dictation is injected and recorded.
    CHECK(rig.oneshot.Reply() == "err: no-test");
    rig.h.clock.Advance(60000);
    CHECK(rig.TickAndPost() == Action::None);
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    CHECK(rig.h.injector.injected.size() == 1);
    CHECK(rig.h.sink.results.size() == 1);
}

TEST_CASE("an e2e one-shot with no speech expires at its window and reports how long it listened (#88)") {
    DryRunRig rig;
    rig.Build();
    CHECK(rig.Arm(5) == Reason::None);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    // Inside the window: nothing happens, the mic stays open.
    rig.h.clock.Advance(4900);
    CHECK(rig.TickAndPost() == Action::None);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    CHECK(rig.h.capture.capturing.load());
    // At the window: the controller posts a cancel exactly once.
    rig.h.clock.Advance(100);
    CHECK(rig.TickAndPost() == Action::Cancel);
    CHECK(rig.TickAndPost() == Action::None);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK_FALSE(rig.h.capture.capturing.load());
    CHECK(rig.oneshot.Reply() == "err: no-speech ms=5000");
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    CHECK(rig.h.stt.transcribe_count.load() == 0);
    // The controller's own expiry fired, so no later deadline can fire
    // again, and the next dictation is a normal one.
    rig.h.clock.Advance(60000);
    CHECK(rig.TickAndPost() == Action::None);
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    CHECK(rig.h.injector.injected.size() == 1);
}

TEST_CASE("an e2e one-shot the engine ends early (its own max recording) reports the shorter time it listened (#88)") {
    DryRunRig rig;
    rig.h.settings.max_recording_ms = 3000;
    rig.Build();
    CHECK(rig.Arm(10) == Reason::None);
    rig.Drain();
    rig.h.clock.Advance(3000);
    rig.Drain();  // the engine's Tick discards the armed session itself
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.oneshot.Reply() == "err: no-speech ms=3000");
    // The controller never had to post anything.
    CHECK(rig.TickAndPost() == Action::None);
    CHECK(rig.h.capture.capturing.load() == false);
}

TEST_CASE("an e2e one-shot stops a capture still running at its window and transcribes it (#88)") {
    // The stop is the RELEASE the daemon posts for Action::Stop: in CAPTURING
    // the release arms the engine's release hangover (the production default
    // of 200 ms, the same path a real key release takes) and the session is
    // transcribed once the tail window has passed - with the dry-run gate
    // still closed, so nothing is injected.
    DryRunRig rig;
    rig.h.settings.hands_free_silence_ms = 0;  // never auto-stops on silence
    rig.Build();
    rig.h.stt.transcript = "still talking";
    const std::int64_t arm_ms = rig.h.clock.NowMs();
    CHECK(rig.Arm(3) == Reason::None);
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
    // Just inside the window: the controller leaves the session alone.
    const std::int64_t window_end = arm_ms + 3000;
    rig.h.clock.Advance(window_end - 1 - rig.h.clock.NowMs());
    CHECK(rig.TickAndPost() == Action::None);
    // At the window: one stop (a second one would be posted after this
    // session has ended), then nothing more.
    rig.h.clock.Advance(1);
    CHECK(rig.TickAndPost() == Action::Stop);
    CHECK(rig.TickAndPost() == Action::None);
    // The release arms the tail window; the mic stays open through it...
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    CHECK(rig.h.injector.injected.empty());
    // ... and the session ends and is transcribed as a dry run once it
    // has passed (the worker's Tick fires it; ProcessOne runs the same
    // Tick).
    rig.h.clock.Advance(rig.h.settings.release_hangover_ms + 1);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.oneshot.Reply() == "ok: e2e words=2 ms=0");
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    CHECK(rig.h.stt.transcribe_count.load() == 1);
    // No second session was started by the stop.
    CHECK(rig.h.capture.start_count.load() == 1);
    rig.h.clock.Advance(10000);
    CHECK(rig.TickAndPost() == Action::None);
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
}

// Review round 3: the loop reads the FSM state a moment before it posts, and
// the engine keeps CAPTURING through its whole session-end prologue, so a
// window tick can decide "stop" for a session the engine is already ending.
// The event that reaches the engine afterwards finds it at IDLE: it must be
// inert there. A Toggle would open a fresh hands-free session with the
// dry-run gate off - the next thing said would be typed as a normal
// dictation.
TEST_CASE("an e2e window stop that read a stale CAPTURING never opens a second session (#88)") {
    // The engine ends the session on its own (the silence auto-stop) right
    // after the loop's tick read CAPTURING and asked for the stop.
    DryRunRig rig;
    rig.Build();
    rig.h.stt.transcript = kTranscript;
    CHECK(rig.Arm() == Reason::None);
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    REQUIRE(rig.h.fsm.CurrentState() == State::CAPTURING);
    // The window closes while the engine has not yet had a turn to end the
    // session itself (the fake clock moves without the worker ticking): the
    // controller reads CAPTURING and decides a stop...
    rig.h.clock.Advance(lwf::cli::e2e::kDefaultSeconds * 1000);
    REQUIRE(rig.h.fsm.CurrentState() == State::CAPTURING);
    const Action stop = rig.oneshot.Tick(rig.h.fsm.CurrentState());
    REQUIRE(stop == Action::Stop);
    // ... but before the loop's event is popped the engine has finished the
    // session by itself and the test has its verdict.
    rig.h.Silence(60);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
    // The stale stop reaches the engine at IDLE: it must be inert - no
    // second session, no second capture, nothing injected - now and after
    // the engine has had every chance to act on it.
    rig.Post(stop);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.h.capture.start_count.load() == 1);
    CHECK(rig.h.capture.capturing.load() == false);
    CHECK(rig.h.injector.injected.empty());
    rig.h.Speak();
    rig.h.Silence(60);
    rig.Drain();
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.h.capture.start_count.load() == 1);
    CHECK(rig.h.stt.transcribe_count.load() == 1);
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
}

TEST_CASE("an e2e one-shot is cancelled like a normal dictation (#88)") {
    // While armed.
    {
        DryRunRig rig;
        rig.Build();
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::ARMED);
        // Escape / the cancel chord / --trigger cancel: the engine's Cancel.
        rig.engine->PostEvent(EngineEventType::Cancel);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: cancelled");
        CHECK(rig.h.injector.injected.empty());
        // The window deadline does not fire afterwards - the test is over.
        rig.h.clock.Advance(20000);
        CHECK(rig.TickAndPost() == Action::None);
        CHECK(rig.oneshot.Reply() == "err: cancelled");
    }
    // While capturing.
    {
        DryRunRig rig;
        rig.Build();
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
        rig.UserCancel();
        rig.Drain();
        CHECK(rig.oneshot.Reply() == "err: cancelled");
        CHECK(rig.h.injector.injected.empty());
        CHECK(rig.h.stt.transcribe_count.load() == 0);
    }
}

// Review round 3: Escape / the cancel chord while the provider works. The
// posted cancel aborts the provider, the engine reports that abort as a
// transcription error and discards the late result - the verdict must still
// be the user's "cancelled", never "stt-error" (which sends the user to the
// daemon log for an engine failure that never happened).
TEST_CASE("a user cancel while the test's transcription runs is reported as cancelled (#88)") {
    // The fake provider answers normally after the cancel: the engine's own
    // post-transcription checkpoint discards the result.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.transcript = kTranscript;
        rig.h.stt.on_transcribe = [&rig] { rig.UserCancel(); };
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();  // the auto-stop enters Transcribe; the cancel lands inside it
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: cancelled");
        CHECK(rig.h.injector.injected.empty());
        CHECK(rig.h.sink.results.empty());
    }
    // The production shape: LocalWhisperProvider throws when a posted cancel
    // aborts it, so the engine reports SttFailed. The user's cancel outranks
    // that error.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.on_transcribe = [&rig] {
            rig.UserCancel();
            throw std::runtime_error("LocalWhisperProvider: transcription cancelled");
        };
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: cancelled");
        CHECK(rig.h.injector.injected.empty());
        CHECK(rig.h.sink.results.empty());
        REQUIRE(rig.h.sink.errors.size() == 1);  // the engine's error line is logged as before
    }
    // The daemon's own deadline cancel is not the user's: a transcription
    // that runs past the result grace still reports the timeout, and a
    // cancel for a test that is not in flight is not a verdict input.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.transcript = kTranscript;
        rig.oneshot.ObserveUserCancel();  // no test in flight: ignored
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();
        CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
    }
}

TEST_CASE("an e2e one-shot times out a transcription that never answers and posts a cancel (#88)") {
    // The provider never returns by itself: the daemon loop keeps ticking
    // while the engine worker sits inside Transcribe (the FSM reads
    // TRANSCRIBING). The hard deadline must end the test's reply and cancel
    // the session, and the dry-run effects must hold until it ends.
    DryRunRig rig;
    rig.Build();
    std::vector<Action> actions;
    std::int64_t arm_ms = 0;
    rig.h.stt.on_transcribe = [&rig, &actions, &arm_ms] {
        // The window closes while the provider works (the FSM reads
        // TRANSCRIBING): there is nothing to stop.
        const std::int64_t window_end = arm_ms + 3000;
        rig.h.clock.Advance(window_end - rig.h.clock.NowMs());
        actions.push_back(rig.TickAndPost());
        // The result grace elapses: one cancel at the hard deadline, then
        // nothing more.
        const std::int64_t hard_deadline = window_end + lwf::cli::e2e::kResultGraceMs;
        rig.h.clock.Advance(hard_deadline - 1 - rig.h.clock.NowMs());
        actions.push_back(rig.TickAndPost());
        rig.h.clock.Advance(1);
        actions.push_back(rig.TickAndPost());
        actions.push_back(rig.TickAndPost());
        // The session is still running: the dry-run effects still hold.
        CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    };
    arm_ms = rig.h.clock.NowMs();
    CHECK(rig.Arm(3) == Reason::None);
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
    rig.h.clock.Advance(2000);
    rig.Drain();  // the auto-stop enters Transcribe; the callback runs the daemon's ticks
    REQUIRE(actions.size() == 4);
    CHECK(actions[0] == Action::None);
    CHECK(actions[1] == Action::None);
    CHECK(actions[2] == Action::Cancel);
    CHECK(actions[3] == Action::None);
    // The cancel the deadline posted discarded the late result: nothing was
    // injected or recorded, and the verdict is the timeout, not the
    // provider's text.
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.oneshot.Reply() == "err: timed-out");
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
}

TEST_CASE("an e2e one-shot classifies a provider error, an empty transcript and a dead microphone (#88)") {
    // The provider throws.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.fail_transcribe = true;
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: stt-error");
        CHECK(rig.h.injector.injected.empty());
        CHECK(rig.h.sink.results.empty());
        REQUIRE(rig.h.sink.errors.size() == 1);
    }
    // The provider returns text that reduces to nothing.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.transcript = "";
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: stt-empty");
        CHECK(rig.h.injector.injected.empty());
        CHECK(rig.h.sink.results.empty());
    }
    // A hallucination marker is filtered to nothing: the same class.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.transcript = "(music)";
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();
        CHECK(rig.oneshot.Reply() == "err: stt-empty");
        CHECK(rig.h.injector.injected.empty());
    }
    // The capture cannot open.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.capture.fail_start = true;
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: mic-unavailable");
        CHECK(rig.h.injector.injected.empty());
        CHECK_FALSE(rig.h.capture.capturing.load());
    }
    // The microphone vanishes while the one-shot is armed.
    {
        DryRunRig rig;
        rig.Build();
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::ARMED);
        rig.h.capture.device_lost = true;
        rig.h.clock.Advance(100);
        rig.Drain();
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == "err: mic-unavailable");
        CHECK(rig.h.injector.injected.empty());
    }
}

TEST_CASE("an e2e one-shot the engine never takes expires instead of arming the next dictation (#88)") {
    // The dropped-Toggle shape: the controller is armed but the engine has
    // not processed the session-starting event when the claim grace runs
    // out. The test must expire - and the cancel that follows the expiry
    // must discard whatever the stale Toggle opens, so the user's NEXT
    // dictation is never a dry run and the stale session never injects.
    DryRunRig rig;
    rig.Build();
    CHECK(rig.Arm(10) == Reason::None);
    // Nothing is drained: the FSM stays IDLE, no transition claims the test.
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    rig.h.clock.Advance(lwf::cli::e2e::kClaimGraceMs - 1);
    CHECK(rig.TickAndPost() == Action::None);
    rig.h.clock.Advance(1);
    CHECK(rig.TickAndPost() == Action::Cancel);  // a defensive cancel follows the expiry
    CHECK(rig.TickAndPost() == Action::None);
    CHECK(rig.oneshot.Reply() == "err: timed-out");
    // The stale Toggle is processed now: it opens a session that is NOT a
    // dry run (the test is over), and the cancel right behind it discards
    // that session before a word could be spoken into it.
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    // The next dictation is a normal one: injected and recorded.
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 1);
    REQUIRE(rig.h.sink.results.size() == 1);
    CHECK(rig.oneshot.Reply() == "err: timed-out");
    // The window of the expired test never fires a later action.
    rig.h.clock.Advance(20000);
    CHECK(rig.TickAndPost() == Action::None);
}

// ---- review round 3: what a dry run leaves in the engine's last-result holders ----
//
// The engine has no dry-run switch: its paste-last text is written after the
// injection the gate dropped, and its #53 retry clip is written whenever a
// transcription throws (which includes the abort a posted cancel causes).
// The daemon cannot empty either holder, so it refuses the action that
// would act on one until a REAL dictation has replaced it.

TEST_CASE("after a dry run paste-last is refused until a real dictation delivers text (#88)") {
    DryRunRig rig;
    rig.Build();
    rig.h.stt.transcript = "the user's real paragraph";
    // A real dictation first: its text is held and paste-last delivers it.
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.PostLastResultEvent(EngineEventType::PasteLast));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 2);
    CHECK(rig.h.injector.injected[1] == "the user's real paragraph");
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());

    // The dry run: the engine takes its text into the paste-last holder
    // exactly as it would for a real dictation - that write is core's, and
    // the daemon lane cannot undo it.
    rig.h.stt.transcript = kTranscript;
    rig.DryRunToResult();
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
    CHECK(rig.engine->LastText() == kTranscript);

    // The daemon's gate: paste-last is refused, nothing is typed - the
    // test's text never stands in for the user's paragraph. (The status log
    // is reset first: the real paste above already logged its own line.)
    rig.h.sink.statuses.clear();
    CHECK(rig.oneshot.BlocksPasteLast());
    CHECK_FALSE(rig.PostLastResultEvent(EngineEventType::PasteLast));
    rig.Drain();
    CHECK(rig.h.injector.injected.size() == 2);
    CHECK_FALSE(lwf_test::HasStatus(rig.h.sink.statuses, "last transcript delivered"));

    // The retry holder was not touched by a dry run that succeeded: retry
    // is not refused on its account (the two holders are tracked apart).
    CHECK_FALSE(rig.oneshot.BlocksRetry());

    // A real dictation replaces the holder: paste-last is back, with the
    // real text.
    rig.h.stt.transcript = "the next real dictation";
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 3);
    CHECK(rig.engine->LastText() == "the next real dictation");
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());
    CHECK(rig.PostLastResultEvent(EngineEventType::PasteLast));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 4);
    CHECK(rig.h.injector.injected[3] == "the next real dictation");
    CHECK(lwf_test::HasStatus(rig.h.sink.statuses, "last transcript delivered"));

    // Control, last on purpose (a bypassing paste delivers the test's text
    // and the delivery callback that follows clears the flag like any real
    // delivery): without the gate the engine WOULD type what the dry run
    // left behind - the refusal is what keeps the README's promise.
    DryRunRig open;
    open.Build();
    open.h.stt.transcript = kTranscript;
    open.DryRunToResult();
    REQUIRE(open.oneshot.BlocksPasteLast());
    open.engine->PostEvent(EngineEventType::PasteLast);  // the gate is not consulted
    open.Drain();
    REQUIRE(open.h.injector.injected.size() == 1);
    CHECK(open.h.injector.injected[0] == kTranscript);
}

TEST_CASE("a dry run that fails, is cancelled or times out while transcribing leaves nothing a later retry can act on (#88)") {
    // Every cancel that lands while the provider works aborts it, and the
    // engine holds the aborted clip exactly as it holds a failed
    // dictation's - the user's Escape and the daemon's own deadline alike.
    const auto dryRunThatEndsInTranscribe = [](DryRunRig& rig, const char* expected) {
        CHECK(rig.Arm() == Reason::None);
        rig.Drain();
        rig.h.Speak();
        rig.Drain();
        rig.h.clock.Advance(2000);
        rig.Drain();  // the auto-stop enters Transcribe
        CHECK(rig.h.fsm.CurrentState() == State::IDLE);
        CHECK(rig.oneshot.Reply() == expected);
        // The holder holds the test's audio (core's write; the daemon lane
        // cannot undo it) and the daemon never showed its "retry available"
        // cue for it.
        CHECK(rig.engine->RetryAvailable());
        CHECK(rig.h.sink.retry_available.empty());
        CHECK(rig.oneshot.BlocksRetry());
        // A retry through the gate re-transcribes nothing and injects
        // nothing.
        rig.h.stt.fail_transcribe = false;
        rig.h.stt.on_transcribe = nullptr;
        CHECK_FALSE(rig.PostLastResultEvent(EngineEventType::Retry));
        rig.Drain();
        CHECK(rig.h.stt.transcribe_count.load() == 1);
        CHECK(rig.h.injector.injected.empty());
        CHECK(rig.h.sink.results.empty());
        // The paste-last holder was not written: paste-last is not refused
        // on account of the failed test.
        CHECK_FALSE(rig.oneshot.BlocksPasteLast());
    };
    // The provider throws: stt-error.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.fail_transcribe = true;
        dryRunThatEndsInTranscribe(rig, "err: stt-error");
    }
    // The user's Escape: the abort throws inside the provider.
    {
        DryRunRig rig;
        rig.Build();
        rig.h.stt.on_transcribe = [&rig] {
            rig.UserCancel();
            throw std::runtime_error("LocalWhisperProvider: transcription cancelled");
        };
        dryRunThatEndsInTranscribe(rig, "err: cancelled");
    }
    // The daemon's own result-grace cancel: the same abort.
    {
        DryRunRig rig;
        rig.Build();
        std::int64_t arm_ms = 0;
        rig.h.stt.on_transcribe = [&rig, &arm_ms] {
            const std::int64_t hard_deadline = arm_ms + 10000 + lwf::cli::e2e::kResultGraceMs;
            rig.h.clock.Advance(hard_deadline - rig.h.clock.NowMs());
            CHECK(rig.TickAndPost() == Action::Cancel);
            throw std::runtime_error("LocalWhisperProvider: transcription cancelled");
        };
        arm_ms = rig.h.clock.NowMs();
        dryRunThatEndsInTranscribe(rig, "err: timed-out");
    }
    // Control: without the gate the engine WOULD re-transcribe the test's
    // audio and inject it.
    DryRunRig open;
    open.Build();
    open.h.stt.fail_transcribe = true;
    CHECK(open.Arm() == Reason::None);
    open.Drain();
    open.h.Speak();
    open.Drain();
    open.h.clock.Advance(2000);
    open.Drain();
    REQUIRE(open.oneshot.BlocksRetry());
    open.h.stt.fail_transcribe = false;
    open.h.stt.transcript = "recovered from the test's audio";
    open.engine->PostEvent(EngineEventType::Retry);  // the gate is not consulted
    open.Drain();
    CHECK(open.h.stt.transcribe_count.load() == 2);
    REQUIRE(open.h.injector.injected.size() == 1);
    CHECK(open.h.injector.injected[0] == "recovered from the test's audio");
}

TEST_CASE("a real failed dictation after a dry run restores retry (#88)") {
    DryRunRig rig;
    rig.Build();
    rig.h.stt.fail_transcribe = true;
    CHECK(rig.Arm() == Reason::None);
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    rig.h.clock.Advance(2000);
    rig.Drain();
    CHECK(rig.oneshot.Reply() == "err: stt-error");
    CHECK(rig.oneshot.BlocksRetry());

    // The user's next dictation fails for real: its clip replaces the
    // test's, the daemon's retry cue fires for it, and retry is back.
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    REQUIRE(rig.h.sink.errors.size() == 2);  // the test's and the real one
    REQUIRE(rig.h.sink.retry_available.size() == 1);  // only the real hold's cue
    CHECK(rig.h.sink.retry_available[0]);
    CHECK_FALSE(rig.oneshot.BlocksRetry());

    // A retry through the gate re-transcribes the REAL clip and injects it.
    rig.h.stt.fail_transcribe = false;
    rig.h.stt.transcript = "the recovered paragraph";
    CHECK(rig.PostLastResultEvent(EngineEventType::Retry));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.h.injector.injected[0] == "the recovered paragraph");
    REQUIRE(rig.h.sink.results.size() == 1);
    CHECK(rig.h.sink.results[0].text == "the recovered paragraph");
    REQUIRE(rig.h.sink.retry_available.size() == 2);
    CHECK_FALSE(rig.h.sink.retry_available[1]);
    CHECK_FALSE(rig.engine->RetryAvailable());
    CHECK_FALSE(rig.oneshot.BlocksRetry());
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());
}

// The other order: the user's real dictation failed first (its clip is
// held), THEN a dry run succeeded (its text took the paste-last holder), and
// the user retries their real clip. A retry rewrites the engine's paste-last
// text without any FSM transition - the delivery callback is the only signal
// that the holder is real again.
TEST_CASE("a successful real retry after a dry run restores paste-last (#88)") {
    DryRunRig rig;
    rig.Build();
    rig.h.stt.fail_transcribe = true;
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.engine->RetryAvailable());
    CHECK_FALSE(rig.oneshot.BlocksRetry());

    rig.h.stt.fail_transcribe = false;
    rig.h.stt.transcript = kTranscript;
    rig.DryRunToResult();
    CHECK(rig.engine->LastText() == kTranscript);
    CHECK(rig.oneshot.BlocksPasteLast());
    CHECK_FALSE(rig.oneshot.BlocksRetry());  // the real clip is still the user's

    // The retry is allowed (its clip is real), re-transcribes the real clip
    // and delivers it - after which paste-last is back with that text.
    rig.h.stt.transcript = "the recovered paragraph";
    CHECK(rig.PostLastResultEvent(EngineEventType::Retry));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.h.injector.injected[0] == "the recovered paragraph");
    CHECK(rig.engine->LastText() == "the recovered paragraph");
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());
    CHECK(rig.PostLastResultEvent(EngineEventType::PasteLast));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 2);
    CHECK(rig.h.injector.injected[1] == "the recovered paragraph");
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
}

TEST_CASE("paste-last and retry are refused while a test is in flight, and a cancelled armed test leaves the holders as they were (#88)") {
    DryRunRig rig;
    rig.Build();
    rig.h.stt.transcript = "held before the test";
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 1);
    // Armed: the session-starting event is queued but not yet taken. An
    // action posted now would pop inside the test's session and be
    // swallowed by it.
    CHECK(rig.Arm() == Reason::None);
    CHECK(rig.oneshot.BlocksPasteLast());
    CHECK(rig.oneshot.BlocksRetry());
    CHECK_FALSE(rig.PostLastResultEvent(EngineEventType::PasteLast));
    CHECK_FALSE(rig.PostLastResultEvent(EngineEventType::Retry));
    // Capturing: the same.
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::CAPTURING);
    CHECK(rig.oneshot.BlocksPasteLast());
    CHECK_FALSE(rig.PostLastResultEvent(EngineEventType::PasteLast));
    // The user cancels: no holder was written, so both actions are back at
    // once and paste-last still delivers the real text held before.
    rig.UserCancel();
    rig.Drain();
    CHECK(rig.oneshot.Reply() == "err: cancelled");
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());
    CHECK_FALSE(rig.oneshot.BlocksRetry());
    CHECK(rig.PostLastResultEvent(EngineEventType::PasteLast));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 2);
    CHECK(rig.h.injector.injected[1] == "held before the test");
}

// A command-mode session writes the engine's paste-last text too (the edited
// selection) but fires no delivery callback; its successful completion is
// the one structured signal that the holder is real again.
TEST_CASE("a real command-mode session after a dry run restores paste-last (#88)") {
    struct FakeSelection final : ISelectionCapture {
        std::optional<std::string> CaptureSelection() override { return std::string("selected words"); }
        void RestoreClipboard() override {}
    };
    DryRunRig rig;
    rig.Build();
    rig.h.stt.transcript = kTranscript;
    rig.DryRunToResult();
    CHECK(rig.engine->LastText() == kTranscript);
    CHECK(rig.oneshot.BlocksPasteLast());

    FakeSelection selection;
    lwf_test::ScriptedLlm command_llm;
    command_llm.reply = "the edited selection";
    CommandModeController controller(selection, &command_llm, rig.injector);
    rig.engine->SetCommandController(&controller);
    rig.h.stt.transcript = "make it past tense";
    rig.engine->PostEvent(EngineEventType::CommandMode);
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    rig.h.Speak();
    rig.engine->PostEvent(EngineEventType::PttRelease);
    rig.Drain();
    lwf_test::FinishReleaseHangover(rig.h, *rig.engine);
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.h.injector.injected[0] == "the edited selection");
    CHECK(lwf_test::HasStatus(rig.h.sink.statuses, "command applied"));
    CHECK(rig.engine->LastText() == "the edited selection");
    // No delivery callback fired for the edit; the completion transition
    // cleared the flag all the same.
    CHECK(rig.h.sink.injected_count == 0);
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());
    CHECK(rig.PostLastResultEvent(EngineEventType::PasteLast));
    rig.Drain();
    REQUIRE(rig.h.injector.injected.size() == 2);
    CHECK(rig.h.injector.injected[1] == "the edited selection");
    // The dry run's verdict is untouched by all of this.
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
}

TEST_CASE("a re-arm after a finished test answers pending, not the previous verdict (#88)") {
    DryRunRig rig;
    rig.Build();
    rig.h.stt.transcript = kTranscript;
    rig.DryRunToResult();
    CHECK(rig.oneshot.Reply() == "ok: e2e words=11 ms=0");
    // The next arm starts a new test: the stale verdict is gone at once,
    // before the engine has even taken the session.
    CHECK(rig.Arm() == Reason::None);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    rig.Drain();
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    // This one hears nothing: its own verdict replaces the old one.
    rig.h.clock.Advance(10000);
    CHECK(rig.TickAndPost() == Action::Cancel);
    rig.Drain();
    CHECK(rig.oneshot.Reply() == "err: no-speech ms=10000");
    // A refused re-arm (a dictation is in flight) keeps the last verdict.
    rig.engine->PostEvent(EngineEventType::PttPress);
    rig.Drain();
    CHECK(rig.Arm() == Reason::DictationInProgress);
    CHECK(rig.oneshot.Reply() == "err: no-speech ms=10000");
}

// Documented behaviour (review round 3): a hands-free hotkey press that the
// engine has queued ahead of the arm's own Toggle opens the session the
// test then claims, and the arm's Toggle stops that session before any
// speech - the verdict is "no speech" and the user's press is consumed. The
// engine's event queue is FIFO and opaque to the daemon, so the daemon lane
// cannot tell the two Toggles apart or withdraw either; the test pins the
// shape (one capture, nothing injected or saved) so a change in the engine
// that alters it is noticed.
TEST_CASE("a hotkey toggle queued ahead of the arm is claimed by the test and stopped by the arm's toggle (#88)") {
    DryRunRig rig;
    rig.Build();
    rig.h.stt.transcript = kTranscript;
    // The hotkey loop runs before the socket poll in the daemon's pass, so
    // the user's Toggle is queued first...
    rig.engine->PostEvent(EngineEventType::Toggle);
    // ... and the arm queues the test's Toggle behind it.
    CHECK(rig.Arm() == Reason::None);
    rig.Drain();  // the user's Toggle: the session opens and the test claims it
    CHECK(rig.h.fsm.CurrentState() == State::ARMED);
    CHECK(rig.oneshot.Reply() == "ok: e2e pending");
    rig.Drain();  // the arm's Toggle: stops the armed session before speech
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    CHECK(rig.oneshot.Reply() == "err: no-speech ms=0");
    CHECK(rig.h.capture.start_count.load() == 1);
    CHECK(rig.h.stt.transcribe_count.load() == 0);
    CHECK(rig.h.injector.injected.empty());
    CHECK(rig.h.sink.results.empty());
    CHECK_FALSE(rig.oneshot.BlocksPasteLast());
    CHECK_FALSE(rig.oneshot.BlocksRetry());
    // The test is over: nothing the daemon would post afterwards starts a
    // session, and the next dictation is a normal one.
    rig.h.clock.Advance(20000);
    CHECK(rig.TickAndPost() == Action::None);
    CHECK(rig.h.fsm.CurrentState() == State::IDLE);
    lwf_test::PressAndSpeak(rig.h, *rig.engine);
    REQUIRE(rig.h.injector.injected.size() == 1);
    CHECK(rig.oneshot.Reply() == "err: no-speech ms=0");
}

TEST_CASE("no e2e reply can carry the transcript (#88)") {
    // The controller holds a count and two clock readings, never the text:
    // the only string it builds is the reply.
    DryRunRig rig;
    rig.h.stt.transcript = kTranscript;
    rig.Build();
    CHECK(rig.Arm() == Reason::None);
    rig.Drain();
    rig.h.Speak();
    rig.Drain();
    rig.h.clock.Advance(2000);
    rig.Drain();
    const std::string reply = rig.oneshot.Reply();
    REQUIRE(lwf::cli::e2e::ParseReply(reply).kind == lwf::cli::e2e::Reply::Kind::Ok);
    for (const char* fragment : {"quick", "fox", "lazy dog", "the", "jumps", "seven"}) {
        CHECK(reply.find(fragment) == std::string::npos);
    }
    // Counted, not echoed: eleven words in the fixed shape.
    CHECK(reply == "ok: e2e words=11 ms=0");
}
