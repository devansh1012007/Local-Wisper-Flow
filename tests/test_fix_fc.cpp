// Post-fix wave, cluster FC (text stores) — pins for the W02 core-store
// findings: W02-1 (Enforce rewrite loop), W02-3 (corrupt-file contract),
// W02-4 (DictionaryStore .bak refresh), W02-6 (v2 dictionary shape),
// W02-7 (shared word-boundary rule). Read tests/test_dictionary.cpp /
// test_snippets.cpp / test_transformstore.cpp for the mirrored style.

#include "core/DictionaryStore.h"
#include "core/Log.h"
#include "core/PersonalDictionary.h"
#include "core/SnippetStore.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

// kink 9: temp paths derive from temp_directory_path(); the dir is pid-
// scoped (same pattern as test_singleinstance.cpp / test_report_redaction.cpp)
// so parallel test processes never share fixtures.
int TestPid() {
#ifdef _WIN32
    return _getpid();
#else
    return ::getpid();
#endif
}

std::filesystem::path TestDir(const char* name) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("lwf_fix_fc_" + std::to_string(TestPid()) + "_" + name);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::trunc);
    file << content;
}

std::string ReadFile(const std::string& path) {
    std::ifstream file(path);
    return std::string(std::istreambuf_iterator<char>(file),
                       std::istreambuf_iterator<char>());
}

// The stores signal load problems through lwf::Log::Warning; the ring buffer
// behind RecentLines keeps the last 512 lines process-wide, so the warnings
// emitted inside a case are always inside the last 64.
bool Logged(const std::string& needle) {
    for (const std::string& line : lwf::Log::RecentLines(64)) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// W02-1 — self-containing replacement pairs
// ---------------------------------------------------------------------------

TEST_CASE("W02-1: self-containing replacement pair is rejected at load with a warning") {
    const std::filesystem::path dir = TestDir("w021load");
    const std::string path = (dir / "dictionary.json").string();
    // "wisper flow" contains "wisper" as a whole word: the exact pair
    // DictionaryStore::Add already rejects ("replacement cannot contain the
    // phrase"). Hand-edited dictionary.json used to carry it straight into
    // Enforce.
    WriteFile(path,
              R"({"words": ["Kubernetes"],
                  "replacements": [{"from": "wisper", "to": "wisper flow"},
                                    {"from": "gihub", "to": "GitHub"}]})");
    PersonalDictionary dict;
    REQUIRE(dict.Load(path));
    REQUIRE(dict.Replacements().size() == 1);
    CHECK(dict.Replacements()[0].first == "gihub");
    CHECK(Logged("personal dictionary: replacement 'wisper flow' cannot contain the "
                 "phrase 'wisper'"));
    // The healthy pair still enforces after the bad one was skipped.
    CHECK(dict.Enforce("push to gihub now", false) == "push to GitHub now");

    // The same rule applies to pairs parsed from the v2 shape.
    const std::string v2_path = (dir / "v2.json").string();
    WriteFile(v2_path,
              R"({"schema_version": 2, "entries": [)"
              R"({"id": 1, "phrase": "wisper", "replacement": "wisper flow"}, )"
              R"({"id": 2, "phrase": "gihub", "replacement": "GitHub"}]})");
    PersonalDictionary v2;
    REQUIRE(v2.Load(v2_path));
    REQUIRE(v2.Replacements().size() == 1);
    CHECK(v2.Replacements()[0].first == "gihub");
}

TEST_CASE("W02-1: Enforce terminates on a self-containing pair injected past load") {
    PersonalDictionary dict;
    // SetReplacements is the raw seam (the GUI live-edit path) - it bypasses
    // the load-time validation on purpose, so Enforce itself must stay safe.
    // Before the fix this exact input grew the string forever
    // ("wisper" -> "wisper flow" -> "wisper flow flow" -> ...) with unbounded
    // memory and a permanently hung engine thread.
    dict.SetReplacements({{"wisper", "wisper flow"}});
    const std::string out = dict.Enforce("i use wisper daily", false);
    CHECK(out.size() < 64);  // bounded: the rewrite loop must end
    CHECK(out == "i use wisper flow daily");
    // Every original occurrence is rewritten exactly once.
    CHECK(dict.Enforce("wisper wisper", false) == "wisper flow wisper flow");
    // A benign pair keeps its old behavior (whole-word, case-insensitive).
    dict.SetReplacements({{"gihub", "GitHub"}});
    CHECK(dict.Enforce("push to gihub and Gihub now", false) ==
          "push to GitHub and GitHub now");
    CHECK(dict.Enforce("the gihubrepo stays", false) == "the gihubrepo stays");
}

