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

namespace lwf::linuxprofiles {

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
// app_profiles.json. With no rule match the chord stays empty and the
// injector picks its default. The newline policy applies to every profile,
// the default one included: "keep" is the pre-profile behavior.
inline LinuxTextInjector::InjectionOptions InjectionOptionsFor(const AppProfile& profile,
                                                               bool honor_paste_chord) {
    LinuxTextInjector::InjectionOptions options;
    if (honor_paste_chord && !IsDefaultProfile(profile)) {
        options.paste_chord = profile.paste_chord;
    }
    options.join_lines = profile.newline_policy == kNewlinePolicyJoin;
    return options;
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
