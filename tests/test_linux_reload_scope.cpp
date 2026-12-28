// Issue #141 (follow-up to the live privacy switches): the daemon's SIGHUP
// reload-scope log line is derived from the schema's hot_apply flag through
// lwf::linuxplatform::FormatReloadScope instead of being hand-written.
//
// Two layers are pinned here. The formatter itself is pinned with an explicit
// predicate, so the exact output shape is stable regardless of the schema.
// The daemon wiring is pinned against the REAL schema: every schema key must
// land in exactly the segment SettingsStore::IsHotApply selects, so the log
// line can never disagree with the TUI's "applies on reload" label (which
// reads the same flag). The flag VALUES are owned by tests/test_settings.cpp
// ("history and pre-roll privacy switches are live settings"); once those
// three flags are hot, the consistency pin below reports them live with no
// further change here.
#include <doctest/doctest.h>

#include "core/SettingsStore.h"
#include "os/LinuxReloadScope.h"
#include "test_env.h"

#include <filesystem>
#include <functional>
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

// Predicate over an explicit hot-key set. Captured by value so the caller may
// pass a brace-initialised temporary.
std::function<bool(const std::string&)> HotKeys(std::set<std::string> hot) {
    return [hot = std::move(hot)](const std::string& key) {
        return hot.count(key) != 0;
    };
}

std::set<std::string> ParseKeyList(const std::string& text) {
    std::set<std::string> out;
    if (text == "none") {
        return out;
    }
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = text.find(", ", start);
        if (comma == std::string::npos) {
            out.insert(text.substr(start));
            return out;
        }
        out.insert(text.substr(start, comma - start));
        start = comma + 2;
    }
}

struct ScopeSegments {
    std::set<std::string> live;
    std::set<std::string> restart_only;
};

// Splits "config reloaded (live: A); restart-only keys NOT applied: B" into
// its two key sets (the restart-only clause may be absent).
ScopeSegments SplitScope(const std::string& line) {
    const std::string kLivePrefix = "config reloaded (live: ";
    const std::string kMiddle = "); restart-only keys NOT applied: ";
    REQUIRE(line.rfind(kLivePrefix, 0) == 0);

    ScopeSegments segments;
    const std::size_t middle = line.find(kMiddle);
    if (middle == std::string::npos) {
        REQUIRE(line.back() == ')');
        segments.live = ParseKeyList(
            line.substr(kLivePrefix.size(), line.size() - kLivePrefix.size() - 1));
        return segments;
    }
    segments.live =
        ParseKeyList(line.substr(kLivePrefix.size(), middle - kLivePrefix.size()));
    segments.restart_only = ParseKeyList(line.substr(middle + kMiddle.size()));
    return segments;
}

}  // namespace

using lwf::linuxplatform::FormatReloadScope;

TEST_CASE("reload scope lists hot-apply keys as live and the rest as restart-only") {
    const std::string line =
        FormatReloadScope({"dictation_enabled", "min_hold_ms", "snippet_mode",
                           "whisper_model_path"},
                          HotKeys({"dictation_enabled", "snippet_mode"}));
    CHECK(line ==
          "config reloaded (live: dictation_enabled, snippet_mode); "
          "restart-only keys NOT applied: min_hold_ms, whisper_model_path");
}

TEST_CASE("reload scope reports the history and pre-roll privacy switches as live") {
    // Issue #141: given the hot flags (history_enabled, preroll_enabled,
    // preroll_ms), the three privacy switches must land on the live side, in
    // input order, and must NOT appear in the restart-only list - the exact
    // drift the hand-written line had (pre-roll listed restart-only, history
    // folded into a restart-only wildcard).
    const std::string line = FormatReloadScope(
        {"history_enabled", "keep_raw_in_history", "preroll_enabled", "preroll_ms",
         "min_hold_ms"},
        HotKeys({"history_enabled", "preroll_enabled", "preroll_ms"}));
    CHECK(line ==
          "config reloaded (live: history_enabled, preroll_enabled, preroll_ms); "
          "restart-only keys NOT applied: keep_raw_in_history, min_hold_ms");

    // A restart-only neighbour must never leak into the live list.
    const ScopeSegments segments = SplitScope(line);
    CHECK(segments.live ==
          std::set<std::string>{"history_enabled", "preroll_enabled", "preroll_ms"});
    CHECK(segments.restart_only ==
          std::set<std::string>{"keep_raw_in_history", "min_hold_ms"});
}

TEST_CASE("reload scope with the real schema keeps every key on its hot_apply side") {
    // The daemon passes SettingsStore::Schema() and Store().IsHotApply - the
    // same call shape as here. Whatever the flags say today, each key is
    // named exactly once, in the segment its flag selects.
    const std::string dir = TempDir("reloadscope");
    const std::string cfg = (std::filesystem::path(dir) / "config.json").string();
    SettingsStore store(cfg);

    std::vector<std::string> keys;
    for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
        keys.emplace_back(entry.key);
    }
    REQUIRE_FALSE(keys.empty());

    const std::string line = FormatReloadScope(
        keys, [&store](const std::string& key) { return store.IsHotApply(key); });
    const ScopeSegments segments = SplitScope(line);

    std::size_t live_count = 0;
    std::size_t restart_only_count = 0;
    for (const std::string& key : keys) {
        const bool in_live = segments.live.count(key) != 0;
        const bool in_restart_only = segments.restart_only.count(key) != 0;
        CHECK(in_live == store.IsHotApply(key));
        CHECK(in_restart_only != store.IsHotApply(key));
        // Exactly one segment names the key.
        CHECK((in_live || in_restart_only));
        live_count += in_live ? 1 : 0;
        restart_only_count += in_restart_only ? 1 : 0;
    }
    CHECK(live_count + restart_only_count == keys.size());
    CHECK(segments.live.size() == live_count);
    CHECK(segments.restart_only.size() == restart_only_count);

    // A genuinely restart-only key is reported under restart-only with the
    // real flags: the model path is only read at startup on both platforms.
    CHECK_FALSE(store.IsHotApply("whisper_model_path"));
    CHECK(segments.restart_only.count("whisper_model_path") == 1);
    CHECK(segments.live.count("whisper_model_path") == 0);

    // ...and a key that has been live since the hot_apply flag landed is on
    // the live side: the pause switch the reload pushes into the engine.
    CHECK(store.IsHotApply("dictation_enabled"));
    CHECK(segments.live.count("dictation_enabled") == 1);
    CHECK(segments.restart_only.count("dictation_enabled") == 0);

    // The privacy switches follow their flags: each is named exactly once,
    // on the side IsHotApply selects (hot after the #141 schema flip).
    for (const char* key : {"history_enabled", "preroll_enabled", "preroll_ms"}) {
        const bool hot = store.IsHotApply(key);
        CHECK((segments.live.count(key) != 0) == hot);
        CHECK((segments.restart_only.count(key) != 0) != hot);
    }
}

TEST_CASE("reload scope with no keys names no live keys and omits the restart-only list") {
    CHECK(FormatReloadScope({}, HotKeys({})) == "config reloaded (live: none)");
}

TEST_CASE("reload scope with only live keys omits the restart-only clause") {
    CHECK(FormatReloadScope({"a", "b"}, HotKeys({"a", "b"})) ==
          "config reloaded (live: a, b)");
}

TEST_CASE("reload scope with only restart-only keys says live none") {
    CHECK(FormatReloadScope({"x"}, HotKeys({})) ==
          "config reloaded (live: none); restart-only keys NOT applied: x");
}