// ---------------------------------------------------------------------------
// W02-3 — corrupt-file contract for the daemon's two live stores
// ---------------------------------------------------------------------------

TEST_CASE("W02-3: corrupt dictionary.json is quarantined, warned and the store works") {
    const std::filesystem::path dir = TestDir("w023dict");
    const std::string path = (dir / "dictionary.json").string();
    WriteFile(path, R"({"words": ["Kubernetes")");  // truncated JSON
    PersonalDictionary dict;
    CHECK_FALSE(dict.Load(path));
    CHECK(std::filesystem::exists(path + ".bad"));
    CHECK_FALSE(std::filesystem::exists(path));
    // The user's data is preserved in the quarantine for manual recovery.
    CHECK(ReadFile(path + ".bad").find("Kubernetes") != std::string::npos);
    // Empty but usable: enforcement is a safe no-op, the prompt is empty.
    CHECK(dict.Words().empty());
    CHECK(dict.Replacements().empty());
    CHECK_FALSE(dict.Loaded());
    CHECK(dict.Enforce("anything at all", true) == "anything at all");
    CHECK(dict.InitialPrompt().empty());
    CHECK(Logged("personal dictionary: corrupt file renamed to .bad"));
}

TEST_CASE("W02-3: unsupported dictionary.json is quarantined like DictionaryStore does") {
    const std::filesystem::path dir = TestDir("w023dict2");
    const std::string path = (dir / "dictionary.json").string();
    WriteFile(path, R"("just a json string")");  // parses, but no known shape
    PersonalDictionary dict;
    CHECK_FALSE(dict.Load(path));
    CHECK(std::filesystem::exists(path + ".bad"));
    CHECK(dict.Enforce("anything", true) == "anything");
    CHECK(Logged("personal dictionary: unsupported file renamed to .bad"));
}

TEST_CASE("W02-3: corrupt snippets.json is quarantined, warned and the store works") {
    const std::filesystem::path dir = TestDir("w023snip");
    const std::string path = (dir / "snippets.json").string();
    WriteFile(path, R"([{"trigger": "sig", "expansion": "sign")");  // truncated
    SnippetStore snippets;
    CHECK_FALSE(snippets.Load(path));
    CHECK(std::filesystem::exists(path + ".bad"));
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK(ReadFile(path + ".bad").find("sig") != std::string::npos);
    CHECK(snippets.Entries().empty());
    CHECK_FALSE(snippets.Loaded());
    CHECK(snippets.Expand("anything") == "anything");
    REQUIRE(!snippets.Warnings().empty());
    CHECK(snippets.Warnings()[0].find("corrupt file renamed to .bad") !=
          std::string::npos);
    CHECK(Logged("snippets: corrupt file renamed to .bad"));
}

TEST_CASE("W02-3: an intact file still loads after the contract change") {
    const std::filesystem::path dir = TestDir("w023good");
    const std::string path = (dir / "snippets.json").string();
    WriteFile(path, R"([{"trigger": "sig", "expansion": "signed"}])");
    SnippetStore snippets;
    REQUIRE(snippets.Load(path));
    CHECK(snippets.Entries().size() == 1);
    CHECK(snippets.Expand("sig") == "signed");
    CHECK_FALSE(std::filesystem::exists(path + ".bad"));
}

// ---------------------------------------------------------------------------
// W02-4 — DictionaryStore's .bak really is from the last save
// ---------------------------------------------------------------------------

