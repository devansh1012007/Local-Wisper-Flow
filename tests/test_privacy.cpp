#include "Fakes.h"

#include "EngineHarness.h"
#include "core/Log.h"
#include "test_env.h"

#include <chrono>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lwf_test;

// kink 9 / W09-3 pattern from test_log.cpp: pid-scoped temp dir, never a
// hardcoded "/tmp", so a concurrent lwf_tests run cannot collide.
std::string TempDir(const char* name) {
    const std::string dir =
        (std::filesystem::temp_directory_path() /
         (std::string("lwf_privacy_") + lwf_test::PidToken() + "_" + name))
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

}  // namespace

TEST_CASE("audio pcm leaves no file trace in the working directory during dictations") {
    // W09-3: pid-scoped so a concurrent lwf_tests run cannot remove_all (or
    // chdir into) the same base dir; the file-count check below scans this
    // process's own dir only.
    const std::filesystem::path base =
        std::filesystem::temp_directory_path() /
        ("lwf_no_audio_dump_" + lwf_test::PidToken());
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    const std::filesystem::path original = std::filesystem::current_path();
    std::filesystem::current_path(base);

    {
        Harness h;
        h.settings.streaming_stt = true;
        auto engine = MakeEngine(h);
        engine->Start();

        for (int round = 0; round < 3; ++round) {
            engine->PostEvent(EngineEventType::PttPress);
            engine->ProcessOne(0);
            h.vad.SetSpeech(true);
            const std::vector<float> voiced(kChunkSamples, 0.3f);
            for (int i = 0; i < 40; ++i) {
                h.capture.Append(voiced);
                engine->ProcessOne(0);
            }
            h.vad.SetSpeech(false);
            const std::vector<float> silent(kChunkSamples, 0.0f);
            for (int i = 0; i < 4; ++i) {
                h.capture.Append(silent);
                engine->ProcessOne(0);
            }
            engine->PostEvent(EngineEventType::PttRelease);
            engine->ProcessOne(0);
            engine->PostEvent(EngineEventType::Cancel);
            engine->ProcessOne(0);
        }
        engine->Stop();
    }

    std::error_code ec;
    std::filesystem::directory_iterator it(base, ec);
    int files_created = 0;
    if (!ec) {
        for (const std::filesystem::directory_entry& entry : it) {
            if (entry.is_regular_file(ec)) {
                ++files_created;
            }
        }
    }

    std::filesystem::current_path(original);
    std::filesystem::remove_all(base);
    CHECK(files_created == 0);
}

TEST_CASE("partial transcript text never lands in the log") {
    // Issue #52 privacy pin: the live partial transcript is sink-surface
    // payload only (the Windows overlay renders it; the log does not). The
    // streaming path emits it without any Log call, and transcript logging
    // stays behind the double gate (Log::Transcript opt-in + Debug level) -
    // at the default Info level no partial text may appear in any log line.
    const std::string dir = TempDir("partials");
    lwf::Log::Init(dir);
    const bool prior_transcript_logging = lwf::Log::TranscriptLogging();
    lwf::Log::SetLevel(lwf::LogLevel::Info);
    lwf::Log::SetTranscriptLogging(false);
    // Seed one ordinary Info line so the pin cannot pass on an empty file:
    // the log is provably live at Info level while the partial text stays
    // out of every line.
    lwf::Log::Info("privacy pin: logger active at info level");

    {
        Harness h;
        h.stt.transcript = "the quick brown fox partial secret sentence";
        h.settings.streaming_stt = true;
        h.settings.streaming_min_segment_ms = 3000;
        h.settings.streaming_pause_ms = 700;
        auto engine = MakeEngine(h);

        engine->PostEvent(EngineEventType::PttPress);
        engine->ProcessOne(0);
        h.vad.SetSpeech(true);
        const std::vector<float> voiced(kChunkSamples, 0.3f);
        for (int i = 0; i < 100; ++i) {
            h.capture.Append(voiced);
            engine->ProcessOne(0);
        }
        h.vad.SetSpeech(false);
        const std::vector<float> silent(kChunkSamples, 0.0f);
        for (int i = 0; i < 26; ++i) {
            h.capture.Append(silent);
            engine->ProcessOne(0);
        }
        CHECK(engine->StreamedSegments() == 1);
        // The pin is only meaningful if a partial actually flowed to the
        // sink (bounded wait: the streamer transcribes on its own thread).
        bool partial_flowed = false;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        while (std::chrono::steady_clock::now() < deadline) {
            bool non_empty = false;
            for (const std::string& text : h.sink.Partials()) {
                if (!text.empty()) {
                    non_empty = true;
                }
            }
            if (non_empty) {
                partial_flowed = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(partial_flowed);

        engine->PostEvent(EngineEventType::PttRelease);
        engine->ProcessOne(0);
        FinishReleaseHangover(h, *engine);
        REQUIRE_FALSE(h.injector.injected.empty());
    }

    const std::string log = ReadAll(dir + "/lwf.log");
    CHECK(log.find("privacy pin: logger active at info level") != std::string::npos);
    CHECK(log.find("the quick brown fox partial secret sentence") ==
          std::string::npos);

    // R23-5: the Log singleton is shared by every suite in lwf_tests -
    // restore the flags observed on entry instead of leaving the case's
    // state behind.
    lwf::Log::SetTranscriptLogging(prior_transcript_logging);
    lwf::Log::SetLevel(lwf::LogLevel::Info);
}
