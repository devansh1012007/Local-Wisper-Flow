#include <doctest/doctest.h>

#include "os/X11SelectionPolicy.h"

// Issue #63: the pure decisions behind the in-process X11 CLIPBOARD owner.
// The owner itself (os/X11SelectionOwner.cpp) is Xlib glue and is not
// compiled into lwf_tests; these pins cover the target negotiation and the
// restore policy it hands the Xlib code.

using lwf::x11sel::RestoreDecision;
using lwf::x11sel::ShouldServeTarget;

namespace {

const std::vector<std::string>& offered() {
    static const std::vector<std::string> targets = lwf::x11sel::OfferedTargets();
    return targets;
}

}  // namespace

TEST_CASE("x11 selection owner advertises the icccm bookkeeping atoms and plain-text targets") {
    const std::vector<std::string> targets = lwf::x11sel::OfferedTargets();
    bool has_timestamp = false;
    bool has_targets = false;
    bool has_utf8 = false;
    bool has_string = false;
    bool has_text = false;
    bool has_text_plain = false;
    bool has_text_plain_utf8 = false;
    bool has_compound_text = false;
    for (const std::string& target : targets) {
        has_timestamp |= target == "TIMESTAMP";
        has_targets |= target == "TARGETS";
        has_utf8 |= target == "UTF8_STRING";
        has_string |= target == "STRING";
        has_text |= target == "TEXT";
        has_text_plain |= target == "text/plain";
        has_text_plain_utf8 |= target == "text/plain;charset=utf-8";
        has_compound_text |= target == "COMPOUND_TEXT";
    }
    CHECK(has_timestamp);
    CHECK(has_targets);
    CHECK(has_utf8);
    CHECK(has_string);
    CHECK(has_text);
    CHECK(has_text_plain);
    CHECK(has_text_plain_utf8);
    CHECK_FALSE(has_compound_text);
}

TEST_CASE("x11 selection owner serves every plain-text target it offers") {
    CHECK(ShouldServeTarget("UTF8_STRING", offered()));
    CHECK(ShouldServeTarget("STRING", offered()));
    CHECK(ShouldServeTarget("TEXT", offered()));
    CHECK(ShouldServeTarget("text/plain", offered()));
    CHECK(ShouldServeTarget("text/plain;charset=utf-8", offered()));
    CHECK(ShouldServeTarget("TARGETS", offered()));
    CHECK(ShouldServeTarget("TIMESTAMP", offered()));
    // The charset parameter is case-insensitive: the same data, another
    // spelling of the atom must still be served.
    CHECK(ShouldServeTarget("text/plain;charset=UTF-8", offered()));
}

TEST_CASE("x11 selection owner refuses targets it does not offer") {
    CHECK_FALSE(ShouldServeTarget("COMPOUND_TEXT", offered()));
    CHECK_FALSE(ShouldServeTarget("image/png", offered()));
    CHECK_FALSE(ShouldServeTarget("text/html", offered()));
    CHECK_FALSE(ShouldServeTarget("text/uri-list", offered()));
    CHECK_FALSE(ShouldServeTarget("SAVE_TARGETS", offered()));
    CHECK_FALSE(ShouldServeTarget("MULTIPLE", offered()));
    CHECK_FALSE(ShouldServeTarget("UTF8_STRING2", offered()));
    CHECK_FALSE(ShouldServeTarget("", offered()));
    CHECK_FALSE(ShouldServeTarget("UTF8_STRING", std::vector<std::string>{}));
}

TEST_CASE("x11 selection owner keeps utf-8 bytes for utf-8 targets and latin-1 for string targets") {
    // "héllo €" as UTF-8: e-acute is C3 A9, the euro sign is E2 82 AC.
    const std::string utf8 = "h\xc3\xa9llo \xe2\x82\xac";
    CHECK(lwf::x11sel::EncodeSelectionText("UTF8_STRING", utf8) == utf8);
    CHECK(lwf::x11sel::EncodeSelectionText("text/plain;charset=utf-8", utf8) == utf8);
    CHECK(lwf::x11sel::EncodeSelectionText("text/plain", utf8) == utf8);
    // STRING / TEXT are Latin-1: the e-acute fits (E9), the euro sign does
    // not and degrades to '?' rather than to invalid Latin-1.
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", utf8) == "h\xe9llo ?");
    CHECK(lwf::x11sel::EncodeSelectionText("TEXT", utf8) == "h\xe9llo ?");
    // Pure ASCII is identical in every encoding, and an empty dictation
    // stays empty.
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "abc 123") == "abc 123");
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "").empty());
    // The highest Latin-1 code point (ÿ, C3 BF) survives as FF; U+0100 (C4 80)
    // is the first code point that does not fit.
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "\xc3\xbf") == "\xff");
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "\xc4\x80") == "?");
}

