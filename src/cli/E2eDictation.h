#pragma once

// Issue #88 (part 2b of 2): one guided dictation through the LIVE daemon -
// `local-wisper-flow doctor --e2e`. A green doctor must mean one dictation
// works, and the only honest proof of that is a dictation: the daemon opens
// its microphone, its VAD gates the speech, its engine transcribes, and the
// result comes back as a DRY RUN - the text is never typed, never pasted and
// never written to history. Doctor only ever learns a word count.
//
// The wire protocol rides the trigger socket next to `status` (cli/
// TriggerSocket.h) and is answered inline on the daemon's main thread, so it
// never enters the command queue and never blocks the daemon loop:
//
//   request   "e2e <seconds>"   arm one test dictation; the window is
//                               clamped to [3, 15] seconds
//             "e2e"             ask for the verdict of the armed test
//   reply     "ok: e2e armed"                      the test was armed
//             "ok: e2e pending"                    still running (poll again)
//             "ok: e2e words=<n> ms=<ms>"           n words recognised; ms is
//                                                   the transcription time
//             "err: no-speech ms=<ms>"              nothing was heard in the
//                                                   window; ms is how long the
//                                                   daemon listened
//             "err: timed-out"                     the engine never finished
//             "err: stt-error"                     the provider threw
//             "err: stt-empty"                     speech was heard, no text
//             "err: no-engine"                     the daemon cannot transcribe
//             "err: mic-unavailable"               the microphone did not open
//             "err: cancelled"                     Escape / the cancel chord
//             "err: dictation-in-progress"          a dictation is in progress
//                                                       (never "err: busy": the
//                                                       socket's own queue-full
//                                                       and client-cap reply)
//             "err: paused"                        dictation is paused
//             "err: no-test"                       the poll found no armed test
//
// Every reply is built from the fixed vocabulary below - a count and two
// clock readings - so no transcript, path or setting can reach a client. The
// daemon side (OneShot, DryRunInjector, DryRunSink) lives in the Linux lane
// and keeps src/core untouched: the engine runs its ordinary hands-free path
// (the same FSM states the TUI and `status` report), and the dry-run effects
// are the daemon's own injector gate and sink decorator.
//
// What the engine RETAINS after a dry run (review round 3): the engine has
// no dry-run switch, so its two last-result holders take the test's content
// exactly as for a real dictation - the paste-last text (last_text_, written
// after every injection the gate dropped) and the #53 retry clip (written
// whenever a transcription throws, which includes every cancel that aborts
// a running transcription). The daemon cannot empty either holder through
// an existing interface, so it does the next best thing: OneShot remembers
// that a holder holds a dry run's content (BlocksPasteLast / BlocksRetry) and
// the daemon loop and trigger socket refuse the matching action until a
// REAL dictation replaces it - a delivered transcript restores paste-last, a
// real transcription failure (or a retry that consumed a real clip)
// restores retry. Nothing of the test can then be typed or re-transcribed.
//
// Xlib-free and header-only for the grammar on purpose: lwf_tests builds
// without X11, so the vocabulary, the parsers and the outcome mapping are
// pinned by unit tests and the daemon/doctor glue stays thin.

#include "core/DictationFSM.h"
#include "core/ErrorCode.h"
#include "core/HistoryStore.h"
#include "core/IEngineSink.h"
#include "core/ITextInjector.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

class IClock;

