#include "Fakes.h"
#include "test_env.h"

#include "core/AppContextResolver.h"
#include "core/DictationCleanup.h"
#include "core/TextPipeline.h"

#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

using namespace lwf_test;

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::trunc);
    file << content;
}

}

TEST_CASE("newline policy loads keep and join and warns on an unknown value (issue #87)") {
    const std::string path = lwf_test::TempPath("lwf_app_profiles_newline.json");
    WriteFile(path, R"json({
        "rules": [
            {"match": {"process": "kitty"}, "profile": "terminal"},
            {"match": {"process": "slack"}, "profile": "chat"}
        ],
        "profiles": {
            "terminal": {"newline_policy": "join", "use_llm": false},
            "chat": {"newline_policy": "drop"},
            "notes": {"prompt_addendum": "notes"}
        }
    })json");
    AppContextResolver resolver;
    REQUIRE(resolver.Load(path));
    REQUIRE(resolver.Warnings().size() == 1);
    CHECK(resolver.Warnings()[0].find("newline_policy") != std::string::npos);
    CHECK(resolver.Warnings()[0].find("'drop'") != std::string::npos);

    CHECK(resolver.Resolve("kitty Kitty", "").newline_policy == "join");
    CHECK(resolver.Resolve("kitty Kitty", "").use_llm == false);
    // An unknown value falls back to keep; an absent field defaults to keep.
    CHECK(resolver.Resolve("slack Slack", "").newline_policy == "keep");
    CHECK(resolver.ProfileByName("notes").newline_policy == "keep");
    CHECK(resolver.ProfileByName("default").newline_policy == "keep");

    // The built-in profiles deliver line breaks as text everywhere.
    AppContextResolver built_in;
    built_in.UseBuiltInProfiles();
    CHECK(built_in.Resolve("Slack", "").newline_policy == "keep");
    CHECK(built_in.Resolve("Code", "").newline_policy == "keep");
}

// Issue #87: the resolver records whether the user wrote a profile's
// paste_chord. A profile that omits it has no chord preference: the field
// keeps its struct default (Windows presses it, as before), while a platform
// with a better default of its own (the Linux injector's terminal-aware
// chord) can tell "not written" from "written as ctrl+v".
TEST_CASE("a written paste chord is explicit and an omitted one is not (issue #87)") {
    const std::string path = lwf_test::TempPath("lwf_app_profiles_chord.json");
    WriteFile(path, R"json({
        "profiles": {
            "explicit_v": {"paste_chord": "ctrl+v"},
            "explicit_shift": {"paste_chord": "ctrl+shift+v"},
            "plain": {"newline_policy": "join"},
            "wrong_type": {"paste_chord": 5},
            "empty_chord": {"paste_chord": ""}
        }
    })json");
    AppContextResolver resolver;
    REQUIRE(resolver.Load(path));

    CHECK(resolver.ProfileByName("explicit_v").paste_chord_explicit);
    CHECK(resolver.ProfileByName("explicit_v").paste_chord == "ctrl+v");
    CHECK(resolver.ProfileByName("explicit_shift").paste_chord_explicit);
    CHECK(resolver.ProfileByName("explicit_shift").paste_chord == "ctrl+shift+v");
    CHECK(resolver.ProfileByName("empty_chord").paste_chord_explicit);

    // Omitted: the field keeps its default and the flag stays false.
    CHECK_FALSE(resolver.ProfileByName("plain").paste_chord_explicit);
    CHECK(resolver.ProfileByName("plain").paste_chord == "ctrl+v");
    CHECK(resolver.ProfileByName("plain").newline_policy == "join");
    // A non-string value is ignored like the sibling fields: not a preference.
    CHECK_FALSE(resolver.ProfileByName("wrong_type").paste_chord_explicit);
    CHECK(resolver.ProfileByName("wrong_type").paste_chord == "ctrl+v");
    // The synthesized default profile was never written by the user.
    CHECK_FALSE(resolver.ProfileByName("default").paste_chord_explicit);

    // The built-in profiles are unchanged: their chords are the Windows
    // defaults and were not written by the user.
    AppContextResolver built_in;
    built_in.UseBuiltInProfiles();
    CHECK_FALSE(built_in.ProfileByName("code").paste_chord_explicit);
    CHECK(built_in.ProfileByName("code").paste_chord == "ctrl+shift+v");
    CHECK_FALSE(built_in.ProfileByName("chat").paste_chord_explicit);
    CHECK(built_in.ProfileByName("chat").paste_chord == "ctrl+v");
}

