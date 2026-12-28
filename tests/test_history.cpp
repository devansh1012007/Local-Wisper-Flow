#include "core/HistoryStore.h"
#include "core/IClock.h"
#include "test_env.h"

#include <doctest/doctest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#ifndef _WIN32
// R29-1 regression test needs a read-only directory (POSIX perms).
#include <sys/stat.h>
#endif

namespace {

std::string TempPath(const char* name) {
    // kink 9 (derive from temp_directory_path, never a hardcoded "/tmp")
    // and W09-3 (pid-scope the name so concurrent lwf_tests runs cannot
    // collide on the same .jsonl fixture).
    return (std::filesystem::temp_directory_path() /
            ("lwf_hist_" + lwf_test::PidToken() + "_" + name + ".jsonl"))
        .string();
}

std::string ReadAll(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

HistoryEntry MakeEntry(std::int64_t ts, std::string text) {
    HistoryEntry entry;
    entry.timestamp = ts;
    entry.text = std::move(text);
    entry.app_profile = "default";
    entry.duration_ms = 1500;
    entry.language = "en";
    return entry;
}

}

TEST_CASE("append, search, last and clear") {
    const std::string path = TempPath("ops");
    std::filesystem::remove(path);
    HistoryStore history(path, true, false, 100, 90);

    // R21-2: capture the wall clock once - re-reading NowSeconds() after the
    // appends made the timestamp check flake across a second boundary.
    const std::int64_t now = NowSeconds();
    history.Append(MakeEntry(now - 300, "alpha meeting notes"));
    history.Append(MakeEntry(now - 200, "beta grocery list"));
    history.Append(MakeEntry(now - 100, "gamma standup"));
    REQUIRE(history.Size() == 3);

    const auto last = history.Last();
    REQUIRE(last.has_value());
    CHECK(last->text == "gamma standup");

    const auto hits = history.Search("standup", 10);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].timestamp == now - 100);

    const auto limited = history.Search("", 2);
    CHECK(limited.size() == 2);
    CHECK(limited[0].text == "gamma standup");
    CHECK(limited[1].text == "beta grocery list");

    history.Clear();
    CHECK(history.Size() == 0);
    CHECK(ReadAll(path).empty());
}

TEST_CASE("raw text only stored when keep_raw is enabled") {
    const std::string keep_path = TempPath("keep");
    std::filesystem::remove(keep_path);
    HistoryEntry entry = MakeEntry(100, "clean text");
    entry.raw = "uhh the clean text";
    {
        HistoryStore history(keep_path, true, true, 50, 90);
        history.Append(entry);
    }
    CHECK(ReadAll(keep_path).find("uhh the clean text") != std::string::npos);

    const std::string strip_path = TempPath("strip");
    std::filesystem::remove(strip_path);
    {
        HistoryStore history(strip_path, true, false, 50, 90);
        history.Append(entry);
    }
    CHECK(ReadAll(strip_path).find("uhh") == std::string::npos);
    CHECK(ReadAll(strip_path).find("clean text") != std::string::npos);
}

TEST_CASE("retention caps entries and age on startup") {
    const std::string path = TempPath("retention");
    std::filesystem::remove(path);
    {
        HistoryStore history(path, true, false, 3, 90);
        for (int i = 0; i < 6; ++i) {
            history.Append(MakeEntry(NowSeconds() - 100 + i, "entry " + std::to_string(i)));
        }
    }
    {
        HistoryStore history(path, true, false, 3, 90);
        CHECK(history.Size() == 3);
        const auto last = history.Last();
        REQUIRE(last.has_value());
        CHECK(last->text == "entry 5");
    }

    const std::string aged_path = TempPath("aged");
    std::filesystem::remove(aged_path);
    {
        HistoryStore history(aged_path, true, false, 50, 90);
        HistoryEntry old = MakeEntry(1000, "ancient text");
        old.timestamp = 1000;
        history.Append(old);
        HistoryEntry fresh = MakeEntry(NowSeconds(), "fresh text");
        history.Append(fresh);
    }
    HistoryStore reloaded(aged_path, true, false, 50, 90);
    REQUIRE(reloaded.Size() == 1);
    CHECK(reloaded.Last()->text == "fresh text");
}

TEST_CASE("legacy steady-clock timestamps migrate and survive another restart") {
    const std::string path = TempPath("legacy_clock");
    std::filesystem::remove(path);
    const std::int64_t before = NowSeconds();
    const std::int64_t steady_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    {
        std::ofstream file(path, std::ios::trunc);
        // Pre-fix history rows had no ts_unit and stored steady_clock ms.
        file << "{\"ts\":" << (steady_ms - 5000)
             << ",\"text\":\"legacy transcript\"}\n";
    }

    std::int64_t migrated_timestamp = 0;
    {
        HistoryStore history(path, true, false, 50, 90);
        const auto migrated = history.Last();
        REQUIRE(migrated.has_value());
        CHECK(migrated->text == "legacy transcript");
        CHECK(migrated->timestamp >= before - 5);
        CHECK(migrated->timestamp <= before + 5);
        migrated_timestamp = migrated->timestamp;
        CHECK(ReadAll(path).find("\"ts_unit\":\"unix_seconds\"") !=
              std::string::npos);
    }

    HistoryStore reopened(path, true, false, 50, 90);
    REQUIRE(reopened.Last().has_value());
    CHECK(reopened.Last()->timestamp == migrated_timestamp);
}