namespace lwf::cli::e2e {

// ---- the request grammar ---------------------------------------------------

// The window a test listens for speech, in whole seconds. Doctor asks for
// the default; the clamp bounds whatever a hand-written client sends.
inline constexpr int kMinSeconds = 3;
inline constexpr int kMaxSeconds = 15;
inline constexpr int kDefaultSeconds = 10;

struct Request {
    enum class Kind {
        Invalid,  // refused: not part of the grammar
        Arm,      // "e2e <seconds>"
        Poll,     // "e2e"
    };
    Kind kind = Kind::Invalid;
    int seconds = 0;  // Arm only: the clamped window
};

// Pure - pinned by tests. Tolerates the same leading/trailing whitespace
// ParseCommand does; everything else is strict: one decimal integer without
// a sign, clamped and saturated on overflow, or nothing at all.
Request ParseRequest(const std::string& text);
int ClampSeconds(int seconds);
// "e2e 10" / "e2e" (no newline) - exactly what ParseRequest accepts.
std::string FormatRequest(const Request& request);

// ---- the reply grammar -----------------------------------------------------

enum class Reason {
    None,  // not a wire token: the test recognised words
    NoSpeech,
    TimedOut,
    SttError,
    SttEmpty,
    NoEngine,
    MicUnavailable,
    Cancelled,
    // A dictation (or a test) is in progress. Deliberately not "busy": the
    // trigger socket already answers "err: busy" for a full command queue
    // and for its client cap, and doctor must not read eight idle clients
    // as "a dictation is in progress".
    DictationInProgress,
    Paused,
    NoTest,
};
// "no-speech" ... "" for None. Pure.
constexpr std::string_view ReasonToken(Reason reason) {
    switch (reason) {
        case Reason::None:
            return {};
        case Reason::NoSpeech:
            return "no-speech";
        case Reason::TimedOut:
            return "timed-out";
        case Reason::SttError:
            return "stt-error";
        case Reason::SttEmpty:
            return "stt-empty";
        case Reason::NoEngine:
            return "no-engine";
        case Reason::MicUnavailable:
            return "mic-unavailable";
        case Reason::Cancelled:
            return "cancelled";
        case Reason::DictationInProgress:
            return "dictation-in-progress";
        case Reason::Paused:
            return "paused";
        case Reason::NoTest:
            return "no-test";
    }
    return {};
}

// Every reason that is a wire token, in the order the header lists them.
inline constexpr std::array<Reason, 10> kReasons{
    Reason::NoSpeech,     Reason::TimedOut,    Reason::SttError, Reason::SttEmpty,
    Reason::NoEngine,     Reason::MicUnavailable, Reason::Cancelled, Reason::DictationInProgress,
    Reason::Paused,       Reason::NoTest,
};

inline constexpr std::string_view kOkArmed = "ok: e2e armed";
inline constexpr std::string_view kOkPending = "ok: e2e pending";

struct Reply {
    enum class Kind {
        Malformed,  // outside the vocabulary (including every "err:" the
                    // daemon defines elsewhere, like "err: unknown command")
        Armed,
        Pending,
        Ok,
        Error,
    };
    Kind kind = Kind::Malformed;
    std::size_t words = 0;    // Ok
    std::uint64_t ms = 0;     // Ok: transcription time; NoSpeech: listened time
    Reason reason = Reason::None;  // Error
};

Reply ParseReply(const std::string& line);
std::string FormatOk(std::size_t words, std::uint64_t ms);
// NoSpeech carries the listened time; every other reason carries nothing.
std::string FormatError(Reason reason, std::uint64_t ms = 0);

// ---- what doctor renders ---------------------------------------------------

// The verdict of one test, in doctor's vocabulary. Every daemon reason maps
// to one outcome; the first three name a test that could not even start.
enum class Outcome {
    NotRun,      // doctor ran without --e2e (the report, the TUI, plain doctor)
    Unreachable, // nothing accepted the connection
    TooOld,      // the daemon predates the command ("err: unknown command")
    Malformed,   // a reply doctor cannot use (a daemon that lost the test)
    Words,       // at least one word was recognised
    NoSpeech,
    TimedOut,
    SttError,
    SttEmpty,
    NoEngine,
    MicUnavailable,
    Cancelled,
    DictationInProgress,
    Paused,
};

// Everything the row needs. Deliberately no text member beyond `error`:
// the daemon's raw reply for the one case doctor cannot classify. A
// transcript has nowhere to live here.
struct Probe {
    Outcome outcome = Outcome::NotRun;
    std::size_t words = 0;
    std::uint64_t ms = 0;  // Words: transcription ms; NoSpeech: listened ms
    std::string error;     // Malformed: the reply verbatim
};

// The outcome of a FINAL reply (Ok or a reason). nullopt while the test is
// still pending (Armed / Pending) or the line is unusable - the caller keeps
// polling, or classifies the raw line itself (too old vs malformed).
std::optional<Outcome> FinalOutcome(const Reply& reply);

// Whitespace-separated tokens. Language neutral on purpose: only ASCII
// whitespace separates, so a UTF-8 word is one word whatever its bytes.
std::size_t CountWords(std::string_view text);

// ---- the daemon-side one-shot ----------------------------------------------

// What the daemon knows before it arms a test. Each false answer refuses
// the arm with its own reason, up front, instead of letting the engine run
// a session that could only end in a misleading "no speech".
struct Preconditions {
    bool dictation_enabled = true;
    bool engine_ready = true;
    bool capture_available = true;
    State fsm_state = State::IDLE;
};

// The one-shot test dictation. Arms a hands-free session on the engine's
// existing path and observes it through the FSM listener and the sink,
// then answers a fixed-vocabulary reply.
//
// Threads: Arm / Tick / Reply / ObserveUserCancel run on the daemon's main
// thread (the socket provider and the loop tick); ObserveTransition /
// ObserveError / ObserveResult and the real-dictation observations run on
// the engine worker thread (the FSM transition listener and the sink
// callbacks). A single mutex serialises them - the callbacks are a handful
// per session, so the cost is nothing against the simplicity of one
// consistent state.
//
// Lifecycle: Idle -> Armed (Arm) -> Running (the first transition out of
// IDLE claims the test) -> Done (the transition back to IDLE, or an
// expiry). The dry-run effects are ON exactly while Running - the result
// callback and the injection that follows it happen before the session's
// final transition on the same thread, so they always see the same verdict.
// A test the engine never claims expires after kClaimGraceMs.
//
// What the test leaves in the engine's last-result holders outlives the
// test: the two flags below (last_text_is_test_, retry_clip_is_test_) are
// set while the test runs and are cleared only by a REAL dictation's sink
// signals - never by Arm, by an expiry or by the test's own end.
// What the daemon loop must post to the engine after a OneShot::Tick.
enum class Action {
    None,
    Cancel,  // post Cancel: end the session without transcribing
    // Post PttRelease (never Toggle): stop a capture at the window and
    // transcribe it. The loop reads the FSM state a moment before it posts,
    // and StopAndTranscribe keeps the FSM in CAPTURING through the whole
    // session-end prologue, so a Tick that saw CAPTURING can hand out a stop
    // for a session that is already ending. A Toggle popped at IDLE would
    // open a NEW hands-free session with the dry-run gate off; the release
    // has no transition from IDLE (a no-op there), is drained as a no-op when
    // it lands while the engine is busy finishing, and in CAPTURING it ends
    // the session through the release hangover exactly like a real key
    // release - so the audio is still transcribed as a dry run.
    Stop,
};

// The engine has this long to take the session-starting event before the
// test is declared untaken.
inline constexpr std::int64_t kClaimGraceMs = 1000;
// After the window closes the engine has this long to deliver a result
// before the test is timed out and its session cancelled. Doctor waits
// longer than this, so the daemon's own expiry is what doctor reports.
inline constexpr std::int64_t kResultGraceMs = 30000;

class OneShot {
public:
    explicit OneShot(const IClock& clock);

