// StatsStore tests (P2-4 revival): recovered from the pre-drift suite
// (tests/test_statsstore.cpp at 50ed327) and adapted to the revived subject -
// categories now come from the record's app profile (lowercased) instead of
// the removed AppContextResolver::CategoryFor, and the delivery counters
// (delivered/failed/by_reason) are new. The old AppContextResolver-specific
// cases are gone with that API.

#include "core/StatsStore.h"
#include "test_env.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string TempPath(const char* name) {
    // W09-3: pid-scoped so concurrent lwf_tests runs cannot collide on the
    // same stats.json fixture.
    return (std::filesystem::temp_directory_path() /
            ("lwf_stats_p24_" + lwf_test::PidToken() + "_" + name + ".json"))
        .string();
}

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

DictationRecord MakeRecord(std::int64_t ts, const std::string& text,
                           const std::string& process) {
    DictationRecord record;
    record.timestamp_local = ts;
    record.duration_ms = 1000;
    record.final_text = text;
    record.raw_text = text;
    record.app_profile = "default";
    record.process_name = process;
    record.words_corrected = 0;
    record.dictionary_fixes = 0;
    return record;
}

void WriteJson(const std::string& path, const nlohmann::json& json) {
    std::ofstream file(path, std::ios::trunc);
    file << json.dump(4) << '\n';
}

// N-2 (2026-12-21 review follow-up): a stats.json whose JSON root is not an
// object (array, string, number, null) takes the same path as a parse
// failure: quarantined as .bad (R02-7), the store starts empty and stays
// usable for fresh records. Shared by the root-type TEST_CASEs below.
void ExpectNonObjectRootQuarantined(const char* name, const nlohmann::json& root) {
    const std::string path = TempPath(name);
    std::filesystem::remove(path);
    std::filesystem::remove(path + ".bad");
    WriteJson(path, root);

    StatsStore store(path);
    CHECK(store.Snapshot().empty());
    CHECK(store.Generation() == 0);
    // R02-7: the non-object-root file is preserved for inspection as .bad,
    // not silently wiped by the next persist.
    CHECK(std::filesystem::exists(path + ".bad"));
    CHECK_FALSE(std::filesystem::exists(path));

    // The store recovers on the next record: nothing is merged back from
    // the quarantined root and the rewritten file has an object root again.
    store.Record(MakeRecord(NowSeconds(), "fresh start words", "notepad.exe"));
    CHECK(store.Snapshot().size() == 1);
    CHECK(store.Generation() == 1);
    std::ifstream reloaded(path);
    REQUIRE(reloaded.is_open());
    nlohmann::json saved;
    reloaded >> saved;
    CHECK(saved.is_object());
    CHECK(saved.size() == 1);

    std::filesystem::remove(path);
    std::filesystem::remove(path + ".bad");
}

}  // namespace

TEST_CASE("stats store record and load round trip") {
    const std::string path = TempPath("roundtrip");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    {
        StatsStore store(path);
        DictationRecord record = MakeRecord(now, "hello world again", "slack.exe");
        record.duration_ms = 1500;
        record.session_ms = 2500;
        record.words_corrected = 1;
        record.dictionary_fixes = 2;
        store.Record(record);
        REQUIRE(store.Generation() == 1);
    }
    StatsStore reloaded(path);
    const auto snap = reloaded.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    const DayStats& day = snap.at(key);
    CHECK(day.words == 3);
    CHECK(day.dictations == 1);
    CHECK(day.speaking_ms == 1500);
    CHECK(day.session_ms == 2500);
    CHECK(day.words_corrected == 1);
    CHECK(day.dictionary_fixes == 2);
    // P2-4: category = the record's app profile (lowercased)
    REQUIRE(day.by_category.find("default") != day.by_category.end());
    CHECK(day.by_category.at("default") == 3);
    REQUIRE(day.apps.find("slack.exe") != day.apps.end());
    CHECK(day.apps.at("slack.exe") == 3);
    // P2-4: delivery counters round-trip too
    CHECK(day.delivered == 0);
    CHECK(day.failed == 0);
    std::filesystem::remove(path);
}

TEST_CASE("stats store toggle off is no-op") {
    const std::string path = TempPath("toggle");
    std::filesystem::remove(path);
    StatsStore store(path, true);
    store.SetUsageStatsEnabled(false);
    CHECK_FALSE(store.UsageStatsEnabled());
    store.Record(MakeRecord(NowSeconds(), "hello world", "slack.exe"));
    CHECK(store.Snapshot().empty());
    CHECK(store.Generation() == 0);
    store.SetUsageStatsEnabled(true);
    CHECK(store.UsageStatsEnabled());
    std::filesystem::remove(path);
}

