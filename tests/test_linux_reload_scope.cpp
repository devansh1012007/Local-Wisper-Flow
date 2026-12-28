// Issue #141 (follow-up to the live privacy switches): the daemon's SIGHUP
// reload-scope log lines are derived from the schema's hot_apply flag through
// lwf::linuxplatform::FormatReloadScope instead of being hand-written.
//
// hot_apply is static schema data (SettingsStore::Schema()), so every
// SettingsStore selects the same side for a key and the formatter is pinned
// against the REAL schema. Each case derives its expected partition from
// SettingsStore::IsHotApply over the same keys, so the cases hold whatever the
// flag values are; the VALUES are owned by tests/test_settings.cpp ("history
// and pre-roll privacy switches are live settings"). The exact-string cases
// use keys whose flags are stable across the #175 flip and assert that
// precondition first, so a later flag change fails the case loudly instead of
// silently testing something else.
#include <doctest/doctest.h>

#include "core/SettingsStore.h"
#include "os/LinuxReloadScope.h"
#include "test_env.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace {

std::string TempDir(const char* name) {
    // W09-3: pid-scoped so a concurrent lwf_tests run cannot remove_all
    // this process's fixture dir mid-case.
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         (std::string("lwf_test_") + lwf_test::PidToken() + "_" + name))
            .string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

// A config path in a fresh scratch dir (absent file -> defaults). IsHotApply
// reads only the static schema, but the SettingsStore constructor loads its
// path, so no case may point a store at a real config.
std::string ScratchConfig(const char* name) {
    return (std::filesystem::path(TempDir(name)) / "config.json").string();
}

std::vector<std::string> SchemaKeys() {
    std::vector<std::string> keys;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        keys.emplace_back(entry.key);
    }
    return keys;
}

// Reference partition, written independently of the formatter: the keys of
// `keys` whose IsHotApply equals `hot`, in input order.
std::vector<std::string> KeysWithFlag(const std::vector<std::string>& keys,
                                      const SettingsStore& store, bool hot) {
    std::vector<std::string> out;
    for (const std::string& key : keys) {
        if (store.IsHotApply(key) == hot) {
            out.push_back(key);
        }
    }
    return out;
}

std::string Join(const std::vector<std::string>& keys) {
    std::string out;
    for (const std::string& key : keys) {
        if (!out.empty()) {
            out += ", ";
        }
        out += key;
    }
    return out;
}

// Splits a ", "-joined list back into names. A vector, not a set, so a name
// the formatter repeated stays visible to the size checks.
std::vector<std::string> ParseKeyList(const std::string& text) {
    std::vector<std::string> out;
    if (text.empty()) {
        return out;
    }
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = text.find(", ", start);
        if (comma == std::string::npos) {
            out.push_back(text.substr(start));
            return out;
        }
        out.push_back(text.substr(start, comma - start));
        start = comma + 2;
    }
}

bool Unique(const std::vector<std::string>& names) {
    const std::set<std::string> distinct(names.begin(), names.end());
    return distinct.size() == names.size();
}

// The Info line's restart-only clause for `count` keys (singular for one).
std::string RestartOnlyClause(std::size_t count) {
    return std::to_string(count) + " restart-only key" + (count == 1 ? "" : "s") +
           " not applied on reload (restart required, or not read on this "
           "platform)";
}

}  // namespace

using lwf::linuxplatform::FormatReloadScope;
using lwf::linuxplatform::ReloadScope;

TEST_CASE("reload scope lists hot-apply keys as live and the rest as restart-only") {
    SettingsStore store(ScratchConfig("reloadscope_live"));
    // Preconditions: the pause switch has been live since issue #19 and the
    // model path is read at startup only on both platforms.
    REQUIRE(store.IsHotApply("dictation_enabled"));
    REQUIRE(store.IsHotApply("snippet_mode"));
    REQUIRE_FALSE(store.IsHotApply("whisper_model_path"));

    const ReloadScope scope =
        FormatReloadScope({"dictation_enabled", "whisper_model_path", "snippet_mode"},
                          store);
    CHECK(scope.live_text == "dictation_enabled, snippet_mode");
    CHECK(scope.restart_only_text == "whisper_model_path");
    CHECK(scope.restart_only_count == 1);
}

