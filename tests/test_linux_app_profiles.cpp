#include <doctest/doctest.h>
#include "test_env.h"

#include "core/AppContextResolver.h"
#include "core/DictationCleanup.h"
#include "core/IActiveWindow.h"
#include "core/Log.h"
#include "os/ActiveWindow.h"
#include "os/LinuxAppProfiles.h"
#include "os/LinuxTextInjector.h"
#include "Fakes.h"

#include <fstream>
#include <set>
#include <string>

namespace {

using namespace lwf::linuxprofiles;

// The lines logged after the most recent <sentinel> line.
std::vector<std::string> LinesAfter(const std::string& sentinel) {
    const std::vector<std::string> lines = lwf::Log::RecentLines(256);
    std::size_t start = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find(sentinel) != std::string::npos) {
            start = i + 1;
        }
    }
    return std::vector<std::string>(lines.begin() + static_cast<std::ptrdiff_t>(start), lines.end());
}

std::size_t CountContaining(const std::vector<std::string>& lines, const std::string& needle) {
    std::size_t count = 0;
    for (const std::string& line : lines) {
        if (line.find(needle) != std::string::npos) {
            ++count;
        }
    }
    return count;
}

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

// The log level is process-wide. Log exposes no getter (core is
// change-averse), so the restore target is the level the suite starts with
// and every other case leaves it at: Info, Log::State's default. The guard
// keeps a case that needs a specific level from deciding it for the cases
// that run after it.
class ScopedLogLevel {
public:
    explicit ScopedLogLevel(lwf::LogLevel level) { lwf::Log::SetLevel(level); }
    ~ScopedLogLevel() { lwf::Log::SetLevel(lwf::LogLevel::Info); }
    ScopedLogLevel(const ScopedLogLevel&) = delete;
    ScopedLogLevel& operator=(const ScopedLogLevel&) = delete;
};

}  // namespace

TEST_CASE("an unknown paste chord is reported once per profile and never without a chord (issue #87)") {
    std::set<std::string> warned;
    AppProfile terminal;
    terminal.name = "terminal";
    terminal.paste_chord = "shift+insert";
    terminal.paste_chord_explicit = true;
    const auto options = InjectionOptionsFor(terminal, true);

    // The first dictation into the profile reports the chord, the profile
    // and the fallback; the next dictations into it say nothing.
    const std::string warning = UnknownChordWarning(terminal, options, warned);
    CHECK(warning.find("profile 'terminal'") != std::string::npos);
    CHECK(warning.find("paste chord 'shift+insert'") != std::string::npos);
    CHECK(warning.find("default paste chord") != std::string::npos);
    CHECK(UnknownChordWarning(terminal, options, warned).empty());
    CHECK(UnknownChordWarning(terminal, options, warned).empty());

    // Another profile with the same chord gets its own line; a usable chord
    // gets none.
    AppProfile other;
    other.name = "other";
    other.paste_chord = "shift+insert";
    other.paste_chord_explicit = true;
    CHECK_FALSE(UnknownChordWarning(other, InjectionOptionsFor(other, true), warned).empty());
    AppProfile fine;
    fine.name = "fine";
    fine.paste_chord = "ctrl+shift+v";
    fine.paste_chord_explicit = true;
    CHECK(UnknownChordWarning(fine, InjectionOptionsFor(fine, true), warned).empty());
    CHECK(warned.size() == 2);

    // An unreadable window (Wayland, headless, no WM_CLASS) resolves to the
    // default profile, which passes no chord: nothing is logged there, even
    // though its struct-default chord would parse.
    AppContextResolver resolver;
    resolver.UseBuiltInProfiles();
    FakeActiveWindow unknown;
    const AppProfile& fallback = ResolveActiveProfile(resolver, unknown);
    CHECK(fallback.name == "default");
    CHECK(UnknownChordWarning(fallback, InjectionOptionsFor(fallback, true), warned).empty());
    CHECK(warned.size() == 2);

    // The chord is the user's own text: the line cuts it (32 characters)
    // instead of repeating it whole.
    AppProfile long_chord;
    long_chord.name = "long";
    long_chord.paste_chord = std::string(500, 'x') + "+v";
    long_chord.paste_chord_explicit = true;
    const std::string bounded = UnknownChordWarning(long_chord, InjectionOptionsFor(long_chord, true), warned);
    CHECK_FALSE(bounded.empty());
    CHECK(bounded.find(std::string(40, 'x')) == std::string::npos);
    CHECK(bounded.find(std::string(32, 'x') + "...") != std::string::npos);
    CHECK(bounded.size() < 400);
}

