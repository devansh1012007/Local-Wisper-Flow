#include "cli/E2eDictation.h"

#include "core/IClock.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <string_view>

namespace lwf::cli::e2e {
namespace {

// The whitespace ParseCommand tolerates at both ends of a line.
constexpr std::string_view kTrimSet = " \t\r\n";

std::string_view Trim(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(kTrimSet);
    if (begin == std::string_view::npos) {
        return {};
    }
    const std::size_t end = text.find_last_not_of(kTrimSet);
    return text.substr(begin, end - begin + 1);
}

bool IsDigits(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

// Parses an unsigned decimal without a sign; false on overflow (a count
// that doesn't fit is a malformed line, not a clamped one - clamping is the
// request grammar's business, where a window has a documented range).
bool ParseCount(std::string_view digits, std::uint64_t& out) {
    if (!IsDigits(digits)) {
        return false;
    }
    std::uint64_t value = 0;
    for (const char digit : digits) {
        const std::uint64_t d = static_cast<std::uint64_t>(digit - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - d) / 10) {
            return false;
        }
        value = value * 10 + d;
    }
    out = value;
    return true;
}

constexpr std::string_view kOkWordsPrefix = "ok: e2e words=";
constexpr std::string_view kMsKey = " ms=";
constexpr std::string_view kErrPrefix = "err: ";

// The reason a daemon-side error code maps to. The microphone codes are
// the engine's own verdict that no audio can be captured; everything else
// that can be raised during a session's transcription is a transcription
// error (the daemon logs the code and detail as before).
Reason ReasonFor(ErrorCode code) {
    switch (code) {
        case ErrorCode::MicUnavailable:
        case ErrorCode::MicLost:
            return Reason::MicUnavailable;
        default:
            return Reason::SttError;
    }
}

}  // namespace

int ClampSeconds(int seconds) {
    return seconds < kMinSeconds ? kMinSeconds
                                 : (seconds > kMaxSeconds ? kMaxSeconds : seconds);
}

Request ParseRequest(const std::string& text) {
    const std::string_view line = Trim(text);
    Request request;
    if (line == "e2e") {
        request.kind = Request::Kind::Poll;
        return request;
    }
    constexpr std::string_view kArmPrefix = "e2e ";
    if (line.size() <= kArmPrefix.size() || line.substr(0, kArmPrefix.size()) != kArmPrefix) {
        return request;
    }
    const std::string_view window = line.substr(kArmPrefix.size());
    if (!IsDigits(window)) {
        return request;
    }
    // Saturate at the clamp's maximum while parsing: anything above it is
    // the maximum, and a value too long for the integer is too.
    std::uint64_t value = 0;
    for (const char digit : window) {
        value = value * 10 + static_cast<std::uint64_t>(digit - '0');
        if (value >= static_cast<std::uint64_t>(kMaxSeconds)) {
            value = kMaxSeconds;
            break;
        }
    }
    request.kind = Request::Kind::Arm;
    request.seconds = ClampSeconds(static_cast<int>(value));
    return request;
}

std::string FormatRequest(const Request& request) {
    switch (request.kind) {
        case Request::Kind::Arm:
            return "e2e " + std::to_string(request.seconds);
        case Request::Kind::Poll:
            return "e2e";
        case Request::Kind::Invalid:
            break;
    }
    return {};
}

Reply ParseReply(const std::string& line) {
    Reply reply;
    if (line == kOkArmed) {
        reply.kind = Reply::Kind::Armed;
        return reply;
    }
    if (line == kOkPending) {
        reply.kind = Reply::Kind::Pending;
        return reply;
    }
    const auto starts_with = [&line](std::string_view prefix) {
        return line.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), line.begin());
    };
    if (starts_with(kOkWordsPrefix)) {
        // "ok: e2e words=<n> ms=<ms>", nothing else: the count must be at
        // least one (a success with no words is a contradiction), the
        // ms key follows exactly once, and the line ends there.
        std::string_view rest(line);
        rest.remove_prefix(kOkWordsPrefix.size());
        const std::size_t ms_key = rest.find(kMsKey);
        std::uint64_t words = 0;
        if (ms_key == std::string_view::npos || !ParseCount(rest.substr(0, ms_key), words) ||
            words == 0 || words > std::numeric_limits<std::size_t>::max()) {
            return reply;
        }
        const std::string_view ms = rest.substr(ms_key + kMsKey.size());
        std::uint64_t ms_value = 0;
        if (!ParseCount(ms, ms_value)) {
            return reply;
        }
        reply.kind = Reply::Kind::Ok;
        reply.words = static_cast<std::size_t>(words);
        reply.ms = ms_value;
        return reply;
    }
    if (starts_with(kErrPrefix)) {
        std::string_view rest(line);
        rest.remove_prefix(kErrPrefix.size());
        const std::size_t space = rest.find(' ');
        const std::string_view token = rest.substr(0, space);
        for (const Reason reason : kReasons) {
            if (token != ReasonToken(reason)) {
                continue;
            }
            if (space == std::string_view::npos) {
                if (reason == Reason::NoSpeech) {
                    return reply;  // no-speech carries the listened time
                }
                reply.kind = Reply::Kind::Error;
                reply.reason = reason;
                return reply;
            }
            // Exactly one "ms=<ms>" detail after the space, on no-speech only.
            const std::string_view detail = rest.substr(space + 1);
            constexpr std::string_view kMsDetailKey = "ms=";
            if (reason != Reason::NoSpeech || detail.size() < kMsDetailKey.size() ||
                detail.substr(0, kMsDetailKey.size()) != kMsDetailKey) {
                return reply;
            }
            std::uint64_t ms_value = 0;
            if (!ParseCount(detail.substr(kMsDetailKey.size()), ms_value)) {
                return reply;
            }
            reply.kind = Reply::Kind::Error;
            reply.reason = reason;
            reply.ms = ms_value;
            return reply;
        }
    }
    return reply;
}

