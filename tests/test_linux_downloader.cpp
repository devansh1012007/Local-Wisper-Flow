#include <doctest/doctest.h>

#include "os/LinuxDownloader.h"

// D-11 (R15-6, rework 2026-12-21): unit pins for the resume + disk-preflight
// decision helpers. The helpers are pure and curl-free (they live outside the
// LWF_HAVE_CURL guard in LinuxDownloader.cpp precisely so this file can
// compile without a libcurl dependency); the curl-side wiring around them has
// no offline test surface (CURLOPT_PROTOCOLS_STR is pinned to https, and the
// suite is hermetic - no network, no /home paths, everything in pid-scoped
// temp dirs like tests/test_linux_notifier.cpp).
//
// The PlanResumeRecovery pins encode the response shapes verified against
// libcurl 8.14.1 (Ubuntu 24.04) on 2026-12-21 with a loopback server: a
// resume at exactly the .part size answers HTTP 416 with CURLE_OK and the
// body suppressed (not CURLE_HTTP_RETURNED_ERROR - that shape belongs to
// libcurl < 7.75 and stays covered by the range_rejected mapping), and a
// server that ignores the Range header fails the transfer with
// CURLE_RANGE_ERROR instead of appending a full body.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iosfwd>
#include <ostream>
#include <string>
#include <unistd.h>

// ADL-findable stringification so doctest failure messages name the
// enumerators instead of an opaque integer.
namespace lwf::download {

inline std::ostream& operator<<(std::ostream& os, DiskPreflight verdict) {
    return os << (verdict == DiskPreflight::kProceed ? "kProceed" : "kInsufficient");
}

inline std::ostream& operator<<(std::ostream& os, ResumeRecovery recovery) {
    switch (recovery) {
        case ResumeRecovery::kProceed:
            return os << "kProceed";
        case ResumeRecovery::kVerifyExistingPart:
            return os << "kVerifyExistingPart";
        case ResumeRecovery::kRestartFresh:
            return os << "kRestartFresh";
        case ResumeRecovery::kFail:
            return os << "kFail";
    }
    return os << "unknown";
}

}  // namespace lwf::download

namespace {

// Pid-scoped scratch dir (FakePath pattern in test_linux_notifier.cpp): two
// concurrent lwf_tests runs (CI + a TSan job) cannot collide or delete each
// other's fixtures.
class ScratchDir {
public:
    ScratchDir()
        : path_(std::filesystem::temp_directory_path() /
                ("lwf-downloader-test-" + std::to_string(::getpid()) + "-" +
                 std::to_string(++sequence_))) {
        std::filesystem::create_directories(path_);
    }
    ~ScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    inline static int sequence_ = 0;
    std::filesystem::path path_;
};

}  // namespace

TEST_CASE("resume offset: missing or empty partial starts at zero") {
    CHECK(lwf::download::ComputeResumeOffset(0, 0) == 0);
    // An empty .part with a known total still starts at zero: there is
    // nothing to resume, and RESUME_FROM 0 is not a resume at all.
    CHECK(lwf::download::ComputeResumeOffset(0, 12345) == 0);
}

TEST_CASE("resume offset: a partial file resumes at its byte size") {
    // Total unknown (no catalog size yet): trust the file on disk.
    CHECK(lwf::download::ComputeResumeOffset(1024, 0) == 1024);
    // Partial of a known larger artifact: resume after the prefix.
    CHECK(lwf::download::ComputeResumeOffset(1024, 4096) == 1024);
}

TEST_CASE("resume offset: a partial larger than the known total is stale") {
    // The server replaced the artifact with a smaller one: resuming would
    // ask for a range past the end and 416 forever, so restart at 0.
    CHECK(lwf::download::ComputeResumeOffset(8192, 4096) == 0);
    // A partial that exactly matches the known total still resumes: the
    // server answers 416 and the recovery path verifies the bytes instead.
    CHECK(lwf::download::ComputeResumeOffset(4096, 4096) == 4096);
}

