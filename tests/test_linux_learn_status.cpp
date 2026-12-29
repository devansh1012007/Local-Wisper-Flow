#include <doctest/doctest.h>
#include "test_env.h"

#include "os/LinuxLearnStatus.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using lwf::linuxplatform::LearnOutcome;
using lwf::linuxplatform::LearnSession;
using lwf::linuxplatform::LearnStatus;

std::string StatusPath(const char* tag) {
    return lwf_test::TempPath("lwf-test-learn-status-") + tag;
}

// stat(2) permission bits of a path (masked to the rwx classes), as in
// tests/test_datadir_permissions.cpp.
std::uint32_t ModeOf(const std::string& path) {
    struct stat st {};
    const int rc = ::stat(path.c_str(), &st);
    REQUIRE_MESSAGE(rc == 0, ("stat failed: " + path).c_str());
    return static_cast<std::uint32_t>(st.st_mode & 0777);
}

std::vector<std::string> Siblings(const std::string& path) {
    std::vector<std::string> found;
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    const std::string stem = std::filesystem::path(path).filename().string() + ".tmp.";
    for (const auto& entry : std::filesystem::directory_iterator(parent)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(stem, 0) == 0) {
            found.push_back(entry.path().string());
        }
    }
    return found;
}

struct Scratch {
    std::string path;
    explicit Scratch(const char* tag) : path(StatusPath(tag)) { Remove(); }
    ~Scratch() { Remove(); }
    void Remove() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        for (const std::string& tmp : Siblings(path)) {
            std::filesystem::remove(tmp, ec);
        }
    }
};

}  // namespace

TEST_CASE("learn status lines round-trip through format and parse (#81)") {
    const std::int64_t stamp = 123'456;
    const LearnStatus cases[] = {
        {stamp, LearnOutcome::Captured, "Ctrl+K"},
        {stamp, LearnOutcome::Captured, "Ctrl"},
        {stamp, LearnOutcome::Captured, "0x1f+F5"},
        {stamp, LearnOutcome::Cancelled, ""},
        {stamp, LearnOutcome::TimedOut, ""},
        {stamp, LearnOutcome::Ended, ""},
        {stamp, LearnOutcome::Ignored, "built without X11"},
        {stamp, LearnOutcome::Ignored, "the X11 hotkey worker is not running"},
    };
    for (const LearnStatus& status : cases) {
        const std::optional<std::string> line =
            lwf::linuxplatform::FormatLearnStatus(status);
        REQUIRE(line.has_value());
        // The wire text: the stamp, the outcome's exact lower-case token,
        // and the detail only where the outcome has one.
        CHECK(*line == std::to_string(stamp) + " " +
                           lwf::linuxplatform::LearnOutcomeName(status.outcome) +
                           (status.detail.empty() ? std::string() : " " + status.detail));
        const std::optional<LearnStatus> back = lwf::linuxplatform::ParseLearnStatus(*line);
        REQUIRE(back.has_value());
        CHECK(back->requested_at_ms == status.requested_at_ms);
        CHECK(back->outcome == status.outcome);
        CHECK(back->detail == status.detail);
    }
    // Every outcome token is the exact one the parser accepts, and nothing
    // else is an outcome (case, padding, a trailing token).
    CHECK(lwf::linuxplatform::ParseLearnOutcome("captured") == LearnOutcome::Captured);
    CHECK(lwf::linuxplatform::ParseLearnOutcome("ended") == LearnOutcome::Ended);
    CHECK_FALSE(lwf::linuxplatform::ParseLearnOutcome("Captured").has_value());
    CHECK_FALSE(lwf::linuxplatform::ParseLearnOutcome(" captured").has_value());
    CHECK_FALSE(lwf::linuxplatform::ParseLearnOutcome("none").has_value());
    CHECK_FALSE(lwf::linuxplatform::ParseLearnOutcome("").has_value());
}

