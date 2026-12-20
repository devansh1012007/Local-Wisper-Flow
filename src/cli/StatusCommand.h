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
    bool build_has_engine = false;
    std::string model_name;    // basename of the configured model
    std::string model_state;   // "present, sha256 verified" / "missing" / ...
    std::int64_t today_dictations = 0;
    std::int64_t today_delivered = 0;
    std::int64_t today_failed = 0;
    std::int64_t today_words = 0;
    std::map<std::string, std::int64_t> today_by_reason;
    std::string config_path;
    std::string data_dir;
};

// The one-screen status (pure). Pinned by tests: every line's shape.
std::vector<std::string> FormatStatus(const StatusSnapshot& snapshot);

// Replaces every occurrence of a redaction phrase with "[redacted]"
// (pure; phrases shorter than 3 bytes are ignored as noise). Used by
// RenderReport on log lines - the FR-14 plant-phrase test pins this.
std::string RedactLine(std::string line, const std::vector<std::string>& phrases);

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

// CLI entry points. StatusMain prints to stdout; ReportMain writes to
// --out FILE (default data_dir/report.txt) and prints the path.
int StatusMain();
int ReportMain(const std::string& out_path);

}  // namespace lwf::cli
