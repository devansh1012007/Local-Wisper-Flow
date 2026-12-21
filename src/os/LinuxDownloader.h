#pragma once

// Linux model downloader (P2-2, FR-03, decision D-4): the only new network
// surface in the Linux port. It runs exclusively inside `model install` and
// `setup` (explicit user actions), names the URL host before it starts,
// verifies the SHA-256 from models.json before the file is accepted, and
// logs the host + outcome. scripts/check_no_network.sh allowlists exactly
// this file (with the justification comment D-4 requires).
//
// Built only when libcurl dev headers were found at configure time
// (LWF_HAVE_CURL); without it, model install degrades with an honest
// message and the manual copy instructions - never a silent failure.
//
// D-11 (R15-6): an interrupted download resumes from the existing
// dest_path + ".part" instead of restarting, a range-rejecting server
// (HTTP 416, or a full-body answer to a range request) falls back to one
// clean truncated restart, and a statvfs preflight on the destination
// directory refuses to start when the disk cannot hold the artifact.

#include <cstdint>
#include <functional>
#include <string>

namespace lwf::download {

struct Progress {
    std::uint64_t downloaded_bytes = 0;
    std::uint64_t total_bytes = 0;  // 0 = unknown
};

struct Result {
    bool ok = false;
    std::string path;       // the file that was written ("" on failure)
    std::string error;      // human-readable failure reason
};

// D-11 (R15-6): conservative free-space floor for a download whose total
// size is unknown at start (no size-aware caller, chunked response). Model
// artifacts are hundreds of MiB, so this floor only catches a nearly-full
// disk before a doomed transfer starts; once the server reveals the size,
// the strict free > remaining rule in EvaluateDiskPreflight takes over.
constexpr std::uint64_t kPreflightMinFreeBytes = 64 * 1024 * 1024;

// Downloads `url` to `dest_path` (written via dest_path + ".part", renamed
// only after the sha256 matches). progress is called as bytes arrive (may
// be null) and reports the absolute file position, including a resumed
// prefix. The sha256 must be a 64-hex pin from models.json; an empty pin
// is refused - unverified downloads are a spec violation (FR-03), not a
// warning. The URL host is named in the log line before the first byte
// leaves the machine.
//
// D-11 (R15-6): a leftover .part from an interrupted attempt is resumed
// (CURLOPT_RESUME_FROM_LARGE + append mode) rather than discarded.
// `expected_size` is the caller's advisory artifact size (0 when unknown,
// e.g. the models.json size_bytes): it upgrades the disk preflight to the
// strict free > size rule and lets a stale .part larger than the artifact
// be detected instead of resumed. The sha256 pin remains the only
// acceptance authority on every path, resumed or not.
Result Fetch(const std::string& url, const std::string& dest_path,
             const std::string& sha256,
             const std::function<void(const Progress&)>& progress,
             std::uint64_t expected_size = 0);

// True when this build has the downloader (LWF_HAVE_CURL).
bool Available();

// --- D-11 (R15-6) decision helpers ------------------------------------------
// Pure, curl-free helpers behind the resume/preflight behavior. They stay
// outside the LWF_HAVE_CURL guard in the .cpp so lwf_tests can compile and
// drive them without a libcurl dependency (tests/test_linux_downloader.cpp).

// Resume offset for an interrupted .part: a missing or empty file starts
// at 0, a partial file resumes at its byte size, and a partial LARGER than
// a known total (header_total > 0) is stale - the server replaced the
// artifact - and must not be resumed (its range would 416 forever).
// Fetch passes the catalog size when it knows one and 0 otherwise.
std::uint64_t ComputeResumeOffset(std::uint64_t existing_bytes,
                                  std::uint64_t header_total);

// Bytes already in the .part file: 0 when it is absent, not a regular
// file, or its size cannot be read.
std::uint64_t ExistingPartBytes(const std::string& part_path);

// True when a disk preflight has something to compare: only a known size
// (catalog size, or the Content-Length once the server reveals it) is
// worth a statvfs call.
bool ShouldAttemptDiskPreflight(std::uint64_t expected_total);

enum class DiskPreflight { kProceed, kInsufficient };

// free_bytes > expected_total proceeds (strictly greater: that difference
// is the safety margin, and it also absorbs filesystem block rounding);
// an unknown total (0) applies the kPreflightMinFreeBytes floor instead.
DiskPreflight EvaluateDiskPreflight(std::uint64_t free_bytes,
                                    std::uint64_t expected_total);

enum class ResumeRecovery {
    kProceed,            // the finished transfer is usable as-is
    kVerifyExistingPart, // range rejected (416): the .part may be complete - hash it
    kRestartFresh,       // full body arrived for a range request: truncate and restart
    kFail,               // plain failure: honest error, .part kept for the next resume
};

// What to do after one curl_easy_perform of a (possibly resumed) attempt.
// resume_attempted: the attempt set CURLOPT_RESUME_FROM_LARGE. perform_ok:
// curl_easy_perform returned CURLE_OK. range_rejected: curl reported a
// range/resume rejection (CURLE_RANGE_ERROR, CURLE_BAD_DOWNLOAD_RESUME, or
// HTTP 416). Any successful response other than 206 to a range request
// means the server sent the FULL body, so the appended .part mixes the old
// prefix with a complete copy and only a truncated restart is safe.
ResumeRecovery PlanResumeRecovery(bool resume_attempted, bool perform_ok,
                                  long http_code, bool range_rejected);

}  // namespace lwf::download
