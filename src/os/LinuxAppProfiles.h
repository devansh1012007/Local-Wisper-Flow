#pragma once

// Issue #87: per-application profiles on Linux - the daemon's wiring between
// the active window (os/ActiveWindow), the loaded AppContextResolver (core)
// and the two consumers that act on a profile per dictation: the injector's
// delivery options (paste chord, newline policy) and the cleanup's
// per-utterance context (prompt addendum, use_llm). Pure functions over the
// core types, so the wiring is testable with a fake IActiveWindow.

#include "core/AppContextResolver.h"
#include "core/DictationCleanup.h"
#include "core/IActiveWindow.h"
#include "os/LinuxTextInjector.h"

#include <set>
#include <string>

namespace lwf::linuxprofiles {

// Cuts user-authored text to at most <max_chars> bytes for a log line,
// never through a UTF-8 sequence: when the cut would split one, it backs up
// to the code point boundary before it (ASCII text is cut exactly as
// before - every ASCII byte is a whole code point).
inline std::string Bounded(std::string text, std::size_t max_chars) {
    if (text.size() > max_chars) {
        std::size_t cut = max_chars;
        // A continuation byte (10xxxxxx) at the cut belongs to a sequence
        // that started before it; back up over the continuation bytes to
        // the lead byte, which is dropped too so the sequence is whole or
        // absent. The loop is bounded by the cut itself.
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        text.resize(cut);
        text += "...";
    }
    return text;
}

// The profile for the window that currently has focus. An unknown window (no
// display, Wayland, no WM_CLASS) resolves to the resolver's default profile,
// so a session without a readable active window keeps the pre-profile
// behavior.
inline const AppProfile& ResolveActiveProfile(const AppContextResolver& resolver,
                                              IActiveWindow& active) {
    const ActiveWindowInfo info = active.Get();
    return resolver.Resolve(info.process_name, info.window_title);
}

// True when <profile> was NOT selected by a rule (it is the resolver's default
// profile), i.e. the user did not ask for this app to behave differently.
inline bool IsDefaultProfile(const AppProfile& profile) {
    return profile.name.empty() || profile.name == "default";
}

// Delivery options for one dictation into a window resolving to <profile>.
//
// honor_paste_chord: the daemon passes false for the built-in profiles, whose
// chords are Windows defaults (the Linux injector's own terminal-aware chord
// is the better default there), and true for a profile from the user's
// app_profiles.json. Only a chord the user WROTE is passed
// (AppProfile::paste_chord_explicit): a rule-selected profile that omits
// paste_chord has no preference, and the injector's terminal-aware default
// stands - passing the struct default "ctrl+v" instead would press Ctrl+V in
// a terminal, where nothing is pasted and the dictation is lost. With no
// chord passed the injector picks its default. The newline policy applies to
// every profile, the default one included: "keep" is the pre-profile
// behavior.
inline LinuxTextInjector::InjectionOptions InjectionOptionsFor(const AppProfile& profile,
                                                               bool honor_paste_chord) {
    LinuxTextInjector::InjectionOptions options;
    if (honor_paste_chord && !IsDefaultProfile(profile) && profile.paste_chord_explicit) {
        options.paste_chord = profile.paste_chord;
    }
    options.join_lines = profile.newline_policy == kNewlinePolicyJoin;
    return options;
}

// Issue #87: the warning for a profile whose paste chord the injector cannot
// press, returned the first time the profile asks for it and empty
// afterwards - once per profile, not on every dictation. The caller logs it
// and owns <warned_profiles>, which it touches on the injecting thread only.
// Nothing to report without a chord: the default profile, which an
// unreadable window (Wayland, headless, no WM_CLASS) resolves to, never
// passes one, so such sessions stay silent. The chord and the profile name
// are the user's own text and are cut to a fixed length in the line.
inline std::string UnknownChordWarning(const AppProfile& profile,
                                       const LinuxTextInjector::InjectionOptions& options,
                                       std::set<std::string>& warned_profiles) {
    if (options.paste_chord.empty() ||
        !LinuxTextInjector::ParsePasteChord(options.paste_chord).unknown_token) {
        return {};
    }
    if (!warned_profiles.insert(profile.name).second) {
        return {};
    }
    return "profile '" + Bounded(profile.name, 64) + "': unknown paste chord '" +
           Bounded(options.paste_chord, 32) +
           "' - using the default paste chord (Ctrl+Shift+V for terminals, Ctrl+V elsewhere); "
           "Linux presses ctrl, shift, alt and v only - the dictation goes to the clipboard, "
           "and Shift+Insert would paste the primary selection instead";
}

// The cleanup context for one dictation into a window resolving to <profile>:
// the profile's use_llm switch and the instructions
// AppContextResolver::BuildCleanupPrompt appends to a base prompt (without
// its leading newline - DictationCleanup adds the separator). Never contains
// the window title: only what the user wrote into app_profiles.json.
inline CleanupContext CleanupContextFor(const AppProfile& profile) {
    CleanupContext context;
    context.use_llm = profile.use_llm;
    std::string addendum = AppContextResolver::BuildCleanupPrompt(std::string(), profile);
    if (!addendum.empty() && addendum.front() == '\n') {
        addendum.erase(0, 1);
    }
    context.prompt_addendum = std::move(addendum);
    return context;
}

}  // namespace lwf::linuxprofiles