    // Refuses (and arms nothing) on a false precondition or a test already
    // in flight (DictationInProgress); on None the caller posts the engine
    // event that starts the session. Main thread.
    Reason Arm(const Preconditions& pre, int seconds);
    // Once per daemon loop iteration: applies the window and the hard
    // deadline. Main thread.
    Action Tick(State fsm_state);
    // The poll reply. Holds the last verdict until the next Arm. Main thread.
    std::string Reply() const;
    // Main thread: the USER cancelled (Escape, the cancel chord,
    // `--trigger cancel`) while the test was armed or running. Recorded
    // before the cancel is posted, so the engine can act on it only after
    // the flag is set. The daemon's own deadline cancels never come through
    // here - they are already decided by the deadline. Not a verdict input
    // for a test that is not in flight.
    void ObserveUserCancel();

    // Engine thread: every FSM transition, in order.
    void ObserveTransition(State previous, Trigger trigger, State current);
    // Engine thread: an engine error. The first one during the test wins.
    void ObserveError(ErrorCode code);
    // Engine thread: the result callback's text. Counts the words, keeps
    // the count; true when the test consumed the result (a dry run - the
    // caller must not record it), false when it belongs to a normal
    // dictation.
    bool ObserveResult(std::string_view text);
    // True between the test's result and the end of its session: the
    // delivery callbacks and status lines that follow describe an injection
    // that did not happen, and must not be recorded.
    bool ConsumesDelivery() const;
    // True while the test's session is running: the injection gate drops
    // the text.
    bool Running() const;

