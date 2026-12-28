#pragma once

// Issue #63 ("Linux: clipboard can be restored before a slow app has pasted"):
// the Xlib-free decisions of the in-process X11 CLIPBOARD owner
// (os/X11SelectionOwner.cpp). The daemon used to place a dictation through an
// `xclip` subprocess; xclip owns the selection and answers the paste itself,
// so the only restore trigger the daemon had was a timer. Owning the
// selection in-process makes the paste observable: before an application can
// read the clipboard it has to send the owner a SelectionRequest.
//
// Everything here is pure so lwf_tests (built without X11) can pin it; the
// owner is the thin Xlib glue around these decisions.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lwf {
namespace x11sel {

// Targets the owner advertises on TARGETS, in this order. TIMESTAMP and
// TARGETS are the ICCCM bookkeeping atoms every requestor asks for first;
// the rest are the plain-text targets. COMPOUND_TEXT is deliberately not
// offered: the owner has no compound-text encoder, and a requestor that is
// refused it falls back to UTF8_STRING or STRING, which it also asks for.
inline std::vector<std::string> OfferedTargets() {
    return {"TIMESTAMP",    "TARGETS",       "UTF8_STRING",
            "STRING",       "TEXT",          "text/plain",
            "text/plain;charset=utf-8"};
}

// Whether the owner serves <requested>, by exact atom name (atoms are
// case-sensitive). The same exact name then selects the encoding
// (EncodeSelectionText) and the property type (IsLatin1Target), so a served
// request always gets the bytes its atom promises.
inline bool ShouldServeTarget(const std::string& requested,
                              const std::vector<std::string>& offered) {
    return std::find(offered.begin(), offered.end(), requested) != offered.end();
}

// Decodes one UTF-8 sequence at <index>; advances <index> past it. Returns
// false for a malformed or truncated sequence (index then advances by one
// byte so the caller resynchronises).
inline bool DecodeUtf8At(const std::string& text, std::size_t& index, std::uint32_t& codepoint) {
    const unsigned char first = static_cast<unsigned char>(text[index]);
    std::size_t length = 0;
    std::uint32_t cp = 0;
    if (first < 0x80u) {
        length = 1;
        cp = first;
    } else if ((first & 0xE0u) == 0xC0u) {
        length = 2;
        cp = first & 0x1Fu;
    } else if ((first & 0xF0u) == 0xE0u) {
        length = 3;
        cp = first & 0x0Fu;
    } else if ((first & 0xF8u) == 0xF0u) {
        length = 4;
        cp = first & 0x07u;
    } else {
        ++index;
        return false;
    }
    if (index + length > text.size()) {
        index = text.size();  // truncated tail: nothing left to resync on
        return false;
    }
    for (std::size_t offset = 1; offset < length; ++offset) {
        const unsigned char next = static_cast<unsigned char>(text[index + offset]);
        if ((next & 0xC0u) != 0x80u) {
            ++index;
            return false;
        }
        cp = (cp << 6) | (next & 0x3Fu);
    }
    index += length;
    codepoint = cp;
    return true;
}

// The targets whose reply is Latin-1 (ICCCM 2.6.2: STRING and TEXT). One
// predicate serves both decisions that depend on it - how the bytes are
// encoded (EncodeSelectionText) and which property type the owner writes -
// so the two can never disagree.
inline bool IsLatin1Target(const std::string& target) {
    return target == "STRING" || target == "TEXT";
}

inline std::string EncodeSelectionText(const std::string& target, const std::string& utf8) {
    if (!IsLatin1Target(target)) {
        return utf8;
    }
    std::string out;
    out.reserve(utf8.size());
    std::size_t index = 0;
    while (index < utf8.size()) {
        std::uint32_t codepoint = 0;
        if (!DecodeUtf8At(utf8, index, codepoint)) {
            out.push_back('?');
            continue;
        }
        out.push_back(codepoint <= 0xFFu ? static_cast<char>(codepoint) : '?');
    }
    return out;
}

// Xlib's CurrentTime: the requestor let the server stamp its request, so the
// SelectionRequest carries no time the owner could compare against.
constexpr std::uint32_t kCurrentTime = 0;

// ICCCM 2.2 (selection owner responsibilities): the owner serves a request
// only when the requestor's timestamp lies within its period of ownership -
// a request stamped earlier was meant for the previous owner. Server time is
// a 32-bit millisecond counter that wraps about every 49.7 days, so the
// comparison is made on the signed difference rather than on the values.
inline bool RequestTimeWithinOwnership(std::uint32_t request_time,
                                       std::uint32_t owned_since) {
    if (request_time == kCurrentTime) {
        return true;
    }
    return static_cast<std::int32_t>(request_time - owned_since) >= 0;
}

// Absolute cap on the text served in-process: the owner does not implement
// the INCR chunked transfer (a transcript is a few KiB). The effective cap is
// lower on a server whose requests are smaller than this (ServeCapBytes).
constexpr std::size_t kMaxServedBytes = 1024u * 1024u;

// Room left below the server's maximum request size for the ChangeProperty
// request header and the padding to four bytes.
constexpr long kRequestHeadroomBytes = 1024;

// The largest text the owner serves in-process on a server whose largest
// request is <max_request_bytes> bytes. Xlib reports its two maxima in
// 4-byte units (XExtendedMaxRequestSize, zero without BIG-REQUESTS, else
// XMaxRequestSize), so the owner multiplies by four before calling this.
// The whole dictation goes out in one XChangeProperty request, so a longer
// text cannot be served in one piece; the injector falls back to xclip,
// which speaks INCR, for anything above the cap. Zero when there is no room
// for data.
inline std::size_t ServeCapBytes(long max_request_bytes) {
    if (max_request_bytes <= kRequestHeadroomBytes) {
        return 0;
    }
    const std::size_t room = static_cast<std::size_t>(max_request_bytes - kRequestHeadroomBytes);
    return room < kMaxServedBytes ? room : kMaxServedBytes;
}

// Quiet time required after the most recent counted request before the
// previous clipboard is restored. A paste is not one request: the requestor
// asks for the text, reads the reply, and may ask for another text target
// (STRING after a refused UTF8_STRING), and a busy application can stall
// between two of them. Restoring inside that gap is exactly the failure
// this change fixes, so the restore waits for quiet. Only a reply that
// carried the text starts the window (PasteRequestTracker): the bookkeeping
// replies that precede it (TARGETS, TIMESTAMP) say nothing about when the
// text will be requested.
constexpr int kSettleMs = 50;

// Time the owner keeps serving after taking the selection before the paste
// keystroke may go out. Clipboard managers (and other selection watchers)
// inspect every new selection owner within milliseconds; those requests are
// not the paste and must not count as one, or a slow application would be
// cut off 50 ms after the manager sniffed. Requests served inside this
// window are never counted, and neither is anything their windows ask
// later (PasteRequestTracker).
//
// Measured cost (Xvfb, 2026-12-28, native / ThreadSanitizer): Own() takes
// 60.4-60.5 / 60.6-60.7 ms, of which this sleep is 60 ms - a fixed latency
// before the paste keystroke on every in-process X11 paste; the rest is
// about 0.5 / 0.7 ms of connection setup, atom interning and the server
// stamp. The cost is accepted deliberately: it is what keeps every
// selection watcher out of the paste count, and shortening the window
// would let a late watcher count as the paste.
constexpr int kWatcherGraceMs = 60;

// Requests remembered from one grace window are bounded, so a client that
// sniffs through a fresh window every time cannot grow the owner's memory
// without limit. Windows past the bound are not excluded afterwards.
constexpr std::size_t kMaxWatchedRequestors = 64;

// Which served SelectionRequests count as the paste (issue #63). The grace
// window alone cannot tell a clipboard manager from the pasting application:
// a manager that reads the text slowly asks again after kWatcherGraceMs,
// and would then count as a paste. But a manager inspects the new owner from
// its own window the moment it appears - inside the grace window - while the
// application being pasted into asks from a different one, and only once the
// paste keystroke has gone out (after the window). So every window served
// during the grace window is excluded for the lifetime of this ownership.
// And only a reply that carried the text counts: the requestor holds the
// text once it is served, whatever happens to the selection afterwards,
// while a bookkeeping reply (TARGETS, TIMESTAMP) only says the requestor is
// preparing to ask. Measured from a TARGETS reply, kSettleMs would be the
// only guard against a stall before the text request - the failure of
// issue #63 again for a slow application - so such a requestor is treated
// like one that never asked and keeps the dictation until the configured
// delay.
class PasteRequestTracker {
public:
    // Forgets everything; called when the selection is taken.
    void Reset() {
        watched_.clear();
        counted_ = 0;
        last_counted_ms_ = -1;
    }