TEST_CASE("built-in profiles resolve by precedence") {
    AppContextResolver resolver;
    resolver.UseBuiltInProfiles();
    CHECK(resolver.Loaded());

    CHECK(resolver.Resolve("Slack.exe", "").name == "chat");
    CHECK(resolver.Resolve("chrome.exe", "Slack | general").name == "chat");
    CHECK(resolver.Resolve("Code.exe", "main.cpp").name == "code");
    CHECK(resolver.Resolve("OUTLOOK.EXE", "Inbox").name == "email");
    CHECK(resolver.Resolve("chrome.exe", "Gmail - Compose").name == "email");
    CHECK(resolver.Resolve("explorer.exe", "File Explorer").name == "default");
}

TEST_CASE("custom rules take precedence over later ones and invalid regex disables") {
    const std::string path = lwf_test::TempPath("lwf_app_profiles.json");
    WriteFile(path, R"json({
        "rules": [
            {"match": {"process": "code\\.exe", "title_contains": "REVIEW"}, "profile": "notes"},
            {"match": {"process": "code\\.exe"}, "profile": "code"},
            {"match": {"process": "([unclosed"}, "profile": "chat"}
        ],
        "profiles": {
            "notes": {"prompt_addendum": "review notes", "use_llm": true},
            "code": {"prompt_addendum": "code mode", "trailing_period": false},
            "chat": {"prompt_addendum": "chat mode"}
        }
    })json");
    AppContextResolver resolver;
    CHECK(resolver.Load(path));
    REQUIRE(resolver.Warnings().size() == 1);
    CHECK(resolver.Warnings()[0].find("invalid process regex") != std::string::npos);

    CHECK(resolver.Resolve("code.exe", "PR REVIEW").name == "notes");
    CHECK(resolver.Resolve("code.exe", "main.cpp").name == "code");
    CHECK(resolver.Resolve("notepad.exe", "x").name == "default");
    CHECK(resolver.ProfileByName("chat").prompt_addendum == "chat mode");
}

TEST_CASE("prompt composition appends the profile addendum only") {
    AppProfile chat;
    chat.name = "chat";
    chat.prompt_addendum = "This is a casual chat message.";
    chat.casual = true;
    chat.trailing_period = false;
    const std::string base = "Fix grammar of the dictated text.";
    const std::string composed = AppContextResolver::BuildCleanupPrompt(base, chat);
    CHECK(composed.find(base) == 0);
    CHECK(composed.find("casual chat message") != std::string::npos);
    CHECK(composed.find("Do not add a trailing period") != std::string::npos);

    AppProfile code;
    code.name = "code";
    const std::string code_prompt = AppContextResolver::BuildCleanupPrompt(base, code);
    CHECK(code_prompt.find("No auto-capitalization") != std::string::npos);
}

TEST_CASE("resolver output never contains the window title") {
    AppContextResolver resolver;
    resolver.UseBuiltInProfiles();
    const AppProfile& profile = resolver.Resolve("slack.exe", "TOP SECRET PROJECT CHANNEL");
    const std::string prompt =
        AppContextResolver::BuildCleanupPrompt("base prompt", profile);
    CHECK(prompt.find("TOP SECRET") == std::string::npos);
    CHECK(prompt.find("slack.exe") == std::string::npos);
}

TEST_CASE("cleanup prompt passes through profile addendum without title leakage") {
    ScriptedLlm llm;
    DictationCleanup cleanup(&llm);
    TextPipeline pipeline(cleanup);
    AppContextResolver resolver;
    resolver.UseBuiltInProfiles();
    const AppProfile& profile = resolver.Resolve("Code.exe", "SECRETKEYS.TXT - editor");
    cleanup.SetPromptAddendum(AppContextResolver::BuildCleanupPrompt("base", profile).substr(4));
    (void)pipeline.Process("one two three four five");
    CHECK(llm.last_prompt.find("SECRETKEYS") == std::string::npos);
    CHECK(llm.last_prompt.find("No auto-capitalization") != std::string::npos);
}