    // ---- the engine's last-result holders ----------------------------------
    //
    // True while the daemon must NOT let the engine's PasteLast (resp.
    // Retry) action through - the hotkey loop and the trigger socket both
    // ask. Each is true while a test is in flight (Armed or Running: an
    // action posted now would pop inside the test's session and be
    // swallowed by it, or act on a holder the test is about to overwrite)
    // or while THAT holder still holds a dry run's content - the engine's
    // paste-last text (its last_text_, written after every injection the
    // gate dropped) or its retry clip (written whenever a transcription
    // throws, which includes every cancel that aborts a running one). The
    // two are tracked separately on purpose: a dry run that succeeded
    // replaces the paste-last text but leaves the retry clip as it was
    // (possibly the user's own failed dictation), and a dry run that failed
    // does the reverse - a refusal must never hide a holder that is real.
    bool BlocksPasteLast() const;
    bool BlocksRetry() const;
    // Engine thread (DryRunSink): a REAL injection or clipboard copy reached
    // the daemon's sink - the engine writes the paste-last text right before
    // it fires the delivery callback, so the holder is real again.
    void ObserveRealDelivery();
    // Engine thread (DryRunSink): the test's session changed the retry
    // holder - `available` is the engine's own notification that a clip is
    // now held (the test's audio) or was consumed (nothing held).
    void ObserveTestRetryClip(bool available);
    // Engine thread (DryRunSink): a REAL retry-availability change reached
    // the daemon's sink (a real dictation's failure holds its clip, or a
    // retry consumed a real clip) - the retry holder no longer holds a dry
    // run's audio.
    void ObserveRealRetryState();

private:
    enum class Phase { Idle, Armed, Running, Done };

    // Ends the test's session: derives the verdict. Caller holds mutex_.
    void Finalize(State previous, Trigger trigger);

    const IClock& clock_;
    mutable std::mutex mutex_;
    Phase phase_ = Phase::Idle;
    std::int64_t arm_ms_ = 0;
    std::int64_t window_ms_ = 0;
    std::int64_t transcribe_start_ms_ = 0;  // 0 = TRANSCRIBING not yet seen
    bool stop_posted_ = false;
    bool hard_cancel_posted_ = false;
    // The verdict the main thread decided at a deadline, before the engine
    // confirmed it; it outranks what the engine reports afterwards, because
    // the engine only reports the consequence of the deadline's cancel.
    Reason deadline_reason_ = Reason::None;
    std::uint64_t listened_ms_ = 0;
    bool user_cancel_seen_ = false;
    bool error_seen_ = false;
    ErrorCode error_ = ErrorCode::Unknown;
    std::size_t words_ = 0;
    bool result_seen_ = false;
    std::uint64_t result_ms_ = 0;
    Reason reason_ = Reason::None;  // Done: None = words were recognised
    std::uint64_t ms_ = 0;          // Done: the time the reason reports
    // The engine's paste-last text (last_text_) is a dry run's: set when the
    // test consumes a result (the engine assigns the holder right after the
    // gated injection), cleared by ObserveRealDelivery or by a real
    // session's successful completion transition.
    bool last_text_is_test_ = false;
    // The engine's retry clip (retry_pcm_) is a dry run's: set when the
    // test's transcription fails (the engine holds the clip unconditionally
    // after that error - including the abort a posted cancel causes) and
    // when the hold's own notification arrives; cleared by
    // ObserveRealRetryState.
    bool retry_clip_is_test_ = false;
};

// The daemon's injection gate: while the one-shot's session runs, text
// handed to the injector is dropped - never typed, never pasted, never on
// the clipboard. Every other dictation passes through untouched.
class DryRunInjector final : public ITextInjector {
public:
    DryRunInjector(ITextInjector& real, const OneShot& oneshot) : real_(real), oneshot_(oneshot) {}

