// Library CLI tests (issue #86): dictionary | snippet | history commands.
// The three stores' own semantics are pinned by their own test files; these
// cases pin the CLI layer: argument handling, output lines, exit codes,
// and the write formats staying loadable by the DAEMON-side readers
// (PersonalDictionary for the v2 dictionary.json, SnippetStore for the
// array snippets.json - the lockstep contract W02-6).

#include "cli/LibraryCommand.h"
#include "core/HistoryStore.h"
#include "core/PersonalDictionary.h"
#include "core/SnippetStore.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <string>

namespace {

// W09-3: pid-scoped temp dir (the TempModels/TempHome convention).
class TempDataDir {
public:
    TempDataDir() {
        dir_ = (std::filesystem::temp_directory_path() /
                ("lwf_library_" + lwf_test::PidToken() + "_" +
                 std::to_string(++counter_)))
                   .string();
        std::filesystem::create_directories(dir_);
    }
    ~TempDataDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    const std::string& dir() const { return dir_; }
    std::string DictionaryPath() const { return dir_ + "/dictionary.json"; }
    std::string SnippetsPath() const { return dir_ + "/snippets.json"; }
    std::string HistoryPath() const { return dir_ + "/history.jsonl"; }

private:
    static int counter_;
    std::string dir_;
};
int TempDataDir::counter_ = 0;

std::string TrimmedFileBody(const std::string& path) {
    std::ifstream in(path);
    std::string body((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    return body;
}

}  // namespace

using lwf::cli::library::Dictionary;
using lwf::cli::library::History;
using lwf::cli::library::Snippets;

TEST_CASE("dictionary CLI: add/list/remove/clear with daemon-readable output") {
    TempDataDir tmp;

    // A fresh dir: DictionaryStore seeds its default (btw -> by the way),
    // and list shows it.
    const auto seeded = Dictionary(tmp.DictionaryPath(), "list", {});
    REQUIRE(seeded.exit_code == 0);
    REQUIRE(seeded.lines.size() == 1);
    CHECK(seeded.lines[0] == "btw -> by the way");

    // add a bare word, then a correction.
    const auto word = Dictionary(tmp.DictionaryPath(), "add", {"netlify"});
    REQUIRE(word.exit_code == 0);
    CHECK(word.lines[0] == "added word: netlify");
    CHECK(word.lines[1] ==
          "applies on the next daemon start or SIGHUP reload");
    const auto correction = Dictionary(tmp.DictionaryPath(), "add", {"teh", "the"});
    REQUIRE(correction.exit_code == 0);
    CHECK(correction.lines[0] == "added correction: teh -> the");

    // Duplicates are refused by the store's own rule.
    const auto duplicate = Dictionary(tmp.DictionaryPath(), "add", {"teh", "again"});
    CHECK(duplicate.exit_code == 1);

    // list: all three entries (Entries() sorts most-recently-updated
    // first - the GUI's display order; ties in the same second fall to id
    // desc - so assert the SET of lines, not the order).
    const auto all = Dictionary(tmp.DictionaryPath(), "list", {});
    REQUIRE(all.exit_code == 0);
    REQUIRE(all.lines.size() == 3);
    const std::set<std::string> shown(all.lines.begin(), all.lines.end());
    CHECK(shown == std::set<std::string>{"btw -> by the way", "netlify", "teh -> the"});

    // The query filter narrows the list.
    const auto filtered = Dictionary(tmp.DictionaryPath(), "list", {"net"});
    REQUIRE(filtered.exit_code == 0);
    REQUIRE(filtered.lines.size() == 1);
    CHECK(filtered.lines[0] == "netlify");

    // The file the CLI wrote parses with the DAEMON's live reader (the
    // W02-6 lockstep: v2 shape, words and replacements split correctly).
    PersonalDictionary live;
    CHECK(live.Load(tmp.DictionaryPath()));
    CHECK(live.Loaded());
    CHECK(live.Words().size() == 1);                 // netlify
    CHECK(live.Replacements().size() == 2);           // btw + teh
    CHECK(live.Replacements()[0].first != live.Replacements()[1].first);

    // remove by phrase, then remove-missing is exit 1.
    const auto removed = Dictionary(tmp.DictionaryPath(), "remove", {"teh"});
    REQUIRE(removed.exit_code == 0);
    CHECK(removed.lines[0] == "removed: teh");
    const auto missing = Dictionary(tmp.DictionaryPath(), "remove", {"nope"});
    CHECK(missing.exit_code == 1);
    CHECK(missing.lines[0].find("not in the dictionary: nope") == 0);

    // clear empties the file (and the daemon reader sees zero entries).
    const auto cleared = Dictionary(tmp.DictionaryPath(), "clear", {});
    REQUIRE(cleared.exit_code == 0);
    CHECK(cleared.lines[0] == "cleared the dictionary");
    const auto after = Dictionary(tmp.DictionaryPath(), "list", {});
    REQUIRE(after.exit_code == 0);
    CHECK(after.lines[0].find("no entries") == 0);
    PersonalDictionary live_after;
    CHECK(live_after.Load(tmp.DictionaryPath()));
    CHECK(live_after.Words().empty());
    CHECK(live_after.Replacements().empty());

    // Argument errors: unknown action and wrong arity -> usage, exit 2.
    CHECK(Dictionary(tmp.DictionaryPath(), "frobnicate", {}).exit_code == 2);
    CHECK(Dictionary(tmp.DictionaryPath(), "add", {}).exit_code == 2);
    CHECK(Dictionary(tmp.DictionaryPath(), "add", {"a", "b", "c"}).exit_code == 2);
}

TEST_CASE("snippet CLI: add/list/remove/clear writing the loader's exact shape") {
    TempDataDir tmp;

    // Fresh dir: no snippets yet.
    const auto empty = Snippets(tmp.SnippetsPath(), "list", {});
    REQUIRE(empty.exit_code == 0);
    CHECK(empty.lines[0] == "no snippets defined");

    // add two snippets.
    const auto first = Snippets(tmp.SnippetsPath(), "add", {"addr", "my@example.org"});
    REQUIRE(first.exit_code == 0);
    CHECK(first.lines[0] == "added snippet: addr");
    const auto second = Snippets(tmp.SnippetsPath(), "add", {"sig", "-- me"});
    REQUIRE(second.exit_code == 0);

    // Duplicate triggers are refused at write time (the loader's
    // "last wins" is corruption tolerance, not a UI contract).
    const auto duplicate = Snippets(tmp.SnippetsPath(), "add", {"sig", "again"});
    CHECK(duplicate.exit_code == 1);
    CHECK(duplicate.lines[0].find("already exists") != std::string::npos);

    // The over-4000-char expansion rule (the loader's own limit).
    const auto oversized = Snippets(
        tmp.SnippetsPath(), "add", {"big", std::string(4001, 'x')});
    CHECK(oversized.exit_code == 1);

    // list shows both with the expansion truncation.
    const auto all = Snippets(tmp.SnippetsPath(), "list", {});
    REQUIRE(all.exit_code == 0);
    REQUIRE(all.lines.size() == 2);
    CHECK(all.lines[0] == "addr -> my@example.org");
    CHECK(all.lines[1] == "sig -> -- me");

    // The written file is the array shape SnippetStore::Load parses, and
    // expansion works from the daemon's reader.
    SnippetStore store;
    CHECK(store.Load(tmp.SnippetsPath()));
    REQUIRE(store.Entries().size() == 2);
    CHECK(store.Entries()[0].trigger == "addr");
    CHECK(store.Entries()[0].expansion == "my@example.org");
    CHECK(store.Entries()[1].trigger == "sig");

    // remove + remove-missing.
    const auto removed = Snippets(tmp.SnippetsPath(), "remove", {"addr"});
    REQUIRE(removed.exit_code == 0);
    CHECK(removed.lines[0] == "removed snippet: addr");
    const auto missing = Snippets(tmp.SnippetsPath(), "remove", {"addr"});
    CHECK(missing.exit_code == 1);
    CHECK(missing.lines[0].find("not defined: addr") == 0);

    // clear writes an empty array the loader accepts.
    const auto cleared = Snippets(tmp.SnippetsPath(), "clear", {});
    REQUIRE(cleared.exit_code == 0);
    SnippetStore after;
    CHECK(after.Load(tmp.SnippetsPath()));
    CHECK(after.Entries().empty());
    CHECK(TrimmedFileBody(tmp.SnippetsPath()) == "[]\n");

    // Argument errors: usage + exit 2.
    CHECK(Snippets(tmp.SnippetsPath(), "frobnicate", {}).exit_code == 2);
    CHECK(Snippets(tmp.SnippetsPath(), "add", {"only-trigger"}).exit_code == 2);
    CHECK(Snippets(tmp.SnippetsPath(), "remove", {}).exit_code == 2);
}

TEST_CASE("history CLI: list/search/clear/export on a real history.jsonl") {
    TempDataDir tmp;

    // Plant a real history file through the store's own writer. The
    // timestamps are FRESH (now and now+177): the reader's constructor
    // compacts entries older than max_age_days, so planted-2025 timestamps
    // would be dropped on the CLI's next construction.
    const std::int64_t now = std::time(nullptr);
    {
        HistoryStore writer(tmp.HistoryPath(), /*enabled=*/true, /*keep_raw=*/false,
                            /*max_entries=*/1000, /*max_age_days=*/90);
        HistoryEntry a;
        a.timestamp = now;
        a.text = "hello world";
        a.duration_ms = 1234;
        writer.Append(a);
        HistoryEntry b;
        b.timestamp = now + 177;
        b.text = "goodbye world";
        b.duration_ms = 42;
        b.language = "en";
        writer.Append(b);
    }
    REQUIRE(std::filesystem::is_regular_file(tmp.HistoryPath()));

    // The UTC stamp the formatter must render for entry b (fresh, fixed
    // offset mirrors FormatHistoryEntry's gmtime path).
    const std::time_t b_seconds = static_cast<std::time_t>(now + 177);
    std::tm b_utc{};
    gmtime_r(&b_seconds, &b_utc);
    std::ostringstream b_stamp;
    b_stamp << std::put_time(&b_utc, "%Y-%m-%d %H:%M:%S");
    const std::time_t a_seconds = static_cast<std::time_t>(now);
    std::tm a_utc{};
    gmtime_r(&a_seconds, &a_utc);
    std::ostringstream a_stamp;
    a_stamp << std::put_time(&a_utc, "%Y-%m-%d %H:%M:%S");

    // list: newest first (Search's reverse iteration), full text, the
    // language tag present, timestamps rendered in UTC.
    const auto all = History(tmp.HistoryPath(), 1000, 90, "list", {});
    REQUIRE(all.exit_code == 0);
    REQUIRE(all.lines.size() == 2);
    CHECK(all.lines[0].find("42 ms  goodbye world") != std::string::npos);
    CHECK(all.lines[0].find("[en]") != std::string::npos);
    CHECK(all.lines[0].rfind(b_stamp.str(), 0) == 0);
    CHECK(all.lines[1].find("1234 ms  hello world") != std::string::npos);
    CHECK(all.lines[1].rfind(a_stamp.str(), 0) == 0);

    // search narrows by substring.
    const auto found = History(tmp.HistoryPath(), 1000, 90, "list", {"hello"});
    REQUIRE(found.exit_code == 0);
    REQUIRE(found.lines.size() == 1);
    CHECK(found.lines[0].find("hello world") != std::string::npos);
    const auto none = History(tmp.HistoryPath(), 1000, 90, "list", {"zzz-not-there"});
    CHECK(none.exit_code == 0);
    CHECK(none.lines[0].find("no history entries") == 0);

    // export writes a JSON file with both entries.
    const std::string export_path = tmp.dir() + "/history-export.json";
    const auto exported = History(tmp.HistoryPath(), 1000, 90, "export", {export_path});
    REQUIRE(exported.exit_code == 0);
    CHECK(exported.lines[0] == "exported 2 entries to " + export_path);
    REQUIRE(std::filesystem::is_regular_file(export_path));
    const std::string body = TrimmedFileBody(export_path);
    CHECK(body.find("hello world") != std::string::npos);
    CHECK(body.find("goodbye world") != std::string::npos);

    // clear truncates the store; list reports empty honestly.
    const auto cleared = History(tmp.HistoryPath(), 1000, 90, "clear", {});
    REQUIRE(cleared.exit_code == 0);
    const auto after = History(tmp.HistoryPath(), 1000, 90, "list", {});
    REQUIRE(after.exit_code == 0);
    CHECK(after.lines[0].find("no history entries") == 0);

    // Argument errors: usage + exit 2.
    CHECK(History(tmp.HistoryPath(), 1000, 90, "frobnicate", {}).exit_code == 2);
    CHECK(History(tmp.HistoryPath(), 1000, 90, "list", {"a", "b"}).exit_code == 2);
}
