#include "core/SnippetStore.h"
#include "test_env.h"

#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::trunc);
    file << content;
}

}

TEST_CASE("whole utterance match with punctuation noise") {
    SnippetStore snippets;
    snippets.SetEntries({{"my email", "john@doe.example\njohn@work.example"}});
    CHECK(snippets.Expand("my email") == "john@doe.example\njohn@work.example");
    CHECK(snippets.Expand("My email.") == "john@doe.example\njohn@work.example");
    CHECK(snippets.Expand("my email?!") == "john@doe.example\njohn@work.example");
    CHECK(snippets.Expand("please send my email") == "please send my email");
}

TEST_CASE("contains mode replaces inline whole words") {
    SnippetStore snippets;
    snippets.SetEntries({{"my email", "john@doe.example"}});
    snippets.SetMode("contains");
    CHECK(snippets.Expand("send it to my email please") ==
          "send it to john@doe.example please");
    CHECK(snippets.Expand("the mymailbox account") == "the mymailbox account");
}

TEST_CASE("duplicate triggers last wins with a warning") {
    const std::string path = lwf_test::TempPath("lwf_snippets_dup.json");
    WriteFile(path,
              R"([{"trigger": "sig", "expansion": "first"},
                  {"trigger": "sig", "expansion": "second"}])");
    SnippetStore snippets;
    CHECK(snippets.Load(path));
    REQUIRE(snippets.Warnings().size() == 1);
    CHECK(snippets.Warnings()[0].find("duplicate") != std::string::npos);
    CHECK(snippets.Expand("sig") == "second");
}

TEST_CASE("overlong expansion is rejected") {
    const std::string path = lwf_test::TempPath("lwf_snippets_long.json");
    WriteFile(path, R"json([{"trigger": "big", "expansion": "x)json" +
                        std::string(4100, 'y') + R"json("}])json");
    SnippetStore snippets;
    CHECK(snippets.Load(path));
    REQUIRE(snippets.Warnings().size() == 1);
    CHECK(snippets.Warnings()[0].find("4000") != std::string::npos);
    CHECK(snippets.Entries().empty());
    CHECK(snippets.Expand("big") == "big");
}

TEST_CASE("missing or broken file leaves store unloaded") {
    SnippetStore snippets;
    CHECK_FALSE(snippets.Load(lwf_test::TempPath("lwf_snippets_missing.json")));
    WriteFile(lwf_test::TempPath("lwf_snippets_bad.json"), "not json");
    CHECK_FALSE(snippets.Load(lwf_test::TempPath("lwf_snippets_bad.json")));
    CHECK(snippets.Expand("anything") == "anything");
}

TEST_CASE("malformed snippet entries with non-string values are skipped") {
    // R02-1 regression: contains() does not check the JSON type, so a
    // non-string trigger/expansion used to throw type_error out of Load()
    // and take the daemon down at startup.
    const std::string path = lwf_test::TempPath("lwf_snippets_malformed.json");
    WriteFile(path,
              R"([{"trigger": 123, "expansion": "numbers are not triggers"},
                  {"trigger": "good", "expansion": 45},
                  {"trigger": "valid", "expansion": "works"}])");
    SnippetStore snippets;
    CHECK(snippets.Load(path));
    REQUIRE(snippets.Entries().size() == 1);
    CHECK(snippets.Entries()[0].trigger == "valid");
    CHECK(snippets.Entries()[0].expansion == "works");
    CHECK(snippets.Expand("valid") == "works");
    CHECK(snippets.Expand("good") == "good");
    bool warned = false;
    for (const std::string& warning : snippets.Warnings()) {
        if (warning.find("non-string") != std::string::npos) {
            warned = true;
        }
    }
    CHECK(warned);
}
