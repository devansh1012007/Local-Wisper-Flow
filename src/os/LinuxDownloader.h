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
// dest_path + ".part" instead of restarting; a 416 to a resume request (the
// .part may already be the complete artifact) goes to the sha256 gate, a
// server that ignores ranges falls back to one clean truncated restart, and
// a statvfs preflight on the destination directory refuses to start when
// the disk cannot hold the bytes still missing from the .part.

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
// strict free > remaining rule (the bytes still missing from the .part, not
// the full artifact) and lets a stale .part larger than the artifact be
// detected instead of resumed. The sha256 pin remains the only acceptance
// authority on every path, resumed or not.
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

// Bytes the initial disk preflight must still hold for a KNOWN artifact
// size: the bytes missing from the .part (expected_size - existing_bytes),
// not the full artifact - an interrupted download whose .part holds a
// prefix must not be refused when the disk can hold the remainder. 0 means
// the .part already holds the artifact (complete) or more than it (stale):
// no space is needed and the check is skipped; the resume/verify path
// decides, and a stale .part is truncated by the restart whose full-size
// need the during-transfer re-check covers. Also 0 for an unknown size
// (expected_size == 0), which callers must NOT read as "no space needed":
// Fetch applies the kPreflightMinFreeBytes floor for unknown sizes instead
// of this helper.
std::uint64_t RemainingDownloadBytes(std::uint64_t expected_size,
                                     std::uint64_t existing_bytes);

// True when a disk preflight has something to compare: only a known size
// (catalog size, or the Content-Length once the server reveals it) is
// worth a statvfs call.
bool ShouldAttemptDiskPreflight(std::uint64_t expected_total);

enum class DiskPreflight { kProceed, kInsufficient };

// free_bytes > expected_total proceeds (strictly greater: that difference
// is the safety margin, and it also absorbs filesystem block rounding);
// an unknown total (0) applies the kPreflightMinFreeBytes floor instead.
// Callers pass the REMAINING need, not the artifact size: the initial
// preflight subtracts the .part prefix (RemainingDownloadBytes), the
// during-transfer re-check subtracts what already arrived.
DiskPreflight EvaluateDiskPreflight(std::uint64_t free_bytes,
                                    std::uint64_t expected_total);

enum class ResumeRecovery {
    kProceed,            // the finished transfer is usable as-is
    kVerifyExistingPart, // 416 to a resume (CURLE_OK since curl 7.75, error before): the .part may be complete - hash it
    kRestartFresh,       // a successful non-206/416 resume answer: truncate and restart (defensive)
    kFail,               // plain failure: honest error, .part kept for the next resume
};

// What to do after one curl_easy_perform of a (possibly resumed) attempt.
// resume_attempted: the attempt set CURLOPT_RESUME_FROM_LARGE. perform_ok:
// curl_easy_perform returned CURLE_OK. range_rejected: curl reported a
// range/resume rejection (CURLE_RANGE_ERROR, CURLE_BAD_DOWNLOAD_RESUME, or
// HTTP 416 under FAILONERROR on libcurl < 7.75).
//
// Response shapes verified against libcurl 8.14.1 (Ubuntu 24.04) on
// 2026-12-21 with a loopback server: a resume at exactly the .part size
// answers HTTP 416 while perform still returns CURLE_OK - the body is
// suppressed and the .part untouched (curl >= 7.75 treats resume-at-EOF as
// success) - so that 416 routes to kVerifyExistingPart and the sha256 gate
// decides whether the .part is the finished artifact. A server that
// ignored the Range header fails the transfer with CURLE_RANGE_ERROR
// (http 200) before any body byte is written, which also routes to
// kVerifyExistingPart. A successful non-206/416 answer to a range request
// is not produced by a mid-file resume on 8.14.1 (that shape fails with
// CURLE_RANGE_ERROR); a resume at exactly EOF can answer 200 with no body
// on 8.14.1 and takes the defensive restart. Other stacks may append a
// foreign body after the old prefix, and only a truncated restart is safe.
ResumeRecovery PlanResumeRecovery(bool resume_attempted, bool perform_ok,
                                  long http_code, bool range_rejected);

}  // namespace lwf::download