TEST_CASE("learn status refuses lines and statuses it cannot represent faithfully (#81)") {
    using lwf::linuxplatform::FormatLearnStatus;
    using lwf::linuxplatform::ParseLearnStatus;

    // A status whose detail would change meaning on the wire is not
    // formatted at all, rather than written and misread.
    const LearnStatus bad[] = {
        {1, LearnOutcome::Captured, ""},                 // no label
        {1, LearnOutcome::Ignored, ""},                  // no reason
        {1, LearnOutcome::Ended, "x"},                   // must not carry a detail
        {1, LearnOutcome::Cancelled, "x"},               // must not carry a detail
        {1, LearnOutcome::TimedOut, "x"},                // must not carry a detail
        {1, LearnOutcome::Captured, " Ctrl+K"},          // leading space
        {1, LearnOutcome::Captured, "Ctrl+K "},          // trailing space
        {1, LearnOutcome::Captured, "Ctrl\nK"},          // would end the line early
        {1, LearnOutcome::Ignored, "reason\ttab"},       // control character
        {1, LearnOutcome::Captured, "Ctrl+K\r"},         // CR is a control character
        {1, LearnOutcome::Ignored, "\x7f"},              // DEL
        {-1, LearnOutcome::Ended, ""},                   // the clock never is
    };
    for (const LearnStatus& status : bad) {
        CHECK_FALSE(FormatLearnStatus(status).has_value());
    }
    // A label with inner spaces and UTF-8 is representable: the detail is
    // "the rest of the line".
    REQUIRE(FormatLearnStatus({7, LearnOutcome::Captured, "Ctrl+K alt"}).has_value());
    REQUIRE(FormatLearnStatus({7, LearnOutcome::Ignored, "r\xe3\x83\xa9"}).has_value());

    const char* bad_lines[] = {
        "",
        "1",
        "1 ",
        " 1 ended",
        "1 ended ",
        "x ended",
        "1x ended",
        "+1 ended",
        "-1 ended",
        "1 endedx",
        "1 ENDED",
        "1 captured",
        "1 ignored",
        "1 ended x",
        "1 captured  Ctrl+K",
        "1 captured Ctrl+K ",
        "1 captured Ctrl\nK",
        "99999999999999999999 ended",  // does not fit the stamp
    };
    for (const char* line : bad_lines) {
        CHECK_FALSE(ParseLearnStatus(line).has_value());
    }
    // Leading zeros parse (the formatter never writes them) and the detail
    // keeps every inner space.
    const auto padded = ParseLearnStatus("007 ignored built without X11 ");
    REQUIRE_FALSE(padded.has_value());
    const auto spaced = ParseLearnStatus("007 ignored built without X11");
    REQUIRE(spaced.has_value());
    CHECK(spaced->requested_at_ms == 7);
    CHECK(spaced->detail == "built without X11");
}