    // Records one served request; true when it counts as the paste.
    //   requestor   the window that asked (an X11 resource id, opaque here)
    //   elapsed_ms  time since the selection was taken
    //   in_grace    the request arrived inside the watcher grace window
    //   is_data     the reply carried the dictation's text (UTF8_STRING,
    //               STRING, TEXT, text/plain*); false for the ICCCM
    //               bookkeeping replies TIMESTAMP and TARGETS
    // The grace-window exclusion applies to every request of a window,
    // bookkeeping included: a watcher asks for TARGETS first.
    bool Counts(std::uint64_t requestor, int elapsed_ms, bool in_grace, bool is_data) {
        if (in_grace) {
            if (watched_.size() < kMaxWatchedRequestors && !IsWatched(requestor)) {
                watched_.push_back(requestor);
            }
            return false;
        }
        if (IsWatched(requestor) || !is_data) {
            return false;
        }
        ++counted_;
        last_counted_ms_ = elapsed_ms;
        return true;
    }

    int counted() const { return counted_; }
    // Elapsed time of the most recent counted request; -1 when none counts.
    int last_counted_ms() const { return last_counted_ms_; }

private:
    bool IsWatched(std::uint64_t requestor) const {
        return std::find(watched_.begin(), watched_.end(), requestor) != watched_.end();
    }