TEST_CASE("reload scope info line names the live keys and only counts the restart-only keys") {
    SettingsStore store(ScratchConfig("reloadscope_info"));
    REQUIRE(store.IsHotApply("dictation_enabled"));
    REQUIRE_FALSE(store.IsHotApply("whisper_model_path"));
    REQUIRE_FALSE(store.IsHotApply("llm_model_path"));

    // Exactly one restart-only key reads as a singular noun.
    const ReloadScope one =
        FormatReloadScope({"dictation_enabled", "whisper_model_path"}, store);
    CHECK(one.InfoLine() ==
          "config reloaded (live: dictation_enabled); "
          "1 restart-only key not applied on reload "
          "(restart required, or not read on this platform)");

    // Two or more read as a plural, and no restart-only key is named.
    const ReloadScope two = FormatReloadScope(
        {"dictation_enabled", "whisper_model_path", "llm_model_path"}, store);
    CHECK(two.InfoLine() ==
          "config reloaded (live: dictation_enabled); "
          "2 restart-only keys not applied on reload "
          "(restart required, or not read on this platform)");
    CHECK(two.InfoLine().find("whisper_model_path") == std::string::npos);
    CHECK(two.InfoLine().find("llm_model_path") == std::string::npos);
}

TEST_CASE("reload scope debug line names every restart-only key in input order") {
    SettingsStore store(ScratchConfig("reloadscope_debug"));
    REQUIRE_FALSE(store.IsHotApply("whisper_model_path"));
    REQUIRE_FALSE(store.IsHotApply("llm_model_path"));
    REQUIRE(store.IsHotApply("dictation_enabled"));

    const ReloadScope scope = FormatReloadScope(
        {"whisper_model_path", "dictation_enabled", "llm_model_path"}, store);
    CHECK(scope.DebugLine() ==
          "config reload: restart-only keys not applied: "
          "whisper_model_path, llm_model_path");
}

TEST_CASE("reload scope with the real schema keeps every key on its hot_apply side exactly once") {
    // The daemon passes SettingsStore::Schema() and its own store - the same
    // call shape as here. Whatever the flags say today, each key is named
    // exactly once, in the segment its flag selects, and the Info line never
    // carries the restart-only list.
    SettingsStore store(ScratchConfig("reloadscope_schema"));
    const std::vector<std::string> keys = SchemaKeys();
    REQUIRE_FALSE(keys.empty());
    REQUIRE(Unique(keys));

    const ReloadScope scope = FormatReloadScope(keys, store);
    const std::vector<std::string> live = ParseKeyList(scope.live_text);
    const std::vector<std::string> restart_only =
        ParseKeyList(scope.restart_only_text);

    // Exactly once: the two segments hold as many names as there are keys,
    // neither repeats a name, and each segment equals the reference partition
    // in schema order.
    CHECK(live.size() + restart_only.size() == keys.size());
    CHECK(Unique(live));
    CHECK(Unique(restart_only));
    CHECK(live == KeysWithFlag(keys, store, true));
    CHECK(restart_only == KeysWithFlag(keys, store, false));
    CHECK(scope.restart_only_count == restart_only.size());

    const std::set<std::string> live_set(live.begin(), live.end());
    const std::set<std::string> restart_set(restart_only.begin(),
                                            restart_only.end());
    for (const std::string& key : keys) {
        // count() is 0 or 1 and must equal the flag as a number.
        const std::size_t hot = static_cast<std::size_t>(store.IsHotApply(key));
        CHECK(live_set.count(key) == hot);
        CHECK(restart_set.count(key) == (1 - hot));
    }

    // Stable anchors with the real flags: the model path is read at startup
    // only on both platforms; the pause switch is pushed by the reload.
    CHECK_FALSE(store.IsHotApply("whisper_model_path"));
    CHECK(restart_set.count("whisper_model_path") == 1);
    CHECK(live_set.count("whisper_model_path") == 0);
    CHECK(store.IsHotApply("dictation_enabled"));
    CHECK(live_set.count("dictation_enabled") == 1);
    CHECK(restart_set.count("dictation_enabled") == 0);

    // The privacy switches follow their flags: each is named exactly once,
    // on the side IsHotApply selects (hot after the #175 schema flip).
    for (const char* key : {"history_enabled", "preroll_enabled", "preroll_ms"}) {
        const bool hot = store.IsHotApply(key);
        CHECK((live_set.count(key) == 1) == hot);
        CHECK((restart_set.count(key) == 1) != hot);
    }

    // The Info line names the live keys and counts the rest; the full
    // restart-only list rides on the Debug line only.
    REQUIRE_FALSE(restart_only.empty());
    const std::string expected_info =
        "config reloaded (live: " + Join(live) + "); " +
        RestartOnlyClause(restart_only.size());
    CHECK(scope.InfoLine() == expected_info);
    CHECK(scope.InfoLine().find(Join(restart_only)) == std::string::npos);
    CHECK(scope.DebugLine() ==
          "config reload: restart-only keys not applied: " + Join(restart_only));
}

