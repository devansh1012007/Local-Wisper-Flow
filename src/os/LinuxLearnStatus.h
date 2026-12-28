#pragma once

// Issue #81: the learn-outcome file - how the daemon tells the TUI how a
// hotkey capture ended.
//
// The TUI cannot watch the keyboard (only the daemon's X11 listener holds
// the grab), so it asks the daemon over the trigger socket and then has to
// learn the result. Watching config.json for a changed hotkey_ptt is not
// enough: pressing the CURRENT chord again captures it unchanged, and an
// Escape that the keyboard grab swallows never reaches the TUI. The daemon
// therefore publishes one line per learn session in <data dir>/learn.status:
//
//   <requested_at_ms> captured <label>
//   <requested_at_ms> cancelled
//   <requested_at_ms> timeout
//   <requested_at_ms> ended
//   <requested_at_ms> ignored <reason>
//
// `captured` carries the chord's label - HotkeyBinding::Serialize output,
// the same text the daemon logs - and nothing else about the chord.
// `ignored` carries a fixed reason (built without X11, no X11 backend, the
// worker is gone): the request never started a session. `ended` means the
// session ran and finished without a chord. `cancelled` and `timeout` are
// the listener's own two exits (Escape / budget); this daemon cannot tell
// them apart (LinuxHotkeyListener exposes no "learn mode still active"
// state), so it writes `ended` for both and a listener that does expose it
// can write the precise one without a format change.
//
// INVARIANT: requested_at_ms is CLOCK_MONOTONIC milliseconds (SteadyNowMs).
// The daemon stamps a session when it processes the request; the TUI stamps
// the moment it sends. CLOCK_MONOTONIC is one clock for every process on
// the machine and never steps, so "stamp >= my send stamp" means "written
// for my request" - the outcome a PREVIOUS capture left in the file never
// passes, however quickly the next capture starts. The wall clock is not
// used for this: it can step backwards.
//
// INVARIANT: the file is replaced atomically (unique tmp + rename) and is
// created 0600 like every other file under the data dir (P1-9). A reader
// sees either the previous line or the new one, never a partial write.
// The file is ephemeral: a write lost to a crash only makes the TUI fall
// back to its own capture window, so it is not fsynced.

#include "os/LinuxHotkeyListener.h"  // kLearnModeTimeoutMs (Xlib-free)

#include <cstdint>
#include <optional>
#include <string>

namespace lwf::linuxplatform {

enum class LearnOutcome {
    Captured,  // a chord was learned; detail is its label
    Cancelled, // the listener's Escape exit (reserved: see above)
    TimedOut,  // the listener's budget exit (reserved: see above)
    Ended,     // the session finished without a chord (Escape or budget)
    Ignored,   // no session started; detail is the reason
};

struct LearnStatus {
    std::int64_t requested_at_ms = 0;
    LearnOutcome outcome = LearnOutcome::Ended;
    std::string detail;  // label (Captured) or reason (Ignored); "" otherwise
};

// How long after the listener's own budget the daemon declares a session
// ended. The listener's worker polls at most 100 ms before it picks the
// request up and honors its deadline on the next pass, so its session is
// over within ~200 ms of requested + kLearnModeTimeoutMs; the rest of this
// margin is the daemon loop's own pass. A chord is still preferred over
// this deadline (LearnSession::Poll checks the binding first).
inline constexpr std::int64_t kLearnSettleMs = 500;

// CLOCK_MONOTONIC milliseconds; the clock both stamps come from.
std::int64_t SteadyNowMs();

// "captured" / "cancelled" / "timeout" / "ended" / "ignored".
const char* LearnOutcomeName(LearnOutcome outcome);
// The token back, or nullopt for anything else.
std::optional<LearnOutcome> ParseLearnOutcome(const std::string& token);

// One line WITHOUT the trailing newline, or nullopt when the status cannot
// be represented: a negative stamp, an outcome that needs a detail without
// one (or one that must not have a detail with one), or a detail with
// control characters or padding spaces. ParseLearnStatus(*f(s)) == s for
// every status f accepts. Pure - pinned by tests.
std::optional<std::string> FormatLearnStatus(const LearnStatus& status);
// The inverse; nullopt for anything that is not exactly one well-formed
// line (the stamp must be a non-negative decimal integer). Pure.
std::optional<LearnStatus> ParseLearnStatus(const std::string& line);

// <data dir>/learn.status
std::string LearnStatusPath(const std::string& data_dir);

// Write the line atomically and 0600. False when the status is not
// representable or the file could not be written; nothing is left behind.
bool WriteLearnStatus(const std::string& path, const LearnStatus& status);
// The file's status, or nullopt when it is absent, unreadable, empty or
// malformed (an older daemon never writes it).
std::optional<LearnStatus> ReadLearnStatus(const std::string& path);

// The daemon's bookkeeping for the one learn session it can have in flight.
// Pure (the clock is passed in) so the deadline logic is unit-testable.
class LearnSession {
public:
    // The listener accepted a learn request processed at `now_ms`.
    void NoteRequested(std::int64_t now_ms);
    bool pending() const { return pending_; }
    std::int64_t requested_at_ms() const { return requested_at_ms_; }

    // One daemon-loop pass. `took_binding` says TryTakeLearnedBinding
    // returned a chord on this pass - that is the capture, whatever the
    // clock says, and it ends the session. Otherwise a pending session ends
    // once requested_at_ms + kLearnModeTimeoutMs + kLearnSettleMs has
    // passed. Returns the status to publish (detail empty: the caller adds
    // the label or reason), or nullopt when there is nothing to publish.
    std::optional<LearnStatus> Poll(std::int64_t now_ms, bool took_binding);

private:
    bool pending_ = false;
    std::int64_t requested_at_ms_ = 0;
};

}  // namespace lwf::linuxplatform