std::string FormatOk(std::size_t words, std::uint64_t ms) {
    return std::string(kOkWordsPrefix) + std::to_string(words) + std::string(kMsKey) +
           std::to_string(ms);
}

std::string FormatError(Reason reason, std::uint64_t ms) {
    std::string line(kErrPrefix);
    line.append(ReasonToken(reason));
    if (reason == Reason::NoSpeech) {
        line += std::string(kMsKey) + std::to_string(ms);
    }
    return line;
}

std::optional<Outcome> FinalOutcome(const Reply& reply) {
    switch (reply.kind) {
        case Reply::Kind::Armed:
        case Reply::Kind::Pending:
        case Reply::Kind::Malformed:
            return std::nullopt;
        case Reply::Kind::Ok:
            return Outcome::Words;
        case Reply::Kind::Error:
            break;
    }
    switch (reply.reason) {
        case Reason::NoSpeech:
            return Outcome::NoSpeech;
        case Reason::TimedOut:
            return Outcome::TimedOut;
        case Reason::SttError:
            return Outcome::SttError;
        case Reason::SttEmpty:
            return Outcome::SttEmpty;
        case Reason::NoEngine:
            return Outcome::NoEngine;
        case Reason::MicUnavailable:
            return Outcome::MicUnavailable;
        case Reason::Cancelled:
            return Outcome::Cancelled;
        case Reason::DictationInProgress:
            return Outcome::DictationInProgress;
        case Reason::Paused:
            return Outcome::Paused;
        // A poll with no armed test after a successful arm: the daemon lost
        // the test. Not a reason doctor can name, so it reads as unusable.
        case Reason::NoTest:
            return Outcome::Malformed;
        case Reason::None:
            break;
    }
    return std::nullopt;
}

std::size_t CountWords(std::string_view text) {
    std::size_t words = 0;
    bool in_word = false;
    for (const char c : text) {
        const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (!space && !in_word) {
            ++words;
        }
        in_word = !space;
    }
    return words;
}

// ---- OneShot -----------------------------------------------------------------

OneShot::OneShot(const IClock& clock) : clock_(clock) {}