// True when every byte >= 0x80 of <text> belongs to a complete UTF-8
// sequence (a lead byte followed by the continuation bytes it announces).
bool IsValidUtf8(const std::string& text) {
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t length = 1;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        } else if ((lead & 0x80) != 0) {
            return false;  // a stray continuation byte: a split sequence
        }
        if (i + length > text.size()) {
            return false;
        }
        for (std::size_t k = 1; k < length; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) {
                return false;
            }
        }
        i += length;
    }
    return true;
}

TEST_CASE("a bounded profile name is cut on a UTF-8 code point boundary") {
    // ASCII is cut exactly as before: <max> bytes, then the ellipsis.
    CHECK(Bounded(std::string(70, 'x'), 64) == std::string(64, 'x') + "...");
    CHECK(Bounded("short", 64) == "short");
    CHECK(Bounded("", 64).empty());

    // "a" followed by 40 two-byte code points (U+00E9) is 81 bytes. The 64th
    // byte is the second half of the 31st code point, so a byte cut would
    // leave a lead byte with nothing after it; the cut backs up to the
    // boundary before it: "a", 31 whole code points (63 bytes), "...". On
    // X11 the name comes from WM_CLASS, which a UTF-8 locale can produce.
    const std::string e_acute = "\xC3\xA9";
    std::string name = "a";
    for (int i = 0; i < 40; ++i) {
        name += e_acute;
    }
    const std::string bounded = Bounded(name, 64);
    std::string expected = "a";
    for (int i = 0; i < 31; ++i) {
        expected += e_acute;
    }
    expected += "...";
    CHECK(bounded == expected);
    CHECK(bounded.size() == 1 + 31 * 2 + 3);
    CHECK(IsValidUtf8(bounded));
    CHECK(bounded.substr(0, bounded.size() - 3) == name.substr(0, 63));

    // The real caller: the warning line carries the whole code points only.
    AppProfile profile;
    profile.name = name;
    profile.paste_chord = "shift+insert";
    profile.paste_chord_explicit = true;
    std::set<std::string> warned;
    const std::string warning = UnknownChordWarning(profile, InjectionOptionsFor(profile, true), warned);
    CHECK(IsValidUtf8(warning));
    CHECK(warning.find("profile '" + name.substr(0, 63) + "...'") != std::string::npos);
    CHECK(warning.find(name.substr(0, 64)) == std::string::npos);  // the split byte is gone
}

TEST_CASE("a foreign X error keeps the class that was read and is logged once; a failed read stays unknown (issue #87)") {
    // The class read's own connection failing means the window died
    // mid-read; an error from ANOTHER connection, recorded by the shared
    // trap guard while the read's trap was open, says nothing about that
    // window - folding it into "unknown" silently dropped the per-app
    // profile for that dictation (review round 1).
    const ScopedLogLevel log_level(lwf::LogLevel::Info);
    const std::string sentinel = "lwf test: class read outcome probe";
    lwf::Log::Info(sentinel);

    ActiveWindowInfo info;
    info.process_name = "kitty kitty";
    const std::string foreign_note = "another connection arrived during the window class read";

    CHECK(FinishWindowClassRead(info, false, false).process_name == "kitty kitty");
    CHECK(FinishWindowClassRead(info, false, true).process_name == "kitty kitty");
    CHECK(FinishWindowClassRead(info, true, false).process_name.empty());
    CHECK(FinishWindowClassRead(info, true, true).process_name.empty());

    // Exactly one line for the one foreign error, and none for the others;
    // the line is fixed text: no error text and not the window class.
    const std::vector<std::string> lines = LinesAfter(sentinel);
    CHECK(CountContaining(lines, foreign_note) == 1);
    CHECK(lines.size() == 1);
    for (const std::string& line : lines) {
        CHECK(line.find("kitty") == std::string::npos);
        CHECK(line.size() < 160);
    }
}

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