TEST_CASE("real-clock history timestamps survive restart and retention compaction") {
    const std::string path = TempPath("real_clock");
    std::filesystem::remove(path);
    RealClock clock;
    const std::int64_t timestamp = clock.NowEpochSeconds();
    {
        HistoryStore history(path, true, false, 50, 90);
        history.Append(MakeEntry(timestamp, "wall-clock transcript"));
    }

    HistoryStore reopened(path, true, false, 50, 90);
    const auto last = reopened.Last();
    REQUIRE(last.has_value());
    CHECK(last->text == "wall-clock transcript");
    CHECK(last->timestamp == timestamp);
}

TEST_CASE("corrupt lines are skipped and appends continue") {
    const std::string path = TempPath("corrupt");
    std::filesystem::remove(path);
    {
        std::ofstream file(path);
        file << "{\"ts\":" << (NowSeconds() - 50) << ",\"ts_unit\":\"unix_seconds\",\"text\":\"good line\"}\n";
        file << "THIS IS NOT JSON\n";
        file << "\n";
        file << "{\"ts\":" << (NowSeconds() - 40) << ",\"ts_unit\":\"unix_seconds\",\"text\":\"another good\"}\n";
    }
    HistoryStore history(path, true, false, 50, 90);
    REQUIRE(history.Size() == 2);
    history.Append(MakeEntry(NowSeconds() - 30, "third"));
    CHECK(history.Size() == 3);
    CHECK(history.Search("third", 5).size() == 1);
}

TEST_CASE("pause switch stops appends") {
    const std::string path = TempPath("paused");
    std::filesystem::remove(path);
    HistoryStore history(path, true, false, 50, 90);
    history.SetEnabled(false);
    history.Append(MakeEntry(NowSeconds() - 10, "ignored"));
    CHECK(history.Size() == 0);
    CHECK_FALSE(history.Enabled());
    history.SetEnabled(true);
    history.Append(MakeEntry(NowSeconds(), "kept"));
    CHECK(history.Size() == 1);
}

TEST_CASE("export writes a readable report") {
    const std::string path = TempPath("export_src");
    std::filesystem::remove(path);
    HistoryStore history(path, true, false, 50, 90);
    history.Append(MakeEntry(NowSeconds(), "exported sentence"));

    const std::string export_path = TempPath("export_out");
    CHECK(history.Export(export_path));
    const std::string content = ReadAll(export_path);
    CHECK(content.find("exported sentence") != std::string::npos);
    CHECK(content.find("default") != std::string::npos);
}

#ifndef _WIN32
TEST_CASE("compaction write failure keeps the existing history file") {
    // R29-1 regression: when the compaction tmp cannot be written (here a
    // read-only directory; ENOSPC in the field) the old history.jsonl must
    // survive intact instead of being renamed over with a partial file.
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         ("lwf_hist_fail_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/history.jsonl";
    {
        std::ofstream file(path, std::ios::trunc);
        file << "{\"ts\":" << (NowSeconds() - 60) << ",\"ts_unit\":\"unix_seconds\",\"text\":\"kept line one\"}\n";
        file << "{\"ts\":" << (NowSeconds() - 30) << ",\"ts_unit\":\"unix_seconds\",\"text\":\"kept line two\"}\n";
    }

    ::chmod(dir.c_str(), 0500);  // the compaction tmp cannot be created
    HistoryStore history(path, true, false, 50, 90);
    ::chmod(dir.c_str(), 0700);  // restore before any assertion can bail

    CHECK(history.Size() == 2);
    const std::string content = ReadAll(path);
    CHECK(content.find("kept line one") != std::string::npos);
    CHECK(content.find("kept line two") != std::string::npos);
    std::filesystem::remove_all(dir);
}
#endif

TEST_CASE("legacy rows are rewritten on the first append after history is enabled") {
    const std::string path = TempPath("legacy_enable");
    std::filesystem::remove(path);
    {
        std::ofstream file(path, std::ios::trunc);
        file << "{\"ts\":5000,\"text\":\"legacy transcript\"}\n";
    }
    HistoryStore history(path, false, false, 50, 90);
    CHECK(ReadAll(path).find("ts_unit") == std::string::npos);

    history.SetEnabled(true);
    history.Append(MakeEntry(NowSeconds(), "new transcript"));

    const std::string text = ReadAll(path);
    const std::size_t legacy_end = text.find('\n');
    REQUIRE(legacy_end != std::string::npos);
    CHECK(text.substr(0, legacy_end).find("\"ts_unit\":\"unix_seconds\"") != std::string::npos);
}