Reason OneShot::Arm(const Preconditions& pre, int seconds) {
    const std::lock_guard<std::mutex> lock(mutex_);
    // The refusals that need no test in flight. Each one would otherwise end
    // the same way - a session that cannot hear or cannot transcribe reports
    // "no speech", which is the wrong fix for every one of them.
    if (!pre.dictation_enabled) {
        return Reason::Paused;
    }
    if (!pre.engine_ready) {
        return Reason::NoEngine;
    }
    if (!pre.capture_available) {
        return Reason::MicUnavailable;
    }
    if (pre.fsm_state != State::IDLE || phase_ == Phase::Armed || phase_ == Phase::Running) {
        return Reason::DictationInProgress;
    }
    phase_ = Phase::Armed;
    arm_ms_ = clock_.NowMs();
    window_ms_ = static_cast<std::int64_t>(ClampSeconds(seconds)) * 1000;
    transcribe_start_ms_ = 0;
    stop_posted_ = false;
    hard_cancel_posted_ = false;
    deadline_reason_ = Reason::None;
    listened_ms_ = 0;
    user_cancel_seen_ = false;
    error_seen_ = false;
    words_ = 0;
    result_seen_ = false;
    result_ms_ = 0;
    reason_ = Reason::None;
    ms_ = 0;
    // DECISION: the holder flags are deliberately NOT reset here. They
    // describe the engine's last-result holders, which a new arm leaves as
    // they are: this test's session may overwrite them (then the flags are
    // set again), may end before touching them (a cancelled armed session:
    // the previous dry run's content is still there), or may follow a real
    // dictation that already cleared them.
    return Reason::None;
}

Action OneShot::Tick(State fsm_state) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == Phase::Idle || phase_ == Phase::Done) {
        return Action::None;
    }
    const std::int64_t now = clock_.NowMs();
    if (phase_ == Phase::Armed && fsm_state == State::IDLE) {
        // Not claimed yet. Past the claim grace the engine never took the
        // session-starting event: the test is over, and a cancel follows so
        // that the event, if it is merely late, cannot open a normal
        // dictation under a test that no longer exists.
        if (now >= arm_ms_ + kClaimGraceMs) {
            phase_ = Phase::Done;
            reason_ = Reason::TimedOut;
            return Action::Cancel;
        }
        return Action::None;
    }
    if (now < arm_ms_ + window_ms_) {
        return Action::None;
    }
    // The window is closed. A session still waiting for speech is over:
    // nothing was heard in the window.
    if (fsm_state == State::ARMED && deadline_reason_ == Reason::None) {
        deadline_reason_ = Reason::NoSpeech;
        listened_ms_ = static_cast<std::uint64_t>(now - arm_ms_);
        return Action::Cancel;
    }
    // A session still capturing is stopped and what it heard is transcribed
    // - once. The loop posts the RELEASE for it (Action::Stop): the state
    // read above can be a moment stale (the engine keeps CAPTURING through
    // its session-end prologue), and a Toggle that popped at IDLE would open
    // a new, non-dry-run session.
    if (fsm_state == State::CAPTURING && !stop_posted_) {
        stop_posted_ = true;
        return Action::Stop;
    }
    // Past the result grace the engine has not delivered: the test is over
    // and its session is cancelled - once.
    if (now >= arm_ms_ + window_ms_ + kResultGraceMs && !hard_cancel_posted_) {
        hard_cancel_posted_ = true;
        if (deadline_reason_ == Reason::None) {
            deadline_reason_ = Reason::TimedOut;
        }
        return Action::Cancel;
    }
    return Action::None;
}

std::string OneShot::Reply() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    switch (phase_) {
        case Phase::Idle:
            return FormatError(Reason::NoTest);
        case Phase::Armed:
        case Phase::Running:
            return std::string(kOkPending);
        case Phase::Done:
            break;
    }
    if (reason_ == Reason::None) {
        return FormatOk(words_, ms_);
    }
    return FormatError(reason_, ms_);
}

void OneShot::ObserveUserCancel() {
    const std::lock_guard<std::mutex> lock(mutex_);
    // A cancel for a test that is not in flight belongs to a normal
    // dictation (or to nothing) and is not a verdict input.
    if (phase_ == Phase::Armed || phase_ == Phase::Running) {
        user_cancel_seen_ = true;
    }
}

void OneShot::ObserveTransition(State previous, Trigger trigger, State current) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == Phase::Armed && previous == State::IDLE) {
        // The session that left IDLE is the test's.
        phase_ = Phase::Running;
    }
    if (phase_ == Phase::Running && current == State::TRANSCRIBING && transcribe_start_ms_ == 0) {
        transcribe_start_ms_ = clock_.NowMs();
    }
    if (phase_ == Phase::Running && current == State::IDLE) {
        Finalize(previous, trigger);
        return;
    }
    // A session the test does not own ended through SST_COMPLETE into IDLE:
    // the engine's only two "emit succeeded" exits - ReportAndInject after
    // it wrote the paste-last text, and a command-mode edit after it wrote
    // the edited text - end exactly this way (every failure, discard and
    // cancel leaves through SST_FAILED, CANCEL or HOTKEY_RELEASE). The
    // command-mode exit fires no delivery callback, so this transition is
    // the one structured signal that its text replaced the holder.
    if (current == State::IDLE && trigger == Trigger::SST_COMPLETE) {
        last_text_is_test_ = false;
    }
}