TEST_CASE("x11 selection owner degrades malformed utf-8 to question marks instead of garbage") {
    // A lone continuation byte, a stray lead byte and a truncated sequence
    // each become one '?'; decoding resynchronises on the next valid byte.
    // (The literals are split: 'b' is a hex digit and would extend the escape.)
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "a\x80" "b") == "a?b");
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "a\xff" "b") == "a?b");
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "ab\xc3") == "ab?");
    // A 4-byte sequence (U+1F600, F0 9F 98 80) is one code point, so one '?'.
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "\xf0\x9f\x98\x80!") == "?!");
    // A lead byte followed by a non-continuation byte: the lead is replaced
    // and the following valid character is still decoded.
    CHECK(lwf::x11sel::EncodeSelectionText("STRING", "\xc3\xa9\xc3z") == "\xe9?z");
}

TEST_CASE("x11 selection owner answers string and text as the xa_string property type") {
    // ICCCM 2.6.2: TEXT is a polymorphic target and is never the type of the
    // property written in reply. Both Latin-1 targets carry the bytes of a
    // STRING property, so the property type is STRING (XA_STRING) for both
    // - the same set of targets EncodeSelectionText encodes as Latin-1.
    CHECK(lwf::x11sel::IsLatin1Target("STRING"));
    CHECK(lwf::x11sel::IsLatin1Target("TEXT"));
    CHECK_FALSE(lwf::x11sel::IsLatin1Target("UTF8_STRING"));
    CHECK_FALSE(lwf::x11sel::IsLatin1Target("text/plain"));
    CHECK_FALSE(lwf::x11sel::IsLatin1Target("text/plain;charset=utf-8"));
    CHECK_FALSE(lwf::x11sel::IsLatin1Target("TARGETS"));
    CHECK_FALSE(lwf::x11sel::IsLatin1Target("TIMESTAMP"));
    CHECK_FALSE(lwf::x11sel::IsLatin1Target(""));
    // Every target gets Latin-1 bytes exactly when it answers as STRING.
    const std::string utf8 = "h\xc3\xa9llo \xe2\x82\xac";
    for (const std::string& target : offered()) {
        const std::string encoded = lwf::x11sel::EncodeSelectionText(target, utf8);
        const bool latin1 = encoded != utf8;
        CHECK(latin1 == lwf::x11sel::IsLatin1Target(target));
    }
}

TEST_CASE("x11 selection owner refuses requests stamped before it took the selection") {
    using lwf::x11sel::RequestTimeWithinOwnership;
    // ICCCM 2.2: the owner serves only requests whose timestamp lies within
    // its period of ownership. The ownership started at 5000 (server ms).
    CHECK(RequestTimeWithinOwnership(5000, 5000));    // the very moment of ownership
    CHECK(RequestTimeWithinOwnership(5001, 5000));
    CHECK(RequestTimeWithinOwnership(99999, 5000));
    // A request stamped before the ownership began is obsolete: it asked
    // the previous owner and must not be answered with this dictation.
    CHECK_FALSE(RequestTimeWithinOwnership(4999, 5000));
    CHECK_FALSE(RequestTimeWithinOwnership(2500, 5000));
    CHECK_FALSE(RequestTimeWithinOwnership(1, 5000));
    // CurrentTime: the requestor let the server stamp the request, so the
    // owner has nothing to compare against and serves it (xclip and most
    // toolkits convert with CurrentTime). CurrentTime is the value 0, which
    // the protocol cannot tell apart from a server time of exactly zero.
    CHECK(RequestTimeWithinOwnership(lwf::x11sel::kCurrentTime, 5000));
    CHECK(RequestTimeWithinOwnership(lwf::x11sel::kCurrentTime, 0));
    // The server time is a 32-bit millisecond counter that wraps about every
    // 49.7 days; the comparison is on the signed difference, so an ownership
    // that straddles the wrap still serves the requests made after it.
    CHECK(RequestTimeWithinOwnership(10, 0xFFFFFF00u));
    CHECK(RequestTimeWithinOwnership(0xFFFFFF10u, 0xFFFFFF00u));
    CHECK_FALSE(RequestTimeWithinOwnership(0xFFFFFEF0u, 0xFFFFFF00u));
    CHECK_FALSE(RequestTimeWithinOwnership(0xFFFFFF00u, 10));
}