TEST_CASE("ExistingPartBytes measures the partial file, missing means zero") {
    const ScratchDir scratch;
    const std::string part = (scratch.path() / "model.bin.part").string();
    CHECK(lwf::download::ExistingPartBytes(part) == 0);

    {
        std::ofstream out(part, std::ios::binary);
        out << "hello";
    }
    CHECK(lwf::download::ExistingPartBytes(part) == 5);

    {
        // An interrupted download grows the .part in place: a later stat
        // must report the grown size, not a cached one.
        std::ofstream out(part, std::ios::binary | std::ios::app);
        out << " world";
    }
    CHECK(lwf::download::ExistingPartBytes(part) == 11);
}

TEST_CASE("ExistingPartBytes ignores a directory planted at the .part path") {
    const ScratchDir scratch;
    const std::string part = (scratch.path() / "model.bin.part").string();
    REQUIRE(std::filesystem::create_directory(part));
    // Only a regular file is resume state; anything else starts fresh.
    CHECK(lwf::download::ExistingPartBytes(part) == 0);
}

TEST_CASE("disk preflight: plenty of space proceeds, tight space fails") {
    const std::uint64_t one_gib = 1024ull * 1024 * 1024;
    // expected_total is the REMAINING need (bytes still missing from the
    // .part), not the artifact size - both callers subtract what is already
    // on disk or already written.
    CHECK(lwf::download::EvaluateDiskPreflight(2 * one_gib, one_gib) ==
          lwf::download::DiskPreflight::kProceed);
    // Strictly greater is the margin: exactly the remaining need is not
    // enough (free == remaining would leave zero margin for filesystem
    // block rounding and metadata).
    CHECK(lwf::download::EvaluateDiskPreflight(one_gib + 1, one_gib) ==
          lwf::download::DiskPreflight::kProceed);
    CHECK(lwf::download::EvaluateDiskPreflight(one_gib, one_gib) ==
          lwf::download::DiskPreflight::kInsufficient);
    CHECK(lwf::download::EvaluateDiskPreflight(one_gib - 1, one_gib) ==
          lwf::download::DiskPreflight::kInsufficient);
    CHECK(lwf::download::EvaluateDiskPreflight(0, one_gib) ==
          lwf::download::DiskPreflight::kInsufficient);
}

TEST_CASE("disk preflight: an unknown total applies the documented floor") {
    // The constant is pinned so a silent change of the documented margin
    // fails this test (same convention as kEvdevMaxDevices in the evdev
    // tests).
    CHECK(lwf::download::kPreflightMinFreeBytes == 64ull * 1024 * 1024);
    CHECK(lwf::download::EvaluateDiskPreflight(
              lwf::download::kPreflightMinFreeBytes, 0) ==
          lwf::download::DiskPreflight::kProceed);
    CHECK(lwf::download::EvaluateDiskPreflight(
              lwf::download::kPreflightMinFreeBytes - 1, 0) ==
          lwf::download::DiskPreflight::kInsufficient);
    CHECK(lwf::download::EvaluateDiskPreflight(0, 0) ==
          lwf::download::DiskPreflight::kInsufficient);
}

TEST_CASE("the during-transfer preflight runs only once a size is known") {
    // A chunked transfer never reveals a total: there is nothing to
    // compare against, so no statvfs is spent on it.
    CHECK_FALSE(lwf::download::ShouldAttemptDiskPreflight(0));
    CHECK(lwf::download::ShouldAttemptDiskPreflight(1));
    CHECK(lwf::download::ShouldAttemptDiskPreflight(1024ull * 1024 * 1024));
}

