#include <doctest/doctest.h>

#include "os/LinuxDownloader.h"

// D-11 (R15-6): unit pins for the resume + disk-preflight decision helpers.
// The helpers are pure and curl-free (they live outside the LWF_HAVE_CURL
// guard in LinuxDownloader.cpp precisely so this file can compile without
// a libcurl dependency); the curl-side wiring around them has no offline
// test surface (CURLOPT_PROTOCOLS_STR is pinned to https, and the suite is
// hermetic - no network, no /home paths, everything in pid-scoped temp
// dirs like tests/test_linux_notifier.cpp).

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
    CHECK(lwf::download::EvaluateDiskPreflight(2 * one_gib, one_gib) ==
          lwf::download::DiskPreflight::kProceed);
    // Strictly greater is the margin: exactly the expected size is not
    // enough (it would also leave nothing for filesystem block rounding).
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

TEST_CASE("a full-body answer to a resume request restarts fresh") {
    // The server ignored the Range header and sent the whole file: appended
    // after the old prefix it can never pass the sha256 gate, so the only
    // safe action is one clean truncated restart.
    CHECK(lwf::download::PlanResumeRecovery(true, true, 200, false) ==
          lwf::download::ResumeRecovery::kRestartFresh);
    CHECK(lwf::download::PlanResumeRecovery(true, true, 204, false) ==
          lwf::download::ResumeRecovery::kRestartFresh);
    // 206 is the only status that means the range was honored.
    CHECK(lwf::download::PlanResumeRecovery(true, true, 200, true) ==
          lwf::download::ResumeRecovery::kRestartFresh);
}

TEST_CASE("a rejected range falls back to verifying the existing part") {
    // HTTP 416 under FAILONERROR: the resume offset was not satisfiable,
    // which for a .part at exactly the file size means the download may
    // already be complete - the hash gate decides, no re-download needed.
    CHECK(lwf::download::PlanResumeRecovery(true, false, 416, true) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
    // CURLE_RANGE_ERROR carries no useful response code.
    CHECK(lwf::download::PlanResumeRecovery(true, false, 0, true) ==
          lwf::download::ResumeRecovery::kVerifyExistingPart);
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
