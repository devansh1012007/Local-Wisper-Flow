#pragma once

#include <string>

enum class InjectionOutcome {
    Delivered,      // typed or synthetically pasted into the focused application
    ClipboardOnly,  // copied successfully; the user still needs to paste manually
};

class ITextInjector {
public:
    virtual ~ITextInjector() = default;

    virtual void InjectText(const std::string& text) = 0;
    // The most recent successful injection's delivery mode. Legacy and
    // platform injectors default to Delivered until they expose a clipboard
    // only path explicitly.
    virtual InjectionOutcome LastOutcome() const { return InjectionOutcome::Delivered; }
};