TEST_CASE("x11 clipboard restore waits for the configured delay when nothing requested the selection") {
    // No request before the delay: the dictation stays available and the
    // decision is to keep waiting...
    CHECK(lwf::x11sel::DecideRestore(true, 0, 0, 1500, false, -1) == RestoreDecision::Wait);
    CHECK(lwf::x11sel::DecideRestore(true, 0, 1499, 1500, false, -1) == RestoreDecision::Wait);
    // ... and the restore happens at the delay, exactly where the timer it
    // replaces fired (the application may have pasted through another
    // clipboard, or the user never pasted).
    CHECK(lwf::x11sel::DecideRestore(true, 0, 1500, 1500, false, -1) == RestoreDecision::Restore);
    CHECK(lwf::x11sel::DecideRestore(true, 0, 4000, 1500, false, -1) == RestoreDecision::Restore);
    // The bound follows the configured value, not a constant.
    CHECK(lwf::x11sel::DecideRestore(true, 0, 249, 250, false, -1) == RestoreDecision::Wait);
    CHECK(lwf::x11sel::DecideRestore(true, 0, 250, 250, false, -1) == RestoreDecision::Restore);
}

TEST_CASE("x11 clipboard restore follows the observed paste request well before the delay") {
    // A request was served 120 ms into a 1500 ms window: no restore while
    // the requestor is still inside the settle window (it may be between its
    // TARGETS and its text request)...
    CHECK(lwf::x11sel::DecideRestore(true, 1, 120, 1500, false, 0) == RestoreDecision::Wait);
    CHECK(lwf::x11sel::DecideRestore(true, 1, 160, 1500, false, 49) == RestoreDecision::Wait);
    // ... then the restore goes ahead once it has been quiet for kSettleMs,
    // long before the configured delay would have fired.
    CHECK(lwf::x11sel::DecideRestore(true, 1, 170, 1500, false, 50) == RestoreDecision::Restore);
    CHECK(lwf::x11sel::DecideRestore(true, 1, 400, 1500, false, 300) == RestoreDecision::Restore);
    // Several requests (TARGETS, then the text) behave like one: the quiet
    // time is measured from the most recent one.
    CHECK(lwf::x11sel::DecideRestore(true, 2, 200, 1500, false, 10) == RestoreDecision::Wait);
    CHECK(lwf::x11sel::DecideRestore(true, 2, 260, 1500, false, 60) == RestoreDecision::Restore);
    // A request served late in the window still restores only after the
    // settle window - a slow application must not be cut off between its
    // two requests just because the delay is about to expire.
    CHECK(lwf::x11sel::DecideRestore(true, 1, 1490, 1500, false, 5) == RestoreDecision::Wait);
}

TEST_CASE("x11 clipboard restore keeps a copy made elsewhere instead of restoring") {
    // Ownership lost: another client owns the clipboard now, so the owner
    // can neither see the paste nor vouch for the content. Nothing is
    // restored, regardless of what was served or how much time went by.
    CHECK(lwf::x11sel::DecideRestore(false, 0, 10, 1500, false, -1) == RestoreDecision::GiveUp);
    CHECK(lwf::x11sel::DecideRestore(false, 1, 100, 1500, false, 50) == RestoreDecision::GiveUp);
    CHECK(lwf::x11sel::DecideRestore(false, 0, 5000, 1500, false, -1) == RestoreDecision::GiveUp);
    // A user copy is honoured even if the ownership flag still reads as
    // held: FR-11 - the user's copy wins over our restore, always.
    CHECK(lwf::x11sel::DecideRestore(true, 0, 100, 1500, true, -1) == RestoreDecision::GiveUp);
    CHECK(lwf::x11sel::DecideRestore(true, 3, 100, 1500, true, 500) == RestoreDecision::GiveUp);
    CHECK(lwf::x11sel::DecideRestore(true, 0, 5000, 1500, true, -1) == RestoreDecision::GiveUp);
}

TEST_CASE("x11 clipboard restore never keeps the dictation past the configured delay") {
    // Requests keep trickling in (a watcher polling the selection): the
    // quiet window never opens, but the dictation still does not stay on
    // the clipboard longer than the user configured.
    CHECK(lwf::x11sel::DecideRestore(true, 5, 1499, 1500, false, 3) == RestoreDecision::Wait);
    CHECK(lwf::x11sel::DecideRestore(true, 5, 1500, 1500, false, 3) == RestoreDecision::Restore);
}

TEST_CASE("x11 selection owner bounds the text it serves in-process") {
    // The owner does not speak INCR; a dictation above the cap goes through
    // xclip instead. The cap is large enough for any transcript.
    CHECK(lwf::x11sel::kMaxServedBytes >= 256u * 1024u);
    CHECK(lwf::x11sel::kSettleMs > 0);
    CHECK(lwf::x11sel::kWatcherGraceMs > 0);
}