TEST_CASE("preflight: a partial .part with room for the remainder proceeds") {
    // The ENOSPC-interrupted-resume scenario from the 2026-12-21 review: a
    // 1 GiB artifact whose .part holds 750 MiB needs only the 274 MiB
    // remainder, so 400 MiB free must proceed - the pre-rework check
    // compared the full 1 GiB and refused this completable resume.
    const std::uint64_t gib = 1024ull * 1024 * 1024;
    const std::uint64_t mib = 1024ull * 1024;
    CHECK(lwf::download::RemainingDownloadBytes(gib, 750 * mib) == 274 * mib);
    CHECK(lwf::download::EvaluateDiskPreflight(400 * mib, 274 * mib) ==
          lwf::download::DiskPreflight::kProceed);
    // Without a .part the remainder is the full artifact: unchanged rule.
    CHECK(lwf::download::RemainingDownloadBytes(gib, 0) == gib);
}

TEST_CASE("preflight: a partial .part short of the remainder is refused") {
    // The remaining count is what the Fetch error message reports, so the
    // refusal boundary pins name the remainder, not the artifact size.
    const std::uint64_t gib = 1024ull * 1024 * 1024;
    const std::uint64_t mib = 1024ull * 1024;
    const std::uint64_t remaining =
        lwf::download::RemainingDownloadBytes(gib, 750 * mib);
    REQUIRE(remaining == 274 * mib);
    CHECK(lwf::download::EvaluateDiskPreflight(remaining - 1, remaining) ==
          lwf::download::DiskPreflight::kInsufficient);
    // A stale .part LARGER than the artifact also needs no preflight: the
    // restart truncates it, and the during-transfer re-check compares the
    // full size against the disk once the server reveals the size.
    CHECK(lwf::download::RemainingDownloadBytes(gib, gib + 1) == 0);
}

TEST_CASE("preflight: the remainder is measured from the real .part on disk") {
    // Fetch feeds ExistingPartBytes into RemainingDownloadBytes; pin the
    // composition against an actual file.
    const ScratchDir scratch;
    const std::string part = (scratch.path() / "model.bin.part").string();
    const std::uint64_t expected = 1000;
    CHECK(lwf::download::RemainingDownloadBytes(
              expected, lwf::download::ExistingPartBytes(part)) == expected);
    {
        std::ofstream out(part, std::ios::binary);
        out << std::string(600, 'x');
    }
    const std::uint64_t existing = lwf::download::ExistingPartBytes(part);
    REQUIRE(existing == 600);
    CHECK(lwf::download::RemainingDownloadBytes(expected, existing) == 400);
    CHECK(lwf::download::EvaluateDiskPreflight(401, 400) ==
          lwf::download::DiskPreflight::kProceed);
    CHECK(lwf::download::EvaluateDiskPreflight(400, 400) ==
          lwf::download::DiskPreflight::kInsufficient);
}

