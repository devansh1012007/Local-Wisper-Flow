#pragma once

// Message catalog (P2-10, spec 3.4): the single source for user-facing
// condition / message / next-step text, with stable IDs (E-01..E-15) that
// `doctor` and `report` print and notifications carry. Every row is used by
// at least one surface (doctor check, report failure summary, notifier body,
// TUI label) - the catalog test pins the E-01..E-15 set and the ErrorCode
// mapping; keeping the mapping total for the engine's inject/stt error codes
// means a new ErrorCode fails the test until it is catalogued.

#include "core/ErrorCode.h"

#include <optional>
#include <string>

namespace lwf::catalog {

struct Entry {
    const char* id;          // "E-01" .. stable, printed by doctor/report
    const char* condition;  // when this fires
    const char* message;    // what the user reads
    const char* next_step;   // the one action to take next
};

// All rows, in ID order. Entries are static data; the catalog test pins the
// exact set so rows cannot silently drift from the spec's 3.4 table.
const Entry* All();
std::size_t Count();

// Lookup by stable ID ("E-01"); nullopt for unknown ids.
std::optional<Entry> Find(const std::string& id);

// The catalog row for an engine error code, when one exists. Codes without a
// natural row (engine-internal SttFailed, LlmFailed, ...) return nullopt and
// callers fall back to ErrorCode::UserMessage - those are operational
// failures the user cannot fix with a next step, not setup/delivery states.
std::optional<Entry> For(ErrorCode code);

// "message - next step" one-liner used by notifications (spec 3.6 end cue /
// failure bodies) so every surface shows the same text for the same state.
std::string FormatForNotification(ErrorCode code);

// One-line decode of a stable ID for CLI surfaces (status/footer lines):
// "E-02: No speech model yet. Dictation is unavailable. Next: local-wisper-flow
// setup or model install". Empty string for unknown ids, so callers can
// append blindly. The id is re-stated so the line makes sense without the
// row that carried it.
std::string DecodeLine(const std::string& id);

}  // namespace lwf::catalog
