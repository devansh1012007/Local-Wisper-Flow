#pragma once

#include "core/ErrorCode.h"

#include <string>

struct HistoryEntry;

class IEngineSink {
public:
    virtual ~IEngineSink() = default;
    virtual void OnStatus(const std::string& message) = 0;
    virtual void OnError(ErrorCode code, const std::string& detail) = 0;
    // P0-5 (audit H4): the engine reports every completed dictation before
    // injection so the transcript survives an injection failure (FR-10: a
    // dictation ends as delivered text, saved text, or a stated reason -
    // never as nothing). Default no-op keeps existing sinks compiling.
    virtual void OnDictationResult(const HistoryEntry& entry) { (void)entry; }
    // P2-4 (FR-14): fired after a transcript was successfully injected into
    // the target app, so counters can distinguish delivered from failed.
    // Default no-op keeps existing sinks compiling.
    virtual void OnDictationInjected() {}
};