TEST_CASE("stats store session_ms floors to the capture duration") {
    const std::string path = TempPath("sessionfloor");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    StatsStore store(path);
    DictationRecord short_session = MakeRecord(now, "hello world", "slack.exe");
    short_session.duration_ms = 1500;
    short_session.session_ms = 900;
    store.Record(short_session);
    DictationRecord legacy = MakeRecord(now, "more words here", "slack.exe");
    legacy.duration_ms = 1000;
    legacy.session_ms = 0;
    store.Record(legacy);
    const auto snap = store.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    CHECK(snap.at(key).speaking_ms == 2500);
    CHECK(snap.at(key).session_ms == 2500);
    std::filesystem::remove(path);
}

TEST_CASE("stats store legacy files without the P2-4 fields load as zero") {
    const std::string path = TempPath("legacysession");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    nlohmann::json planted = nlohmann::json::object();
    nlohmann::json day;
    day["words"] = 10;
    day["dictations"] = 2;
    day["speaking_ms"] = 3000;
    day["session_ms"] = 4000;
    day["words_corrected"] = 0;
    day["dictionary_fixes"] = 0;
    planted[StatsStore::DateKey(now)] = day;
    WriteJson(path, planted);

    StatsStore store(path);
    const auto snap = store.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    CHECK(snap.at(key).delivered == 0);
    CHECK(snap.at(key).failed == 0);
    CHECK(snap.at(key).by_reason.empty());
    CHECK(snap.at(key).session_ms == 4000);
    std::filesystem::remove(path);
}

TEST_CASE("P2-4: delivery and failure counters persist by day and reason") {
    const std::string path = TempPath("delivery");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    {
        StatsStore store(path);
        store.Record(MakeRecord(now, "hello world", "app"));
        store.RecordDelivery(now);
        store.RecordDelivery(now);
        store.RecordFailure(now, "InjectFailed");
        store.RecordFailure(now, "InjectBlockedElevated");
        store.RecordFailure(now, "InjectFailed");
    }
    StatsStore reloaded(path);
    const auto snap = reloaded.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    const DayStats& day = snap.at(key);
    CHECK(day.dictations == 1);
    CHECK(day.delivered == 2);
    CHECK(day.failed == 3);
    CHECK(day.by_reason.at("InjectFailed") == 2);
    CHECK(day.by_reason.at("InjectBlockedElevated") == 1);
    std::filesystem::remove(path);
}

TEST_CASE("P2-4: disabled store ignores delivery/failure records") {
    const std::string path = TempPath("deliveryoff");
    std::filesystem::remove(path);
    StatsStore store(path, false);
    const std::int64_t now = NowSeconds();
    store.RecordDelivery(now);
    store.RecordFailure(now, "InjectFailed");
    CHECK(store.Snapshot().empty());
    std::filesystem::remove(path);
}

TEST_CASE("stats store ignores empty final text") {
    const std::string path = TempPath("empty");
    std::filesystem::remove(path);
    StatsStore store(path);
    store.Record(MakeRecord(NowSeconds(), "", "slack.exe"));
    store.Record(MakeRecord(NowSeconds(), "   \t\n ", "slack.exe"));
    CHECK(store.Snapshot().empty());
    CHECK(store.Generation() == 0);
    std::filesystem::remove(path);
}

TEST_CASE("stats store evicts older than 730 days") {
    const std::string path = TempPath("evict");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    nlohmann::json planted = nlohmann::json::object();
    for (int i = 0; i < 731; ++i) {
        const std::string key = StatsStore::DateKey(now - static_cast<std::int64_t>(i) * 86400);
        nlohmann::json day;
        day["words"] = 1;
        day["dictations"] = 1;
        day["speaking_ms"] = 1000;
        day["words_corrected"] = 0;
        day["dictionary_fixes"] = 0;
        nlohmann::json cats = nlohmann::json::object();
        cats["uncategorized"] = 0;
        day["by_category"] = cats;
        nlohmann::json apps = nlohmann::json::object();
        apps["slack.exe"] = 1;
        day["apps"] = apps;
        planted[key] = day;
    }
    WriteJson(path, planted);
    StatsStore store(path);
    const auto snap = store.Snapshot();
    CHECK(snap.size() == 730);
    const std::string oldest = StatsStore::DateKey(now - 730 * 86400);
    CHECK(snap.find(oldest) == snap.end());
    const std::string today = StatsStore::DateKey(now);
    CHECK(snap.find(today) != snap.end());
    std::filesystem::remove(path);
}