TEST_CASE("injection options follow the profile: a written chord, the newline policy of any profile") {
    AppProfile terminal;
    terminal.name = "terminal";
    terminal.paste_chord = "ctrl+shift+v";
    terminal.paste_chord_explicit = true;
    terminal.newline_policy = "join";

    auto options = InjectionOptionsFor(terminal, true);
    CHECK(options.paste_chord == "ctrl+shift+v");
    CHECK(options.join_lines);

    // The built-in profiles' chords are Windows defaults and stay unused on
    // Linux; their newline policy still applies.
    options = InjectionOptionsFor(terminal, false);
    CHECK(options.paste_chord.empty());
    CHECK(options.join_lines);

    // A rule-selected profile that did not write paste_chord has no chord
    // preference: the struct default it carries is NOT passed, so the
    // injector's terminal-aware default stands (issue #87).
    AppProfile silent;
    silent.name = "chat";
    options = InjectionOptionsFor(silent, true);
    CHECK(options.paste_chord.empty());
    CHECK_FALSE(options.join_lines);

    // The same chord written explicitly is honored - it beats the terminal
    // heuristic because the user said so.
    AppProfile explicit_v;
    explicit_v.name = "chat";
    explicit_v.paste_chord = "ctrl+v";
    explicit_v.paste_chord_explicit = true;
    options = InjectionOptionsFor(explicit_v, true);
    CHECK(options.paste_chord == "ctrl+v");
    CHECK_FALSE(options.join_lines);

    // The default profile never overrides the injector's own chord, but its
    // newline policy is the user's global choice.
    AppProfile global;
    global.name = "default";
    global.paste_chord = "ctrl+shift+v";
    global.paste_chord_explicit = true;
    global.newline_policy = "join";
    options = InjectionOptionsFor(global, true);
    CHECK(options.paste_chord.empty());
    CHECK(options.join_lines);

    // The resolver's fallback profile (nothing loaded) changes nothing.
    options = InjectionOptionsFor(AppProfile{}, true);
    CHECK(options.paste_chord.empty());
    CHECK_FALSE(options.join_lines);
}

TEST_CASE("a file profile without paste_chord keeps the terminal-aware default and a written one is honored (issue #87)") {
    const std::string path = lwf_test::TempPath("lwf_linux_app_profiles_chord.json");
    {
        std::ofstream file(path, std::ios::trunc);
        file << R"json({
            "rules": [
                {"match": {"process": "kitty"}, "profile": "terminal"},
                {"match": {"process": "gnome-terminal"}, "profile": "forced_v"},
                {"match": {"process": "alacritty"}, "profile": "plain"}
            ],
            "profiles": {
                "terminal": {"newline_policy": "join", "use_llm": false},
                "forced_v": {"paste_chord": "ctrl+v"},
                "plain": {}
            }
        })json";
    }
    AppContextResolver resolver;
    REQUIRE(resolver.Load(path));

    FakeActiveWindow active;
    // The minimal terminal profile (no paste_chord): no chord is passed, so
    // the injector probes the window class and presses Ctrl+Shift+V.
    active.info.process_name = "kitty kitty";
    CHECK(ResolveActiveProfile(resolver, active).name == "terminal");
    CHECK(InjectionOptionsFor(ResolveActiveProfile(resolver, active), true).paste_chord.empty());
    CHECK(InjectionOptionsFor(ResolveActiveProfile(resolver, active), true).join_lines);

    // Ctrl+V written for a terminal class is the user's call: honored.
    active.info.process_name = "gnome-terminal-server Gnome-terminal";
    CHECK(ResolveActiveProfile(resolver, active).name == "forced_v");
    CHECK(InjectionOptionsFor(ResolveActiveProfile(resolver, active), true).paste_chord == "ctrl+v");

    // An empty profile object: the newline policy defaults to keep and the
    // chord stays unset.
    active.info.process_name = "alacritty Alacritty";
    CHECK(ResolveActiveProfile(resolver, active).name == "plain");
    CHECK(InjectionOptionsFor(ResolveActiveProfile(resolver, active), true).paste_chord.empty());
    CHECK_FALSE(InjectionOptionsFor(ResolveActiveProfile(resolver, active), true).join_lines);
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