TEST_CASE("learn status is written private and atomically, and read back (#81)") {
    Scratch scratch("write");
    const std::string path = scratch.path;
    using lwf::linuxplatform::ReadLearnStatus;
    using lwf::linuxplatform::WriteLearnStatus;

    // Absent, empty and garbage files read as "no status" - the shape an
    // older daemon leaves behind for good.
    CHECK_FALSE(ReadLearnStatus(path).has_value());
    {
        std::ofstream empty(path);
        REQUIRE(empty.good());
    }
    CHECK_FALSE(ReadLearnStatus(path).has_value());
    {
        std::ofstream garbage(path);
        garbage << "hotkey learned: Ctrl+K\n";
    }
    CHECK_FALSE(ReadLearnStatus(path).has_value());

    REQUIRE(WriteLearnStatus(path, {10, LearnOutcome::Ended, ""}));
    CHECK(ModeOf(path) == 0600);
    CHECK(Siblings(path).empty());  // no tmp file left behind
    const auto first = ReadLearnStatus(path);
    REQUIRE(first.has_value());
    CHECK(first->requested_at_ms == 10);
    CHECK(first->outcome == LearnOutcome::Ended);
    CHECK(first->detail.empty());

    // The file holds exactly one line ending in one newline.
    {
        std::ifstream file(path);
        const std::string text((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
        CHECK(text == "10 ended\n");
    }

    // A second write replaces the line wholesale and keeps the mode, even
    // when the previous file was wider than 0600 (the rename brings a new
    // inode, it does not edit the old one).
    REQUIRE(::chmod(path.c_str(), 0644) == 0);
    REQUIRE(ModeOf(path) == 0644);
    REQUIRE(WriteLearnStatus(path, {20, LearnOutcome::Captured, "Ctrl+K"}));
    CHECK(ModeOf(path) == 0600);
    CHECK(Siblings(path).empty());
    const auto second = ReadLearnStatus(path);
    REQUIRE(second.has_value());
    CHECK(second->requested_at_ms == 20);
    CHECK(second->outcome == LearnOutcome::Captured);
    CHECK(second->detail == "Ctrl+K");

    // A status that cannot be represented is not written: the previous
    // line stays and nothing is left behind.
    CHECK_FALSE(WriteLearnStatus(path, {30, LearnOutcome::Captured, ""}));
    CHECK_FALSE(WriteLearnStatus(path, {30, LearnOutcome::Captured, "a\nb"}));
    const auto unchanged = ReadLearnStatus(path);
    REQUIRE(unchanged.has_value());
    CHECK(unchanged->requested_at_ms == 20);
    CHECK(Siblings(path).empty());

    // A path whose directory does not exist fails cleanly.
    CHECK_FALSE(WriteLearnStatus("/nonexistent-dir-for-lwf-tests/learn.status",
                                 {40, LearnOutcome::Ended, ""}));
}

TEST_CASE("a learn session publishes the chord first and otherwise ends after the budget (#81)") {
    // LinuxHotkeyListener.h's budget is a global-namespace constant; the
    // settle margin is the helper's own.
    using lwf::linuxplatform::kLearnSettleMs;
    constexpr std::int64_t budget_ms = kLearnModeTimeoutMs;
    REQUIRE(budget_ms > 0);

    LearnSession session;
    CHECK_FALSE(session.pending());
    CHECK_FALSE(session.Poll(1'000, false, true).has_value());

    // A chord taken with no session in flight is still published, stamped
    // with this pass so a TUI that has been waiting accepts it.
    LearnSession orphan;
    const auto loose = orphan.Poll(5'000, true, false);
    REQUIRE(loose.has_value());
    CHECK(loose->requested_at_ms == 5'000);
    CHECK(loose->outcome == LearnOutcome::Captured);
    CHECK(loose->detail.empty());
    CHECK_FALSE(orphan.pending());

    LearnSession live;
    live.NoteRequested(1'000, "hotkey_ptt");
    CHECK(live.pending());
    CHECK(live.requested_at_ms() == 1'000);

    // Inside the budget + settle: nothing to publish, however many passes.
    const std::int64_t ends_at = 1'000 + budget_ms + kLearnSettleMs;
    const std::int64_t inside[]{1'000, 1'050, 1'000 + budget_ms, ends_at - 1};
    for (const std::int64_t now : inside) {
        CHECK_FALSE(live.Poll(now, false, true).has_value());
        CHECK(live.pending());
    }

    // The chord wins over the deadline, even past it.
    const auto captured = live.Poll(ends_at + 10'000, true, false);
    REQUIRE(captured.has_value());
    CHECK(captured->outcome == LearnOutcome::Captured);
    CHECK(captured->requested_at_ms == 1'000);  // stamped by the request, not the take
    CHECK(captured->detail.empty());            // the caller adds the label
    CHECK_FALSE(live.pending());
    CHECK_FALSE(live.Poll(ends_at + 10'001, false, true).has_value());  // ended once, published once

    // A session nobody captures ends exactly at the budget + settle and is
    // published once, stamped by its request.
    LearnSession abandoned;
    abandoned.NoteRequested(2'000, "hotkey_ptt");
    CHECK_FALSE(abandoned.Poll(1'999 + budget_ms + kLearnSettleMs, false, true).has_value());
    const auto ended = abandoned.Poll(2'000 + budget_ms + kLearnSettleMs, false, true);
    REQUIRE(ended.has_value());
    CHECK(ended->outcome == LearnOutcome::Ended);
    CHECK(ended->requested_at_ms == 2'000);
    CHECK(ended->detail.empty());
    CHECK_FALSE(abandoned.pending());
    CHECK_FALSE(abandoned.Poll(9'999'999, false, true).has_value());

    // A second request supersedes a pending one: the deadline restarts.
    LearnSession renewed;
    renewed.NoteRequested(3'000, "hotkey_ptt");
    renewed.NoteRequested(4'000, "hotkey_ptt");
    CHECK(renewed.requested_at_ms() == 4'000);
    CHECK_FALSE(renewed.Poll(3'000 + budget_ms + kLearnSettleMs, false, true).has_value());
    CHECK(renewed.pending());
    CHECK(renewed.Poll(4'000 + budget_ms + kLearnSettleMs, false, true).has_value());

    // The settle margin is what the header says it is for: a bounded
    // grace after the listener's own budget.
    CHECK(kLearnSettleMs > 0);
    CHECK(kLearnSettleMs < budget_ms);
}

TEST_CASE("the learn status clock is the monotonic clock both processes read (#81)") {
    const std::int64_t first = lwf::linuxplatform::SteadyNowMs();
    struct timespec tp {};
    REQUIRE(::clock_gettime(CLOCK_MONOTONIC, &tp) == 0);
    const std::int64_t reference =
        static_cast<std::int64_t>(tp.tv_sec) * 1000 + tp.tv_nsec / 1'000'000;
    const std::int64_t second = lwf::linuxplatform::SteadyNowMs();
    CHECK(first > 0);
    // Within a few milliseconds of clock_gettime(CLOCK_MONOTONIC) read
    // beside it, and never going backwards.
    CHECK(first <= second);
    CHECK(second - reference >= 0);
    CHECK(second - reference < 1'000);
    CHECK(reference - first < 1'000);
}

TEST_CASE("the learn status path sits in the data dir (#81)") {
    CHECK(lwf::linuxplatform::LearnStatusPath("/home/u/.local/share/lwf") ==
          "/home/u/.local/share/lwf/learn.status");
    CHECK(lwf::linuxplatform::LearnStatusPath("") == "/learn.status");
}

TEST_CASE("the daemon's start removes a stale status file (#81)") {
    Scratch scratch("remove");
    const std::string path = scratch.path;
    using lwf::linuxplatform::RemoveLearnStatus;
    CHECK(RemoveLearnStatus(path));  // absent: nothing left
    REQUIRE(lwf::linuxplatform::WriteLearnStatus(
        path, {999'999'999'999, LearnOutcome::Captured, "F5"}));
    CHECK(RemoveLearnStatus(path));
    CHECK_FALSE(lwf::linuxplatform::ReadLearnStatus(path).has_value());
    CHECK_FALSE(std::filesystem::exists(path));
    // A path that cannot be removed (a non-empty directory) is reported.
    std::filesystem::create_directories(path);
    { std::ofstream inside(path + "/x"); inside << "y"; }
    CHECK_FALSE(RemoveLearnStatus(path));
}

TEST_CASE("a status line counts only inside the capture's stamp window (#81)") {
    using lwf::linuxplatform::IsLearnStatusForCapture;
    const auto line = [](std::int64_t stamp) {
        return LearnStatus{stamp, LearnOutcome::Ended, ""};
    };
    CHECK(IsLearnStatusForCapture(line(1'000), 1'000, 11'000));   // stamped at the send
    CHECK(IsLearnStatusForCapture(line(1'050), 1'000, 11'000));   // processing latency
    CHECK(IsLearnStatusForCapture(line(12'000), 1'000, 11'000));  // the window's last ms
    CHECK_FALSE(IsLearnStatusForCapture(line(999), 1'000, 11'000));  // an earlier capture
    CHECK_FALSE(IsLearnStatusForCapture(line(12'001), 1'000, 11'000));
    // A line from before a reboot carries the previous boot's uptime.
    CHECK_FALSE(IsLearnStatusForCapture(line(3'600'000), 60'000, 11'000));
}

TEST_CASE("a learn request is refused for a missing listener or a dead worker (#81)") {
    using lwf::linuxplatform::LearnRequestRefusal;
    CHECK(LearnRequestRefusal(false, true) ==
          std::optional<std::string>("the X11 hotkey backend is not active (evdev session or "
                                     "Wayland)"));
    CHECK(LearnRequestRefusal(true, false) ==
          std::optional<std::string>("the X11 hotkey worker is not running"));
    CHECK_FALSE(LearnRequestRefusal(true, true).has_value());
}

TEST_CASE("a learn session ends on the first pass after the listener is no longer busy (#81)") {
    using lwf::linuxplatform::kLearnSettleMs;
    LearnSession escaped;
    escaped.NoteRequested(1'000, "hotkey_ptt");
    CHECK_FALSE(escaped.Poll(1'050, false, true).has_value());  // the session is active
    CHECK_FALSE(escaped.Poll(5'000, false, true).has_value());
    // Escape handled by the listener at ~1.2 s: ended on this pass, stamped
    // by the request - not 10 s later at the budget's deadline.
    const auto ended = escaped.Poll(1'250, false, false);
    REQUIRE(ended.has_value());
    CHECK(ended->outcome == LearnOutcome::Ended);
    CHECK(ended->requested_at_ms == 1'000);
    CHECK_FALSE(escaped.pending());
    CHECK_FALSE(escaped.Poll(1'300, false, false).has_value());
    // Fallback: a listener that never reports ends at the deadline.
    LearnSession hung;
    hung.NoteRequested(1'000, "hotkey_ptt");
    const std::int64_t deadline = 1'000 + kLearnModeTimeoutMs + kLearnSettleMs;
    CHECK_FALSE(hung.Poll(deadline - 1, false, true).has_value());
    const auto at_deadline = hung.Poll(deadline, false, true);
    REQUIRE(at_deadline.has_value());
    CHECK(at_deadline->outcome == LearnOutcome::Ended);
    // The session is finished: a later pass has nothing to report (reading
    // the empty result would be undefined behaviour).
    CHECK_FALSE(hung.Poll(deadline, false, true).has_value());
    // The chord wins whatever the listener says.
    LearnSession captured;
    captured.NoteRequested(1'000, "hotkey_ptt");
    const auto chord = captured.Poll(1'100, true, false);
    REQUIRE(chord.has_value());
    CHECK(chord->outcome == LearnOutcome::Captured);
}

// Issue #85: a captured chord that shadows another binding is published as
// `conflict` - not saved, not applied - with the chord's label, in the same
// line shape as `captured`; and a learn session remembers which chord key
// it captures for.
TEST_CASE("a conflicting chord is published as conflict with its label (#85)") {
    const LearnStatus status{7'000, LearnOutcome::Conflict, "Ctrl+K"};
    const std::optional<std::string> line = lwf::linuxplatform::FormatLearnStatus(status);
    REQUIRE(line.has_value());
    CHECK(*line == "7000 conflict Ctrl+K");
    const std::optional<LearnStatus> parsed = lwf::linuxplatform::ParseLearnStatus(*line);
    REQUIRE(parsed.has_value());
    CHECK(parsed->outcome == LearnOutcome::Conflict);
    CHECK(parsed->detail == "Ctrl+K");
    CHECK(parsed->requested_at_ms == 7'000);
    // Like captured, conflict needs a detail and refuses padding.
    CHECK_FALSE(lwf::linuxplatform::FormatLearnStatus({7'000, LearnOutcome::Conflict, ""})
                    .has_value());
    CHECK_FALSE(lwf::linuxplatform::ParseLearnStatus("7000 conflict").has_value());
    CHECK_FALSE(lwf::linuxplatform::ParseLearnStatus("7000 conflict Ctrl+K ").has_value());
    CHECK(lwf::linuxplatform::ParseLearnOutcome("conflict") == LearnOutcome::Conflict);
}

TEST_CASE("a learn session records the chord key it captures for and retargets on a new request (#85)") {
    LearnSession session;
    CHECK(session.target_key().empty());
    session.NoteRequested(1'000, "hotkey_cancel");
    CHECK(session.pending());
    CHECK(session.target_key() == "hotkey_cancel");
    session.NoteRequested(2'000, "hotkey_handsfree");
    CHECK(session.target_key() == "hotkey_handsfree");
    CHECK(session.requested_at_ms() == 2'000);
    const std::optional<LearnStatus> ended = session.Poll(2'050, false, false);
    REQUIRE(ended.has_value());
    CHECK(ended->outcome == LearnOutcome::Ended);
    CHECK_FALSE(session.pending());
}
