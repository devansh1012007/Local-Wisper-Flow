#include <doctest/doctest.h>
#include "test_env.h"

#include "core/AppContextResolver.h"
#include "core/DictationCleanup.h"
#include "core/IActiveWindow.h"
#include "os/ActiveWindow.h"
#include "os/LinuxAppProfiles.h"
#include "os/LinuxTextInjector.h"
#include "Fakes.h"

#include <fstream>
#include <string>

namespace {

using namespace lwf::linuxprofiles;

class FakeActiveWindow final : public IActiveWindow {
public:
    ActiveWindowInfo info;
    ActiveWindowInfo Get() override { return info; }
};

void WriteProfiles(const std::string& path) {
    std::ofstream file(path, std::ios::trunc);
    file << R"json({
        "rules": [
            {"match": {"process": "kitty"}, "profile": "terminal"},
            {"match": {"process": "Gnome-terminal"}, "profile": "terminal"},
            {"match": {"process": "slack"}, "profile": "chat"}
        ],
        "profiles": {
            "terminal": {"paste_chord": "ctrl+shift+v", "newline_policy": "join", "use_llm": false},
            "chat": {"prompt_addendum": "This is a casual chat message.", "casual": true,
                     "trailing_period": false}
        }
    })json";
}

}  // namespace

TEST_CASE("the window class is formatted as instance and class, either of which may be absent") {
    CHECK(FormatWindowClass("gnome-terminal-server", "Gnome-terminal") ==
          "gnome-terminal-server Gnome-terminal");
    CHECK(FormatWindowClass("", "Firefox") == "Firefox");
    CHECK(FormatWindowClass("code", "") == "code");
    CHECK(FormatWindowClass("", "").empty());
}

TEST_CASE("the active profile matches a rule by class or by instance and falls back to default (issue #87)") {
    const std::string path = lwf_test::TempPath("lwf_linux_app_profiles.json");
    WriteProfiles(path);
    AppContextResolver resolver;
    REQUIRE(resolver.Load(path));

    FakeActiveWindow active;
    active.info.process_name = "kitty kitty";
    CHECK(ResolveActiveProfile(resolver, active).name == "terminal");
    active.info.process_name = "gnome-terminal-server Gnome-terminal";
    CHECK(ResolveActiveProfile(resolver, active).name == "terminal");
    active.info.process_name = "slack Slack";
    CHECK(ResolveActiveProfile(resolver, active).name == "chat");
    // No rule names this window: the default profile.
    active.info.process_name = "firefox Firefox";
    CHECK(ResolveActiveProfile(resolver, active).name == "default");
    // An unknown window (no display, Wayland, no WM_CLASS) is the default
    // profile too, so those sessions keep the pre-profile behavior.
    active.info.process_name.clear();
    CHECK(ResolveActiveProfile(resolver, active).name == "default");
}

TEST_CASE("injection options follow the profile: a file profile's chord, the newline policy of any profile") {
    AppProfile terminal;
    terminal.name = "terminal";
    terminal.paste_chord = "ctrl+shift+v";
    terminal.newline_policy = "join";

    auto options = InjectionOptionsFor(terminal, true);
    CHECK(options.paste_chord == "ctrl+shift+v");
    CHECK(options.join_lines);

    // The built-in profiles' chords are Windows defaults and stay unused on
    // Linux; their newline policy still applies.
    options = InjectionOptionsFor(terminal, false);
    CHECK(options.paste_chord.empty());
    CHECK(options.join_lines);

    // A rule-selected profile with the default chord is honored (it beats
    // the terminal heuristic when the user says so).
    AppProfile chat;
    chat.name = "chat";
    options = InjectionOptionsFor(chat, true);
    CHECK(options.paste_chord == "ctrl+v");
    CHECK_FALSE(options.join_lines);

    // The default profile never overrides the injector's own chord, but its
    // newline policy is the user's global choice.
    AppProfile global;
    global.name = "default";
    global.paste_chord = "ctrl+shift+v";
    global.newline_policy = "join";
    options = InjectionOptionsFor(global, true);
    CHECK(options.paste_chord.empty());
    CHECK(options.join_lines);

    // The resolver's fallback profile (nothing loaded) changes nothing.
    options = InjectionOptionsFor(AppProfile{}, true);
    CHECK(options.paste_chord.empty());
    CHECK_FALSE(options.join_lines);
}

TEST_CASE("cleanup context carries the profile instructions before the text and honors use_llm") {
    AppContextResolver resolver;
    resolver.UseBuiltInProfiles();

    CleanupContext chat = CleanupContextFor(resolver.ProfileByName("chat"));
    CHECK(chat.use_llm);
    CHECK(chat.prompt_addendum.find("This is a casual chat message.") == 0);
    CHECK(chat.prompt_addendum.find("Do not add a trailing period.") != std::string::npos);
    CHECK(chat.prompt_addendum.find("\n") != std::string::npos);  // the code/casual lines ride along

    CleanupContext code = CleanupContextFor(resolver.ProfileByName("code"));
    CHECK(code.use_llm);
    CHECK(code.prompt_addendum.find("No auto-capitalization. No trailing period.") !=
          std::string::npos);

    CHECK(CleanupContextFor(resolver.ProfileByName("default")).prompt_addendum.empty());

    AppProfile no_llm;
    no_llm.name = "terminal";
    no_llm.use_llm = false;
    CHECK_FALSE(CleanupContextFor(no_llm).use_llm);
}

TEST_CASE("the cleanup prompt follows the active window's profile and never carries the title (issue #87)") {
    const std::string path = lwf_test::TempPath("lwf_linux_app_profiles_cleanup.json");
    WriteProfiles(path);
    AppContextResolver resolver;
    REQUIRE(resolver.Load(path));
    FakeActiveWindow active;
    active.info.process_name = "slack Slack";
    active.info.window_title = "TOP SECRET CHANNEL";

    lwf_test::ScriptedLlm llm;
    llm.reply = "one two three four five";
    DictationCleanup cleanup(&llm);
    cleanup.SetContextSource([&resolver, &active] {
        return CleanupContextFor(ResolveActiveProfile(resolver, active));
    });
    CHECK(cleanup.Process("one two three four five") == "one two three four five");
    CHECK(llm.last_prompt.find("This is a casual chat message.") != std::string::npos);
    CHECK(llm.last_prompt.find("Keep the tone casual.") != std::string::npos);
    CHECK(llm.last_prompt.find("TOP SECRET") == std::string::npos);

    // A terminal profile with use_llm off skips the model for that window.
    const int calls_before = llm.call_count;
    active.info.process_name = "kitty kitty";
    CHECK(cleanup.Process("one two three four five") == "one two three four five");
    CHECK(llm.call_count == calls_before);
}
