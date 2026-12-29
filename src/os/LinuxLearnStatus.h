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
//   <requested_at_ms> conflict <label>      (issue #85)
//
// `captured` carries the chord's label - HotkeyBinding::Serialize output,
// the same text the daemon logs - and nothing else about the chord.
// `conflict` (issue #85) carries the same label and means the chord was
// captured but NOT saved and NOT applied: it shadows another configured
// binding (os/LinuxHotkeyRules.h). The TUI names the other binding and lets
// the user keep the chord (saving it through the normal settings path) or
// cancel.
// `ignored` carries a fixed reason - built without X11, no X11 backend, the
// worker is gone (the request never started a session), or a chord that was
// captured but could not be saved to config.json - and means the TUI must
// not report a chord as set. `ended` means the session ran and finished
// without a chord; the daemon writes it on the first loop pass after the
// listener reports its session over (LinuxHotkeyListener::LearnBusy), so an
// Escape ends the TUI's wait within ~50 ms. `cancelled` and `timeout` are
// the listener's own two exits
// (Escape / budget); the listener does not say WHICH exit ended the session
// (it only logs it), so this daemon writes `ended` for both and a listener
// that exposes the reason can write the precise one without a format change.
//
// INVARIANT: requested_at_ms is CLOCK_MONOTONIC milliseconds (SteadyNowMs).
// The daemon stamps a session when it processes the request; the TUI stamps
// the moment it sends. CLOCK_MONOTONIC is one clock for every process on
// the machine and never steps, so within one boot "stamp >= my send stamp"
// means "written for my request" - the outcome a PREVIOUS capture left in
// the file never passes, however quickly the next capture starts. The clock
// does RESET at boot, though: a line kept across a reboot carries the
// previous boot's uptime and can be larger than the new boot's send stamp,
// passing the lower bound on its own. Hence the two guards: the daemon
// removes the file when it starts (RemoveLearnStatus - the daemon is a
// process, so a reboot always restarts it), and the TUI also bounds the
// stamp from above by its capture window (IsLearnStatusForCapture). The
// wall clock is not used for this: it can step backwards.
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
    Ignored,   // no chord to report as set: no session started, or the save failed; detail is the reason
    Conflict,  // issue #85: captured but not saved - it shadows another binding; detail is its label
};

struct LearnStatus {
    std::int64_t requested_at_ms = 0;
    LearnOutcome outcome = LearnOutcome::Ended;
    std::string detail;  // label (Captured) or reason (Ignored); "" otherwise
};

// The fallback deadline for a session the listener never reports over: the
// listener's budget (kLearnModeTimeoutMs) plus this margin. The listener's
// worker polls at most 100 ms before it picks the request up and honors its
// deadline on the next pass, so its session is normally over within ~200 ms
// of requested + kLearnModeTimeoutMs; the rest of this margin is the daemon
// loop's own pass. Normally the daemon does not wait for this: it publishes
// `ended` as soon as the listener says the session is over (LearnSession::Poll
// takes that flag). A chord is still preferred over the deadline either way.
inline constexpr std::int64_t kLearnSettleMs = 500;

// CLOCK_MONOTONIC milliseconds; the clock both stamps come from.
std::int64_t SteadyNowMs();

// "captured" / "cancelled" / "timeout" / "ended" / "ignored" / "conflict".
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
// Remove the file (a no-op when it is absent). The daemon calls this once
// when it starts: CLOCK_MONOTONIC restarts at boot, so a line kept across a
// reboot could otherwise pass the TUI's stamp test (see the INVARIANT).
// True when nothing is left at `path`; false when it still exists (the
// caller then relies on the TUI's stamp window alone). Never throws.
bool RemoveLearnStatus(const std::string& path);

// The TUI's acceptance rule for a line read from the file: it belongs to the
// capture whose command was sent at `sent_at_ms` only when its stamp lies
// in [sent_at_ms, sent_at_ms + window_ms] - the daemon stamps the request
// when it processes it, which is this side of the send and well inside the
// capture window. The lower bound rejects the outcome of an earlier capture
// (same boot); the upper bound rejects a line from before a reboot, whose
// stamp is the previous boot's uptime and can exceed any stamp of this boot
// by hours. Pure - pinned by tests.
bool IsLearnStatusForCapture(const LearnStatus& status, std::int64_t sent_at_ms,
                             std::int64_t window_ms);

// The `ignored` reason a learn request is refused with, or nullopt when it
// may start a session: the X11 listener must exist (an evdev session or
// Wayland has none) and its worker thread must be alive
// (LinuxHotkeyListener::WorkerAlive - NOT HookInstalled, which only says
// that a chord is grabbed: a daemon started with an unparseable hotkey_ptt
// installs zero grabs and would otherwise refuse every capture until a
// restart). Pure - the daemon's RequestHotkeyLearn decides through it.
std::optional<std::string> LearnRequestRefusal(bool x11_listener, bool worker_alive);

// The daemon's bookkeeping for the one learn session it can have in flight.
// Pure (the clock is passed in) so the deadline logic is unit-testable.
class LearnSession {
public:
    // The listener accepted a learn request for chord key `target_key`
    // (os/LinuxHotkeyRules.h kChordKeys; the daemon saves a captured chord
    // under that key). Issue #85: a second request restarts the session and
    // retargets it.
    void NoteRequested(std::int64_t now_ms, const std::string& target_key);
    bool pending() const { return pending_; }
    std::int64_t requested_at_ms() const { return requested_at_ms_; }
    const std::string& target_key() const { return target_key_; }

    // One daemon-loop pass. `took_binding` says TryTakeLearnedBinding
    // returned a chord on this pass - that is the capture, whatever the
    // clock says, and it ends the session. `listener_busy` says the
    // listener still owes an outcome (LinuxHotkeyListener::LearnBusy: it
    // has not picked the request up yet, or its learn session is active);
    // the caller samples it BEFORE the take, so "not busy" means the take
    // is final. Without a chord, a pending session ends as soon as the
    // listener is no longer busy (Escape, the listener's own budget, a
    // keyboard grab that was refused) - and, as the fallback for a listener
    // that never reports (a worker that lost its X connection), once
    // requested_at_ms + kLearnModeTimeoutMs + kLearnSettleMs has passed.
    // Returns the status to publish (detail empty: the caller adds the
    // label or reason), or nullopt when there is nothing to publish.
    std::optional<LearnStatus> Poll(std::int64_t now_ms, bool took_binding,
                                    bool listener_busy);

private:
    bool pending_ = false;
    std::int64_t requested_at_ms_ = 0;
    std::string target_key_;  // the chord key a capture saves into
};

}  // namespace lwf::linuxplatform