TEST_CASE("W02-4: after two saves the .bak equals the first save's content") {
    const std::filesystem::path dir = TestDir("w024bak");
    const std::string path = (dir / "dictionary.json").string();
    DictionaryStore store(path);
    REQUIRE(store.Load());  // seeds the "btw" entry
    std::string error;
    REQUIRE(store.Add("gihub", "GitHub", &error));
    REQUIRE(store.Save());  // save #1: no previous primary, no .bak yet
    const std::string first = ReadFile(path);
    REQUIRE(first.find("gihub") != std::string::npos);

    REQUIRE(store.Add("kubernets", "Kubernetes", &error));
    REQUIRE(store.Save());  // save #2 refreshes the .bak from save #1
    const std::string second = ReadFile(path);
    REQUIRE(second.find("kubernets") != std::string::npos);

    REQUIRE(std::filesystem::exists(path + ".bak"));
    CHECK(ReadFile(path + ".bak") == first);
    CHECK(ReadFile(path + ".bak").find("kubernets") == std::string::npos);

    // Consequence: a corrupt primary restores the LAST save, not a stale
    // pre-migration file (and not an empty store).
    WriteFile(path, "{ this is not json !!!");
    DictionaryStore restored(path);
    REQUIRE(restored.Load());
    CHECK(restored.Entries().size() == 2);  // "btw" + "gihub"
    bool saw_kubernets = false;
    for (const DictionaryStore::Entry& entry : restored.Entries()) {
        if (entry.phrase == "kubernets") {
            saw_kubernets = true;
        }
    }
    CHECK_FALSE(saw_kubernets);
    CHECK(std::filesystem::exists(path + ".bad"));
}

// ---------------------------------------------------------------------------
// W02-6 — PersonalDictionary reads both dictionary.json shapes
// ---------------------------------------------------------------------------

TEST_CASE("W02-6: v2 dictionary.json loads all entries into the live reader") {
    const std::filesystem::path dir = TestDir("w026v2");
    // The exact shape DictionaryStore::Save writes.
    const std::string v2_path = (dir / "v2.json").string();
    WriteFile(v2_path,
              R"({"schema_version": 2, "entries": [)"
              R"({"id": 1, "phrase": "gihub", "replacement": "GitHub", "starred": false, )"
              R"("source": "manual", "usage_count": 0, "created_at": 1, "updated_at": 1}, )"
              R"({"id": 2, "phrase": "Kubernetes", "starred": true, "source": "manual", )"
              R"("usage_count": 0, "created_at": 1, "updated_at": 1}]})");
    PersonalDictionary dict;
    REQUIRE(dict.Load(v2_path));
    CHECK(dict.Loaded());
    REQUIRE(dict.Replacements().size() == 1);
    CHECK(dict.Replacements()[0].first == "gihub");
    CHECK(dict.Replacements()[0].second == "GitHub");
    REQUIRE(dict.Words().size() == 1);
    CHECK(dict.Words()[0] == "Kubernetes");
    // Dictionary enforcement is live on a v2 file (used to no-op silently).
    CHECK(dict.Enforce("push to gihub now", false) == "push to GitHub now");

    // Round-trip: what DictionaryStore saves, PersonalDictionary reads.
    const std::string rt_path = (dir / "rt.json").string();
    DictionaryStore writer(rt_path);
    REQUIRE(writer.Load());
    std::string error;
    REQUIRE(writer.Add("js", "JavaScript", &error));
    REQUIRE(writer.Add("postgres", "", &error));  // glossary-only entry
    REQUIRE(writer.Save());
    PersonalDictionary live;
    REQUIRE(live.Load(rt_path));
    // The seed entry "btw" carries its own replacement; "js" is the added
    // pair, "postgres" the glossary-only entry.
    REQUIRE(live.Replacements().size() == 2);
    CHECK(live.Replacements()[0].first == "btw");
    CHECK(live.Replacements()[0].second == "by the way");
    CHECK(live.Replacements()[1].first == "js");
    REQUIRE(live.Words().size() == 1);
    CHECK(live.Words()[0] == "postgres");
    CHECK(live.Enforce("i said js", false) == "i said JavaScript");
}

TEST_CASE("W02-6: legacy dictionary shapes still load") {
    const std::filesystem::path dir = TestDir("w026legacy");
    const std::string map_path = (dir / "map.json").string();
    WriteFile(map_path,
              R"({"words": ["Docker"], "replacements": [{"from": "gihub", "to": "GitHub"}]})");
    PersonalDictionary legacy;
    REQUIRE(legacy.Load(map_path));
    CHECK(legacy.Words().size() == 1);
    REQUIRE(legacy.Replacements().size() == 1);
    CHECK(legacy.Enforce("push to gihub now", false) == "push to GitHub now");

    const std::string array_path = (dir / "array.json").string();
    WriteFile(array_path, R"(["Docker", "Kubernetes"])");
    PersonalDictionary bare_array;
    REQUIRE(bare_array.Load(array_path));
    CHECK(bare_array.Words().size() == 2);
    CHECK(bare_array.Replacements().empty());
}

// ---------------------------------------------------------------------------
// W02-7 — one word-boundary rule across snippet and dictionary matching
// ---------------------------------------------------------------------------

