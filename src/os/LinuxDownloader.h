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

// Downloads `url` to `dest_path` (written via dest_path + ".part", renamed
// only after the sha256 matches). progress is called as bytes arrive (may
// be null). The sha256 must be a 64-hex pin from models.json; an empty pin
// is refused - unverified downloads are a spec violation (FR-03), not a
// warning. `host_for_log` is surfaced in the log line so audits can see
// exactly which host was contacted.
Result Fetch(const std::string& url, const std::string& dest_path,
             const std::string& sha256,
             const std::function<void(const Progress&)>& progress);

// True when this build has the downloader (LWF_HAVE_CURL).
bool Available();

}  // namespace lwf::download