    std::vector<std::uint64_t> watched_;
    int counted_ = 0;
    int last_counted_ms_ = -1;
};

// Earliest point after the paste keystroke at which a served request may
// trigger the restore. The grace window is short (kWatcherGraceMs), so a
// selection watcher that inspects the new owner later than that counts as a
// paste; without a floor the restore would then follow about kSettleMs after
// it - roughly 110 ms after the selection was taken, far earlier than the
// timer this owner replaces (clipboard_restore_delay_ms, 1500 ms by
// default), which is the failure of issue #63 again. The floor keeps the
// request-triggered restore well after anything that only reacts to the new
// owner; the configured delay remains the upper bound, also below the floor.
constexpr int kMinElapsedBeforePasteRestoreMs = 300;

// What the restore thread does with the previous clipboard text.
enum class RestoreDecision {
    Wait,     // keep the dictation on the clipboard and poll again
    Restore,  // put the previous text back
    // The owner lost the selection: it can neither observe the paste nor
    // vouch for what the clipboard holds. The restore then leaves the owner
    // and falls back to the timed readback-and-compare of the xclip path
    // (LinuxTextInjector::RestoreClipboardIfOurs), which keeps a copy made
    // elsewhere (FR-11). A SelectionClear alone cannot tell that copy from a
    // clipboard manager that fetched the dictation and set itself as owner.
    GiveUp,
};

// Restore decision for the in-process X11 clipboard path.
//
//   ownership_held        the owner still owns the CLIPBOARD selection
//   requests_served       SelectionRequests counted as the paste since the
//                         selection was taken (PasteRequestTracker: requests
//                         from the windows served during the grace window
//                         never count)
//   elapsed_ms            milliseconds since the paste keystroke
//   delay_ms              clipboard_restore_delay_ms (the configured upper
//                         bound on how long the dictation may stay)
//   user_copied_since     another client took the selection from the owner
//   ms_since_last_request quiet time since the most recent counted request,
//                         -1 when none was counted
//
// Policy: a copy made elsewhere always wins (FR-11); the dictation never
// stays on the clipboard past the configured delay; before that bound the
// previous text goes back once a request was counted, at the earliest after
// kMinElapsedBeforePasteRestoreMs, and the requestor has then been quiet for
// kSettleMs; with no request at all the restore happens at the delay, exactly
// like the timer it replaces (the application may have pasted through
// another clipboard, or the user never pasted).
inline RestoreDecision DecideRestore(bool ownership_held, int requests_served, int elapsed_ms,
                                     int delay_ms, bool user_copied_since,
                                     int ms_since_last_request) {
    // FR-11: a copy made elsewhere always wins over our restore.
    if (user_copied_since) {
        return RestoreDecision::GiveUp;
    }
    // Without the selection the owner can neither observe the paste nor
    // vouch for what the clipboard holds now.
    if (!ownership_held) {
        return RestoreDecision::GiveUp;
    }
    // Bound: the dictation never stays past the configured delay, whatever
    // the request pattern looks like.
    if (elapsed_ms >= delay_ms) {
        return RestoreDecision::Restore;
    }
    // Nothing has asked for the text yet: keep it available.
    if (requests_served <= 0) {
        return RestoreDecision::Wait;
    }
    // Floor (see kMinElapsedBeforePasteRestoreMs): a request-triggered
    // restore is never earlier than this, however quiet the requestor is.
    if (elapsed_ms < kMinElapsedBeforePasteRestoreMs) {
        return RestoreDecision::Wait;
    }
    // Served: restore once the requestor has been quiet for the settle
    // window (see kSettleMs). A caller that reports requests but no
    // timestamp gets the paste-relative time, which can only be longer.
    const int quiet_ms = ms_since_last_request < 0 ? elapsed_ms : ms_since_last_request;
    return quiet_ms >= kSettleMs ? RestoreDecision::Restore : RestoreDecision::Wait;
}

// How long the timed fallback (after RestoreDecision::GiveUp) still waits
// before it reads the clipboard back: until the configured delay has passed
// since the paste, never less. The owner cannot observe the paste any more,
// so the dictation stays available exactly as long as the xclip path keeps
// it; restoring earlier could cut off the slow application of issue #63.
inline int TimedFallbackWaitMs(int elapsed_ms, int delay_ms) {
    return elapsed_ms >= delay_ms ? 0 : delay_ms - elapsed_ms;
}

}  // namespace x11sel
}  // namespace lwf