TEST_CASE("W02-7: ASCII triggers expand next to CJK and emoji in contains mode") {
    SnippetStore snippets;
    snippets.SetEntries({{"sig", "[S]"}});
    snippets.SetMode("contains");
    // Non-ASCII neighbors are boundaries now: these never expanded before.
    // 你好sig / sig你好
    CHECK(snippets.Expand("\xE4\xBD\xA0\xE5\xA5\xBDsig") == "\xE4\xBD\xA0\xE5\xA5\xBD[S]");
    CHECK(snippets.Expand("sig\xE4\xBD\xA0\xE5\xA5\xBD") == "[S]\xE4\xBD\xA0\xE5\xA5\xBD");
    // 🎉sig / sig🎉
    CHECK(snippets.Expand("\xF0\x9F\x8E\x89sig") == "\xF0\x9F\x8E\x89[S]");
    CHECK(snippets.Expand("sig\xF0\x9F\x8E\x89") == "[S]\xF0\x9F\x8E\x89");
    // An ASCII letter/digit neighbor still glues the trigger.
    CHECK(snippets.Expand("xsig") == "xsig");
    CHECK(snippets.Expand("sigx") == "sigx");
    CHECK(snippets.Expand("7sig") == "7sig");
    // Plain ASCII expansion keeps working.
    CHECK(snippets.Expand("the sig here") == "the [S] here");
}

TEST_CASE("W02-7: every store gives the same boundary verdict for the same neighbor") {
    struct NeighborCase {
        const char* name;
        std::string neighbor;  // byte(s) placed directly next to the phrase
        bool word_char;        // true: glues the phrase (no whole-word match)
    };
    const NeighborCase cases[] = {
        {"cjk", "\xE4\xBD\xA0\xE5\xA5\xBD", false},   // 你好
        {"emoji", "\xF0\x9F\x8E\x89", false},         // 🎉
        {"ascii letter", "x", true},
        {"ascii digit", "7", true},
        {"space", " ", false},
        {"punctuation", ".", false},
    };
    const std::filesystem::path dir = TestDir("w027agree");

    for (const NeighborCase& c : cases) {
        CAPTURE(c.name);

        // PersonalDictionary verdict: Enforce rewrites the phrase iff it
        // counts as a whole word next to the neighbor.
        PersonalDictionary dict;
        dict.SetReplacements({{"sig", "REPLACED"}});
        const bool dict_left = dict.Enforce(c.neighbor + "sig", false) != c.neighbor + "sig";
        const bool dict_right = dict.Enforce("sig" + c.neighbor, false) != "sig" + c.neighbor;

        // SnippetStore verdict: a contains-mode trigger expands iff it
        // counts as a whole word next to the neighbor.
        SnippetStore snippets;
        snippets.SetEntries({{"sig", "[S]"}});
        snippets.SetMode("contains");
        const bool snippet_left =
            snippets.Expand(c.neighbor + "sig") != c.neighbor + "sig";
        const bool snippet_right =
            snippets.Expand("sig" + c.neighbor) != "sig" + c.neighbor;

        // DictionaryStore verdict: Add rejects a replacement that contains
        // the phrase as a whole word ("replacement cannot contain the
        // phrase", ContainsWholeWord). The fillers defeat Add's trimming so
        // the neighbor, not a trimmed edge, is what the matcher sees.
        DictionaryStore probe_left((dir / "probe_left.json").string());
        std::string error_left = "sentinel";
        const bool add_left_rejected =
            !probe_left.Add("sig", "q" + c.neighbor + "sig", &error_left);
        DictionaryStore probe_right((dir / "probe_right.json").string());
        std::string error_right = "sentinel";
        const bool add_right_rejected =
            !probe_right.Add("sig", "sig" + c.neighbor + "q", &error_right);
        if (add_left_rejected) {
            CHECK(error_left == "replacement cannot contain the phrase");
        }
        if (add_right_rejected) {
            CHECK(error_right == "replacement cannot contain the phrase");
        }

        // All three stores agree, on both sides of the phrase.
        CHECK(dict_left == snippet_left);
        CHECK(dict_right == snippet_right);
        CHECK(dict_left == add_left_rejected);
        CHECK(dict_right == add_right_rejected);
        // ... and the agreed verdict matches the documented rule: a word
        // character glues the phrase (no match), anything else is a boundary.
        CHECK(dict_left == !c.word_char);
        CHECK(dict_right == !c.word_char);
    }
}