TEST_CASE("reload scope with no keys names no live keys and omits the restart-only clause") {
    SettingsStore store(ScratchConfig("reloadscope_empty"));
    const ReloadScope scope = FormatReloadScope({}, store);
    CHECK(scope.live_text.empty());
    CHECK(scope.restart_only_text.empty());
    CHECK(scope.restart_only_count == 0);
    CHECK(scope.InfoLine() == "config reloaded (live: none)");
    CHECK(scope.DebugLine() ==
          "config reload: restart-only keys not applied: none");
}

TEST_CASE("reload scope with only live keys omits the restart-only clause") {
    SettingsStore store(ScratchConfig("reloadscope_hot"));
    const std::vector<std::string> hot =
        KeysWithFlag(SchemaKeys(), store, true);
    REQUIRE_FALSE(hot.empty());

    const ReloadScope scope = FormatReloadScope(hot, store);
    CHECK(scope.live_text == Join(hot));
    CHECK(scope.restart_only_text.empty());
    CHECK(scope.restart_only_count == 0);
    CHECK(scope.InfoLine() == "config reloaded (live: " + Join(hot) + ")");
}

TEST_CASE("reload scope with only restart-only keys says live none") {
    SettingsStore store(ScratchConfig("reloadscope_cold"));
    const std::vector<std::string> cold =
        KeysWithFlag(SchemaKeys(), store, false);
    REQUIRE_FALSE(cold.empty());

    const ReloadScope scope = FormatReloadScope(cold, store);
    CHECK(scope.live_text.empty());
    CHECK(scope.restart_only_text == Join(cold));
    CHECK(scope.restart_only_count == cold.size());
    CHECK(scope.InfoLine() ==
          "config reloaded (live: none); " + RestartOnlyClause(cold.size()));
}

TEST_CASE("reload scope keeps input order inside each segment") {
    SettingsStore store(ScratchConfig("reloadscope_order"));
    REQUIRE(store.IsHotApply("dictation_enabled"));
    REQUIRE(store.IsHotApply("snippet_mode"));
    REQUIRE_FALSE(store.IsHotApply("whisper_model_path"));
    REQUIRE_FALSE(store.IsHotApply("llm_model_path"));

    const ReloadScope forward =
        FormatReloadScope({"whisper_model_path", "snippet_mode", "llm_model_path",
                           "dictation_enabled"},
                          store);
    CHECK(forward.live_text == "snippet_mode, dictation_enabled");
    CHECK(forward.restart_only_text == "whisper_model_path, llm_model_path");

    // Reversing the input reverses both segments.
    const ReloadScope backward =
        FormatReloadScope({"dictation_enabled", "llm_model_path", "snippet_mode",
                           "whisper_model_path"},
                          store);
    CHECK(backward.live_text == "dictation_enabled, snippet_mode");
    CHECK(backward.restart_only_text == "llm_model_path, whisper_model_path");

    // The daemon's input is the schema in its own order.
    std::vector<std::string> reversed = SchemaKeys();
    std::reverse(reversed.begin(), reversed.end());
    const ReloadScope schema_reversed = FormatReloadScope(reversed, store);
    CHECK(schema_reversed.live_text ==
          Join(KeysWithFlag(reversed, store, true)));
    CHECK(schema_reversed.restart_only_text ==
          Join(KeysWithFlag(reversed, store, false)));
}

TEST_CASE("reload scope counts a key outside the schema as restart-only") {
    // IsHotApply is false for an unknown key, so the line never promises
    // "live" for a key the reload cannot have applied.
    SettingsStore store(ScratchConfig("reloadscope_unknown"));
    REQUIRE(store.IsHotApply("dictation_enabled"));
    const ReloadScope scope =
        FormatReloadScope({"dictation_enabled", "not_a_schema_key"}, store);
    CHECK(scope.live_text == "dictation_enabled");
    CHECK(scope.restart_only_text == "not_a_schema_key");
    CHECK(scope.restart_only_count == 1);
}