TEST_CASE("a complete .part skips the preflight and resumes into the hash gate") {
    // Killed-after-download retry: the .part already holds the artifact, so
    // no space check runs (the remainder is zero), the resume still asks for
    // the bytes after the prefix, and the resulting 416 routes to the hash
    // gate instead of a re-download.
    const std::uint64_t size = 4096;
    CHECK(lwf::download::RemainingDownloadBytes(size, size) == 0);
    CHECK(lwf::download::ComputeResumeOffset(size, size) == size);
    CHECK(lwf::download::PlanResumeRecovery(true, true, 416, false) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
}

TEST_CASE("a fresh successful transfer needs no recovery") {
    // A completed fresh download goes straight to the hash gate, whatever
    // the final status code was.
    CHECK(lwf::download::PlanResumeRecovery(false, true, 200, false) ==
          lwf::download::ResumeRecovery::kProceed);
    CHECK(lwf::download::PlanResumeRecovery(false, true, 206, false) ==
          lwf::download::ResumeRecovery::kProceed);
}

TEST_CASE("a resumed transfer honored with 206 proceeds to the hash gate") {
    CHECK(lwf::download::PlanResumeRecovery(true, true, 206, false) ==
          lwf::download::ResumeRecovery::kProceed);
}

TEST_CASE("a successful non-206 resume answer restarts fresh") {
    // Verified on libcurl 8.14.1 (2026-12-21): a server that ignores the
    // Range header fails the transfer with CURLE_RANGE_ERROR before any
    // body byte is written, so this branch is defensive for other stacks.
    // It stays because any body appended after the old prefix can never
    // pass the sha256 gate - the only safe action is one truncated restart.
    // (206 is the only status that means the range was honored; 416 on a
    // resume verifies the .part instead - see the cases below.)
    CHECK(lwf::download::PlanResumeRecovery(true, true, 200, false) ==
          lwf::download::ResumeRecovery::kRestartFresh);
    CHECK(lwf::download::PlanResumeRecovery(true, true, 204, false) ==
          lwf::download::ResumeRecovery::kRestartFresh);
    CHECK(lwf::download::PlanResumeRecovery(true, true, 200, true) ==
          lwf::download::ResumeRecovery::kRestartFresh);
}

TEST_CASE("a range-rejection error falls back to verifying the existing part") {
    // Error-shaped range rejections keep their mapping. Verified on libcurl
    // 8.14.1 (2026-12-21): a range-ignoring server surfaces as
    // CURLE_RANGE_ERROR ("Requested range was not delivered by the server",
    // the 8.14.1 strerror text) with http 200; on libcurl < 7.75 a 416
    // surfaced under FAILONERROR as CURLE_HTTP_RETURNED_ERROR. In both the
    // .part was untouched, so the hash gate decides.
    CHECK(lwf::download::PlanResumeRecovery(true, false, 416, true) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
    // The observed range-ignoring shape: CURLE_RANGE_ERROR with the http 200
    // still readable from the handle.
    CHECK(lwf::download::PlanResumeRecovery(true, false, 200, true) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
    // CURLE_RANGE_ERROR carries no useful response code.
    CHECK(lwf::download::PlanResumeRecovery(true, false, 0, true) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
}

TEST_CASE("a 416 on a resumed transfer goes to the hash gate, not a restart") {
    // Verified on libcurl 8.14.1 (Ubuntu 24.04, 2026-12-21): curl >= 7.75
    // answers a resume at exactly the .part size with HTTP 416 while
    // curl_easy_perform returns CURLE_OK (body suppressed, .part untouched).
    // The .part may be the finished artifact, so the hash gate decides -
    // truncating it would re-download a completable file.
    CHECK(lwf::download::PlanResumeRecovery(true, true, 416, false) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
    // A fresh (non-resumed) 416 is unchanged: without a range request it is
    // not a resume rejection.
    CHECK(lwf::download::PlanResumeRecovery(false, false, 416, false) ==
          lwf::download::ResumeRecovery::kFail);
}

TEST_CASE("the stale-artifact 416 flow restarts exactly once") {
    // The stale-artifact flow, step by step: attempt 1 resumes and gets the
    // 416-verify verdict; the sha256 pin fails; attempt 2 is the one clean
    // fresh restart (resumed = false) and, being fresh, can only proceed to
    // the hash gate or fail - it can never restart again.
    CHECK(lwf::download::PlanResumeRecovery(true, true, 416, false) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
    // Attempt 2, after the truncated restart:
    CHECK(lwf::download::PlanResumeRecovery(false, true, 200, false) ==
          lwf::download::ResumeRecovery::kProceed);
    CHECK(lwf::download::PlanResumeRecovery(false, false, 416, false) ==
          lwf::download::ResumeRecovery::kFail);
}

TEST_CASE("plain transfer failures fail without a restart") {
    // Timeout / connection loss keeps the .part for the next attempt, but
    // never triggers a fresh restart on its own (that is reserved for the
    // range-rejection cases above).
    CHECK(lwf::download::PlanResumeRecovery(false, false, 28, false) ==
          lwf::download::ResumeRecovery::kFail);
    CHECK(lwf::download::PlanResumeRecovery(true, false, 28, false) ==
          lwf::download::ResumeRecovery::kFail);
    // A 416 without a range request is not a resume rejection.
    CHECK(lwf::download::PlanResumeRecovery(false, false, 416, false) ==
          lwf::download::ResumeRecovery::kFail);
}