TEST_CASE("stats store concurrent records are thread safe") {
    const std::string path = TempPath("threads");
    std::filesystem::remove(path);
    StatsStore store(path);
    const std::int64_t now = NowSeconds();
    std::vector<std::thread> workers;
    for (int t = 0; t < 8; ++t) {
        workers.emplace_back([&store, now]() {
            for (int i = 0; i < 50; ++i) {
                store.Record(MakeRecord(now, "hello world", "slack.exe"));
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    const auto snap = store.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    CHECK(snap.at(key).dictations == 400);
    CHECK(snap.at(key).words == 800);
    CHECK(snap.at(key).by_category.at("default") == 800);
    std::filesystem::remove(path);
}

TEST_CASE("stats store tolerates corrupt file") {
    const std::string path = TempPath("corrupt");
    std::filesystem::remove(path);
    std::filesystem::remove(path + ".bad");
    {
        std::ofstream file(path, std::ios::trunc);
        file << "THIS IS NOT JSON";
    }
    StatsStore store(path);
    CHECK(store.Snapshot().empty());
    // R02-7: the corrupt file is preserved for inspection (.bad), not
    // silently wiped by the next persist.
    CHECK(std::filesystem::exists(path + ".bad"));
    store.Record(MakeRecord(NowSeconds(), "fresh start words", "notepad.exe"));
    CHECK(store.Snapshot().size() == 1);
    std::filesystem::remove(path);
    std::filesystem::remove(path + ".bad");
}

// N-2: the "stats store tolerates corrupt file" case above pins only the
// empty-snapshot/.bad/recovery contract for invalid-JSON garbage bytes - NOT
// generation 0 or the original-file removal, which the cases below pin just
// for the non-object roots (valid JSON, LoadLocked's !json.is_object()
// branch in src/core/StatsStore.cpp).
TEST_CASE("stats store treats a JSON array root like a corrupt file") {
    nlohmann::json root = nlohmann::json::array();
    nlohmann::json day;
    day["words"] = 1;
    day["dictations"] = 1;
    root.push_back(day);
    ExpectNonObjectRootQuarantined("rootarray", root);
}

TEST_CASE("stats store treats a JSON string root like a corrupt file") {
    ExpectNonObjectRootQuarantined("rootstring",
                                   nlohmann::json("not a stats object"));
}

TEST_CASE("stats store treats a JSON number root like a corrupt file") {
    ExpectNonObjectRootQuarantined("rootnumber", nlohmann::json(42));
}

TEST_CASE("stats store treats a JSON null root like a corrupt file") {
    ExpectNonObjectRootQuarantined("rootnull", nlohmann::json());
}

TEST_CASE("stats word count splits on unicode whitespace") {
    CHECK(StatsStore::CountWords("") == 0);
    CHECK(StatsStore::CountWords("  one   two\tthree\nfour") == 4);
    CHECK(StatsStore::CountWords("hello world") == 2);
    CHECK(StatsStore::CountWords("a\xC2\xA0" "b") == 2);
    CHECK(StatsStore::CountWords("a\xE3\x80\x80" "b") == 2);
}

TEST_CASE("stats record clamps negative durations and counts to zero") {
    const std::string path = TempPath("negclamp");
    std::filesystem::remove(path);
    StatsStore store(path);
    const std::int64_t now = NowSeconds();
    DictationRecord record = MakeRecord(now, "hello world", "slack.exe");
    record.duration_ms = -100;
    record.words_corrected = -3;
    record.dictionary_fixes = -7;
    store.Record(record);
    const auto snap = store.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    CHECK(snap.at(key).words == 2);
    CHECK(snap.at(key).speaking_ms == 0);
    CHECK(snap.at(key).words_corrected == 0);
    CHECK(snap.at(key).dictionary_fixes == 0);
    std::filesystem::remove(path);
}

TEST_CASE("stats record with empty process attributes to unknown app") {
    const std::string path = TempPath("unknownapp");
    std::filesystem::remove(path);
    StatsStore store(path);
    const std::int64_t now = NowSeconds();
    DictationRecord record = MakeRecord(now, "hello world", "");
    record.app_profile = "";  // no profile either -> the uncategorized bucket
    store.Record(record);
    const auto snap = store.Snapshot();
    const std::string key = StatsStore::DateKey(now);
    REQUIRE(snap.find(key) != snap.end());
    REQUIRE(snap.at(key).apps.find("unknown") != snap.at(key).apps.end());
    CHECK(snap.at(key).apps.at("unknown") == 2);
    // no app profile -> uncategorized (P2-4 revival contract)
    CHECK(snap.at(key).by_category.at("uncategorized") == 2);
    std::filesystem::remove(path);
}

TEST_CASE("stats generation does not advance when persistence fails") {
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         ("lwf_stats_p24_absent_dir_" + lwf_test::PidToken()))
            .string();
    std::filesystem::remove_all(dir);
    const std::string path = dir + "/stats.json";
    StatsStore store(path);
    store.Record(MakeRecord(NowSeconds(), "hello world", "slack.exe"));
    CHECK(store.Snapshot().size() == 1);
    CHECK(store.Generation() == 0);
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK_FALSE(std::filesystem::exists(path + ".tmp"));
}

TEST_CASE("stats load clamps negative day values to zero") {
    const std::string path = TempPath("negload");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    const std::string key = StatsStore::DateKey(now);
    nlohmann::json planted = nlohmann::json::object();
    nlohmann::json day;
    day["words"] = -5;
    day["dictations"] = -1;
    day["speaking_ms"] = -100;
    day["words_corrected"] = -2;
    day["dictionary_fixes"] = -3;
    day["delivered"] = -8;
    day["failed"] = -9;
    nlohmann::json cats = nlohmann::json::object();
    cats["work"] = -9;
    day["by_category"] = cats;
    nlohmann::json reasons = nlohmann::json::object();
    reasons["InjectFailed"] = -4;
    day["by_reason"] = reasons;
    nlohmann::json apps = nlohmann::json::object();
    apps["slack.exe"] = -4;
    day["apps"] = apps;
    planted[key] = day;
    WriteJson(path, planted);
    StatsStore store(path);
    const auto snap = store.Snapshot();
    REQUIRE(snap.find(key) != snap.end());
    CHECK(snap.at(key).words == 0);
    CHECK(snap.at(key).dictations == 0);
    CHECK(snap.at(key).delivered == 0);
    CHECK(snap.at(key).failed == 0);
    CHECK(snap.at(key).by_reason.at("InjectFailed") == 0);
    CHECK(snap.at(key).by_category.at("work") == 0);
    CHECK(snap.at(key).apps.at("slack.exe") == 0);
    std::filesystem::remove(path);
}

// ---------------------------------------------------------------------------
// Issue #54: the persisted last-engine record. The daemon's router sink
// writes it; `status`, the TUI overlay and the report read it back without a
// live daemon and without lwf.log. Metadata only - no transcript ever lands
// in this store.
// ---------------------------------------------------------------------------

TEST_CASE("#54: RecordEngine persists and reloads the last engine record") {
    const std::string path = TempPath("engine");
    std::filesystem::remove(path);
    {
        StatsStore store(path);
        SttEngineStatus cloud;
        cloud.valid = true;
        cloud.engine = "gnani";
        cloud.provider = "gnani";
        store.RecordEngine(NowSeconds(), cloud);
    }
    StatsStore reloaded(path);
    const std::optional<SttEngineStatus> last = reloaded.LastEngine();
    REQUIRE(last.has_value());
    CHECK(last->valid);
    CHECK(last->engine == "gnani");
    CHECK(last->provider == "gnani");
    CHECK_FALSE(last->fell_back);
    // The reserved record key is NOT a day: no bogus day row appears.
    CHECK(reloaded.Snapshot().empty());
    std::filesystem::remove(path);
}

TEST_CASE("#54: a fallback record round-trips category and provider") {
    const std::string path = TempPath("enginefallback");
    std::filesystem::remove(path);
    {
        StatsStore store(path);
        SttEngineStatus fallback;
        fallback.valid = true;
        fallback.engine = "local";
        fallback.provider = "gnani";
        fallback.fell_back = true;
        fallback.fallback_error = SttErrorCategory::Timeout;
        store.RecordEngine(NowSeconds(), fallback);
    }
    StatsStore reloaded(path);
    const std::optional<SttEngineStatus> last = reloaded.LastEngine();
    REQUIRE(last.has_value());
    CHECK(last->engine == "local");
    CHECK(last->provider == "gnani");
    CHECK(last->fell_back);
    CHECK(last->fallback_error == SttErrorCategory::Timeout);
    CHECK(EngineStatusSummary(*last) == "local (fell back: provider=gnani error=timeout)");
    std::filesystem::remove(path);
}

TEST_CASE("#54: a gate-blocked record round-trips the consent reason") {
    const std::string path = TempPath("enginegate");
    std::filesystem::remove(path);
    {
        StatsStore store(path);
        SttEngineStatus blocked;
        blocked.valid = true;
        blocked.engine = "local";
        blocked.provider = "elevenlabs";
        blocked.gate_reason = "ELEVENLABS_API_KEY is not set";
        store.RecordEngine(NowSeconds(), blocked);
    }
    StatsStore reloaded(path);
    const std::optional<SttEngineStatus> last = reloaded.LastEngine();
    REQUIRE(last.has_value());
    CHECK(last->gate_reason == "ELEVENLABS_API_KEY is not set");
    CHECK(FormatEngineStatus(*last) ==
          "engine: local (gate: ELEVENLABS_API_KEY is not set)");
    std::filesystem::remove(path);
}

TEST_CASE("#54: pre-#54 stats.json files load no engine record") {
    const std::string path = TempPath("enginelegacy");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    nlohmann::json planted = nlohmann::json::object();
    nlohmann::json day;
    day["words"] = 10;
    day["dictations"] = 2;
    planted[StatsStore::DateKey(now)] = day;
    WriteJson(path, planted);

    StatsStore store(path);
    CHECK_FALSE(store.LastEngine().has_value());
    // And the days keep loading untouched by the reserved-key logic.
    CHECK(store.Snapshot().find(StatsStore::DateKey(now)) != store.Snapshot().end());
    std::filesystem::remove(path);
}

TEST_CASE("#54: a last_engine record without an engine string is no record") {
    const std::string path = TempPath("enginestub");
    std::filesystem::remove(path);
    nlohmann::json planted = nlohmann::json::object();
    nlohmann::json record;
    record["fell_back"] = true;
    planted["last_engine"] = record;
    WriteJson(path, planted);
    StatsStore store(path);
    CHECK_FALSE(store.LastEngine().has_value());
    std::filesystem::remove(path);
}

TEST_CASE("#54: an unrecognized persisted category loads as unknown, never none") {
    const std::string path = TempPath("enginecategory");
    std::filesystem::remove(path);
    nlohmann::json planted = nlohmann::json::object();
    nlohmann::json record;
    record["engine"] = "local";
    record["provider"] = "gnani";
    record["fell_back"] = true;
    record["fallback_error"] = "hand-edited-garbage";
    planted["last_engine"] = record;
    WriteJson(path, planted);
    StatsStore store(path);
    const std::optional<SttEngineStatus> last = store.LastEngine();
    REQUIRE(last.has_value());
    CHECK(last->fallback_error == SttErrorCategory::Unknown);
    std::filesystem::remove(path);
}

TEST_CASE("#54: a disabled store ignores engine records, Clear resets one") {
    const std::string path = TempPath("engineoff");
    std::filesystem::remove(path);
    {
        StatsStore store(path, false);
        SttEngineStatus status;
        status.valid = true;
        status.engine = "local";
        store.RecordEngine(NowSeconds(), status);
        CHECK_FALSE(store.LastEngine().has_value());
        CHECK_FALSE(std::filesystem::exists(path));
    }
    {
        StatsStore store(path);
        SttEngineStatus status;
        status.valid = true;
        status.engine = "gnani";
        store.RecordEngine(NowSeconds(), status);
        REQUIRE(store.LastEngine().has_value());
        store.Clear();
        CHECK_FALSE(store.LastEngine().has_value());
    }
    std::filesystem::remove(path);
}

TEST_CASE("#54: the record survives day eviction (it is not a day counter)") {
    const std::string path = TempPath("engineevict");
    std::filesystem::remove(path);
    const std::int64_t now = NowSeconds();
    {
        StatsStore store(path);
        SttEngineStatus status;
        status.valid = true;
        status.engine = "gnani";
        store.RecordEngine(now, status);
    }
    // A fresh store load runs the eviction pass over the day map; the
    // record must still be there.
    StatsStore reloaded(path);
    CHECK(reloaded.LastEngine().has_value());
    std::filesystem::remove(path);
}