void OneShot::ObserveError(ErrorCode code) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == Phase::Running && !error_seen_) {
        error_seen_ = true;
        error_ = code;
    }
    // The engine holds the session's clip in its retry holder after a
    // transcription error, unconditionally - and a cancel posted while the
    // provider works aborts it, which the real provider reports as exactly
    // this error. The hold's own notification (OnRetryAvailable) follows
    // and sets the flag again; setting it here too means the flag cannot
    // lag the holder even if that notification were ever skipped.
    if (phase_ == Phase::Running && code == ErrorCode::SttFailed) {
        retry_clip_is_test_ = true;
    }
}

bool OneShot::ObserveResult(std::string_view text) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ != Phase::Running) {
        return false;
    }
    words_ = CountWords(text);
    result_seen_ = true;
    result_ms_ = static_cast<std::uint64_t>(clock_.NowMs());
    // The engine assigns its paste-last text right after the injection this
    // result precedes - and the gate, which is still closed, lets that
    // assignment through unchanged. The flag is set a few statements early
    // (before the assignment): a paste-last refused in that gap is refused
    // for the right reason a moment soon, never for the wrong one.
    last_text_is_test_ = true;
    return true;
}

bool OneShot::ConsumesDelivery() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return phase_ == Phase::Running && result_seen_;
}

bool OneShot::Running() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return phase_ == Phase::Running;
}

bool OneShot::BlocksPasteLast() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return phase_ == Phase::Armed || phase_ == Phase::Running || last_text_is_test_;
}

bool OneShot::BlocksRetry() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return phase_ == Phase::Armed || phase_ == Phase::Running || retry_clip_is_test_;
}

void OneShot::ObserveRealDelivery() {
    const std::lock_guard<std::mutex> lock(mutex_);
    last_text_is_test_ = false;
}

void OneShot::ObserveTestRetryClip(bool available) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == Phase::Running) {
        retry_clip_is_test_ = available;
    }
}

void OneShot::ObserveRealRetryState() {
    const std::lock_guard<std::mutex> lock(mutex_);
    // A real clip is held now, or the holder is empty: either way it is not
    // a dry run's audio any more.
    retry_clip_is_test_ = false;
}

void OneShot::Finalize(State previous, Trigger trigger) {
    // Precedence: what the engine delivered outranks what the main thread
    // decided at a deadline, which outranks the user's cancel, which
    // outranks what the engine reported as an error (after a deadline's
    // cancel or the user's, an error - the provider's abort - is the
    // cancel's consequence), which outranks the shape of the final
    // transition.
    const std::int64_t now = clock_.NowMs();
    if (result_seen_) {
        reason_ = Reason::None;
        // The transcription time: from the moment the session stopped
        // listening to the moment its text arrived. A result without an
        // observed TRANSCRIBING (no production path produces one) falls back
        // to the whole test.
        const std::int64_t start = transcribe_start_ms_ > 0 ? transcribe_start_ms_ : arm_ms_;
        ms_ = static_cast<std::uint64_t>(std::max<std::int64_t>(0, result_ms_ - start));
    } else if (deadline_reason_ != Reason::None) {
        reason_ = deadline_reason_;
        ms_ = listened_ms_;
    } else if (user_cancel_seen_) {
        // Escape / the cancel chord. In ARMED and CAPTURING the engine's
        // final transition says the same (CANCEL below); while the provider
        // works, the cancel aborts it, and the engine reports that abort
        // as a transcription error - the user's action, not an STT failure.
        reason_ = Reason::Cancelled;
    } else if (error_seen_) {
        reason_ = ReasonFor(error_);
    } else if (trigger == Trigger::CANCEL) {
        reason_ = Reason::Cancelled;
    } else if (previous == State::ARMED) {
        // The engine ended the armed session itself (its own recording
        // limit, or a release): nothing was heard.
        reason_ = Reason::NoSpeech;
        ms_ = static_cast<std::uint64_t>(std::max<std::int64_t>(0, now - arm_ms_));
    } else {
        // The audio the VAD accepted as speech produced no text.
        reason_ = Reason::SttEmpty;
    }
    phase_ = Phase::Done;
}

}  // namespace lwf::cli::e2e
