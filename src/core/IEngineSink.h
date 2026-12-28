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
    // The text was placed on the clipboard but not delivered to the focused
    // application yet. Sinks must not count this as a successful delivery.
    virtual void OnDictationCopied() {}
    // Issue #52 (live partial transcript): fired from the streaming path
    // each time a committed segment's transcription lands, carrying the
    // accumulated text of the session's COMMITTED segments only (never the
    // in-flight segment, never the tail - those surface only in the final
    // result). An empty text clears the line (cancel / session end), so a
    // rendering sink resets without parsing status strings. The callback
    // runs on the StreamingDictator worker thread. Privacy: this is
    // transcript payload, so it belongs only to engine-level surfaces that
    // already render transcripts (the Windows overlay, the future web GUI
    // host); the Linux daemon's sink stays status-only and does not
    // override it, and the text is never logged. Default no-op keeps
    // existing sinks compiling.
    virtual void OnPartialTranscript(const std::string& text) { (void)text; }
    // Issue #53: a dictation ended with its audio unrecovered (both STT
    // providers failed), so the engine now holds that clip in memory and a
    // Retry can recover it without speaking again. A structured toggle -
    // not a status string to parse - so UIs can show/hide the affordance:
    // true exactly when a clip is held, false when it was released (a
    // completed retry) or cleared (engine shutdown). Audio itself never
    // crosses this seam and is never logged. Default no-op keeps existing
    // sinks compiling.
    virtual void OnRetryAvailable(bool available) { (void)available; }
};
