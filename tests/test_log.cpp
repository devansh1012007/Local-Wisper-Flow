#include "core/ErrorCode.h"
#include "core/Log.h"
#include "test_env.h"

#include <doctest/doctest.h>

using lwf::Log;
using lwf::LogLevel;

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

// kink 9: derive from std::filesystem::temp_directory_path() - never
// hardcode "/tmp" (MSVC runners have no such directory). W09-3: the dir is
// pid-scoped so a concurrent lwf_tests run cannot remove_all this
// process's log fixture mid-case.
std::string TempDir(const char* name) {
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         (std::string("lwf_log_") + lwf_test::PidToken() + "_" + name))
            .string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

std::string ReadAll(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

}

TEST_CASE("log writes, rotates and honors level") {
    const std::string dir = TempDir("rotate");
    Log::Init(dir);
    Log::SetRotationLimits(200, 3);
    Log::SetLevel(LogLevel::Debug);
    for (int i = 0; i < 30; ++i) {
        Log::Info("filler line number " + std::to_string(i));
    }

    int files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        (void)entry;
        ++files;
    }
    CHECK(files <= 4);
    CHECK(std::filesystem::exists(dir + "/lwf.log"));
    const std::string active = ReadAll(dir + "/lwf.log");
    CHECK(active.size() <= 400);

    Log::SetLevel(LogLevel::Error);
    Log::Info("this info must not appear");
    CHECK(ReadAll(dir + "/lwf.log").find("must not appear") == std::string::npos);
    Log::Error("this error must appear");
    CHECK(ReadAll(dir + "/lwf.log").find("must appear") != std::string::npos);

    // R23-5: Log is a process-wide singleton shared by every suite in the
    // lwf_tests binary - leave the documented defaults (level Info,
    // rotation 1 MiB / 5 files, per Log::State) instead of the 200-byte
    // rotation limit and Error-only level this case installed.
    Log::SetLevel(LogLevel::Info);
    Log::SetRotationLimits(1024 * 1024, 5);
}

TEST_CASE("transcript text never lands in the log unless opted in") {
    const std::string dir = TempDir("privacy");
    Log::Init(dir);
    const bool prior_transcript_logging = Log::TranscriptLogging();
    Log::SetLevel(LogLevel::Debug);
    Log::SetTranscriptLogging(false);
    Log::Transcript("super secret dictated sentence");
    Log::Info("normal operation line");
    CHECK(ReadAll(dir + "/lwf.log").find("super secret") == std::string::npos);

    Log::SetTranscriptLogging(true);
    Log::Transcript("opted in sentence");
    CHECK(ReadAll(dir + "/lwf.log").find("opted in sentence") != std::string::npos);
    CHECK_FALSE(Log::TranscriptLogging() == false);

    // R23-5: restore the transcript flag observed on entry and the default
    // level so the singleton is not left recording transcripts (and at
    // Debug verbosity) for the rest of the shared binary.
    Log::SetTranscriptLogging(prior_transcript_logging);
    Log::SetLevel(LogLevel::Info);
}

TEST_CASE("every error code has a name and a user message") {
    const ErrorCode codes[] = {
        ErrorCode::MicUnavailable,      ErrorCode::MicLost,
        ErrorCode::ModelMissing,        ErrorCode::ModelLoadFailed,
        ErrorCode::SttFailed,           ErrorCode::LlmFailed,
        ErrorCode::LlmTimeout,          ErrorCode::InjectFailed,
        ErrorCode::InjectBlockedElevated, ErrorCode::ClipboardBusy,
        ErrorCode::HookInstallFailed,   ErrorCode::ConfigCorrupt,
        ErrorCode::DownloadFailed,      ErrorCode::ChecksumMismatch,
        ErrorCode::Unknown,
    };
    for (const ErrorCode code : codes) {
        CHECK(std::string(ToString(code)).size() > 3);
        CHECK(std::string(UserMessage(code)).size() > 3);
    }
    CHECK(std::string(ToString(ErrorCode::Unknown)) == "Unknown");
}
