#pragma once

// Issue #54: the per-utterance "last engine used" record. The fallback to
// local Whisper used to be visible only in lwf.log; every surface (engine
// sink status line, UiBus snapshot, the CLI `status` screen, the TUI status
// overlay, the web GUI's honest view) now reads the SAME record so users can
// tell cloud from local without opening the log.
//
// Privacy: the record and its renderings carry only the engine name, the
// redacted failure category and the consent-gate reason (a config-key phrase
// produced by core/ConsentGate.cpp) - never a key, never a transcript, never
// an endpoint. The categories are the SttErrorCategory vocabulary shared
// with the router's attempt stats.

#include "core/ISttProvider.h"  // SttErrorCategory + ToString

#include <string>

// Which engine handled the last dictation (the router writes one record per
// routing decision; the last decision of an utterance wins, so the record
// answers "what handled my last dictation, and if local - why").
struct SttEngineStatus {
    // False until the first routing decision; surfaces render "(none yet)"
    // instead of guessing "local".
    bool valid = false;
    // The engine that actually handled the call: "local" | "gnani" |
    // "elevenlabs" | "muse".
    std::string engine;
    // The live provider name the router read at the decision ("gnani",
    // "local", ...) - for the fallback line it names the vendor that failed.
    std::string provider;
    // engine == "local" because the cloud attempt failed (or the utterance
    // latch skipped the rest after an earlier failure).
    bool fell_back = false;
    // The redacted failure category of that attempt (auth/timeout/network/
    // clip_budget_exceeded/...).
    SttErrorCategory fallback_error = SttErrorCategory::None;
    // Why a configured cloud provider was NOT used at all (ConsentGate's
    // reason: consent off, key missing, unknown vendor, or the build's
    // "cloud stack unavailable" degrade). Empty for a plain local choice.
    std::string gate_reason;
};

// The structured status line the router's sink pushes through
// IEngineSink::OnStatus (and into lwf.log via the bridges):
//   "engine: cloud (gnani)"
//   "engine: local (fell back: provider=gnani error=timeout)"
//   "engine: local (gate: stt_consent_accepted is false)"
//   "engine: local"
// Empty when no decision was recorded yet (a cancelled dictation records
// nothing, so it never overwrites the last completed decision).
std::string FormatEngineStatus(const SttEngineStatus& status);

// The same record without the "engine: " prefix, for rows that carry their
// own label (the CLI `status` screen's "last stt:" row, the TUI's status
// overlay row):
//   "cloud (gnani)" | "local (fell back: ...)" | "local (gate: ...)" |
//   "local" | "" (no record yet)
std::string EngineStatusSummary(const SttEngineStatus& status);

// Parse a category name as written by the persistence layer (the ToString
// vocabulary); anything unrecognized reads as Unknown, never as None - a
// hand-edited or corrupt value stays a visible (failed) category.
SttErrorCategory SttErrorCategoryFromString(const std::string& name);
