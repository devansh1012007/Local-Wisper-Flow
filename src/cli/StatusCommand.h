#pragma once

// `local-wisper-flow status` and `report` (P2-4, FR-14).
//
// status: a one-screen summary - daemon state, backend, engine, today's
// counters (dictations, delivered, failed, by reason). report: a redacted
// local summary file (version, capability set, counters, last 100 log lines
// with transcript text removed). Nothing is sent anywhere; report is a file
// the user chooses.
//
// Both are pure-format layers (FormatStatus / RenderReport) fed by a
// snapshot struct, so the rendering AND the redaction are unit-testable
// headless; StatusMain/ReportMain only gather real inputs and write.

#include "cli/Doctor.h"
#include "core/HistoryStore.h"
#include "core/StatsStore.h"

#include <map>
#include <string>
#include <vector>

namespace lwf::cli {

struct StatusSnapshot {
    std::string version;
    int daemon_pid = 0;  // 0 = not running
    std::string session;
    lwf::linuxplatform::Capabilities caps;
    bool evdev_enabled = false;       // configured opt-in, distinct from device availability
    lwf::linuxplatform::WaylandHotkeyBackend wayland_backend =  // issue #83
        lwf::linuxplatform::WaylandHotkeyBackend::Auto;
    bool build_has_engine = false;
    std::string model_name;    // basename of the configured model
    std::string model_state;   // "present, sha256 verified" / "missing" / ...
    std::int64_t today_dictations = 0;
    std::int64_t today_delivered = 0;
    std::int64_t today_failed = 0;
    std::int64_t today_words = 0;
    std::map<std::string, std::int64_t> today_by_reason;
    std::string config_path;
    // U3 (2026-12-21 review): the config load quarantined a corrupt
    // config.json to config.json.bad and fell back to defaults - status must
    // say so instead of looking healthy. config_bad_lingers is the same
    // truth on a LATER run (no config.json, the .bad from the earlier
    // quarantine still sitting there).
    bool config_quarantined = false;
    bool config_bad_lingers = false;
    std::string data_dir;
    // Issue #54: the engine that handled the last completed dictation
    // (EngineStatusSummary's shape: "cloud (gnani)" / "local (fell back:
    // provider=gnani error=timeout)" / "local (gate: ...)"). Gathered from
    // the persisted stats.json record the daemon writes - redacted metadata
    // only, so the CLI process needs no live daemon. Empty when no dictation
    // completed yet (the row says so instead of guessing "local").
    std::string last_engine;
    // Issue #55: the honest STT routing verdict. stt_provider is what the
    // config selects (""/"local" or unset renders as the local default);
    // a cloud provider only routes when this build carries the libcurl
    // transport, consent is recorded and the key is in the environment -
    // the router re-evaluates all of it live per utterance. StatusMain
    // gathers the four inputs from the same store/env the daemon reads.
    std::string stt_provider;
    bool stt_cloud_transport = false;
    bool stt_consent = false;
    bool stt_api_key_present = false;
};

// The one-screen status (pure). Pinned by tests: every line's shape.
std::vector<std::string> FormatStatus(const StatusSnapshot& snapshot);

// Replaces every occurrence of a redaction phrase with "[redacted]"
// (pure; phrases shorter than 3 bytes are ignored as noise). Used by
// RenderReport on log lines - the FR-14 plant-phrase test pins this.
std::string RedactLine(std::string line, const std::vector<std::string>& phrases);

// FR-14 (P0 rework 2026-12-21): the redaction phrases for a report, from the
// last `limit` history entries (text AND raw - both are transcript
// material). Pure over the store; ReportMain feeds a READ-ONLY HistoryStore
// (enabled=false) into this, so gathering phrases can never compact or
// rewrite history.jsonl.
std::vector<std::string> RedactionPhrasesFromHistory(const HistoryStore& history,
                                                    std::size_t limit = 50);

struct ReportModel {
    std::string version;
    std::string generated_utc;                    // ISO-8601
    std::string session;
    std::vector<CheckResult> capability_rows;     // the doctor rows (capability set)
    std::map<std::string, DayStats> days;         // counters by day
    std::vector<std::string> log_lines;           // raw tail, pre-redaction
    std::vector<std::string> redaction_phrases;   // recent transcript texts
};

// The full report body (pure): header, capability set, per-day counters
// (delivered/failed/by reason), and the redacted log tail.
std::string RenderReport(const ReportModel& model);

// Parsed `report` arguments (W08-3, 2026-12-21 review): both "--out FILE"
// and "--out=FILE" set out_path; anything unexpected fills `error` with a
// usage message the caller prints before exiting 2 (a stray positional used
// to be silently dropped and the report went to the default path).
// Pure - pinned by tests; the dispatcher passes argv[2..] here.
struct ReportArgs {
    std::string out_path;  // "" = default (data dir report.txt)
    std::string error;     // non-empty = print it and exit 2
};
ReportArgs ParseReportArgs(const std::vector<std::string>& args);

// CLI entry points. StatusMain prints to stdout; ReportMain writes to
// --out FILE (default data_dir/report.txt) and prints the path.
int StatusMain();
int ReportMain(const std::string& out_path);

}  // namespace lwf::cli