    void InjectText(const std::string& text) override {
        if (oneshot_.Running()) {
            return;
        }
        real_.InjectText(text);
    }

    // The engine reads the outcome right after InjectText to pick a delivery
    // callback. For a dry run that callback is suppressed by the sink
    // decorator, so the gate answers the plain outcome; for every other
    // dictation the real injector's mode passes through untouched - a
    // Wayland "copied, paste manually" must never read as delivered.
    InjectionOutcome LastOutcome() const override {
        return oneshot_.Running() ? InjectionOutcome::Delivered : real_.LastOutcome();
    }

private:
    ITextInjector& real_;
    const OneShot& oneshot_;
};

// The daemon's sink decorator: feeds the one-shot what it needs to know
// (errors, results, transitions arrive through the FSM listener) and holds
// back the effects a dry run must not have - the history record, the usage
// counters, the delivery toasts and the delivery status lines. Everything
// else reaches the daemon's sink unchanged, and the two REAL-dictation
// signals below also clear the one-shot's holder flags.
class DryRunSink final : public IEngineSink {
public:
    DryRunSink(IEngineSink& inner, OneShot& oneshot) : inner_(inner), oneshot_(oneshot) {}

    void OnStatus(const std::string& message) override {
        if (oneshot_.ConsumesDelivery()) {
            return;
        }
        inner_.OnStatus(message);
    }

    void OnError(ErrorCode code, const std::string& detail) override {
        oneshot_.ObserveError(code);
        inner_.OnError(code, detail);
    }

    void OnDictationResult(const HistoryEntry& entry) override {
        if (oneshot_.ObserveResult(entry.text)) {
            return;
        }
        inner_.OnDictationResult(entry);
    }

    // A delivery that passed ConsumesDelivery() belongs to a real dictation
    // (or a real paste-last / retry): the engine's paste-last text is real
    // from here on.
    void OnDictationInjected() override {
        if (oneshot_.ConsumesDelivery()) {
            return;
        }
        oneshot_.ObserveRealDelivery();
        inner_.OnDictationInjected();
    }

    void OnDictationCopied() override {
        if (oneshot_.ConsumesDelivery()) {
            return;
        }
        oneshot_.ObserveRealDelivery();
        inner_.OnDictationCopied();
    }

    void OnPartialTranscript(const std::string& text) override { inner_.OnPartialTranscript(text); }

    // The engine announces a held clip right after the STT error it holds
    // it for. While the test runs that clip is the TEST's audio: the daemon
    // must neither show its "retry available" toast (it would invite a
    // retry of the test) nor forget that the holder is no longer real.
    void OnRetryAvailable(bool available) override {
        if (oneshot_.Running()) {
            oneshot_.ObserveTestRetryClip(available);
            return;
        }
        oneshot_.ObserveRealRetryState();
        inner_.OnRetryAvailable(available);
    }

private:
    IEngineSink& inner_;
    OneShot& oneshot_;
};

}  // namespace lwf::cli::e2e
