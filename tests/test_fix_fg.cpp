// Post-fix wave FG (STT providers + STT routing) regression pins, 2026-12-21.
//
// Covers the findings fixed in this cluster (see
// docs/agent-ops/20261221-postfix-review/fixes/FG.md for the map):
//   W07-2  a cancel that lands while Post blocks aborts the in-flight cloud
//          request through the R19-2 token seam (poll-function Post bridge)
//   W07-4  the ElevenLabs/Muse request builders reject CRLF api keys like
//          Gnani's R18-4 guard does (mirror pin for Gnani included)
//   W07-5  provider attempt stats and the router's per-decision summary
//          reach the lwf::Log file sink (what `report`/doctor read)
//   W07-6  a non-empty streaming prompt dropped on the cloud path is
//          surfaced with a debug log (parity with the removed gRPC
//          provider, R17-5)
//   W03-5  a failed cloud attempt blocks cloud for the REST of the
//          utterance; a new utterance starts clean (README's fallback
//          promise), local serving every segment meanwhile
//
// Style follows tests/stt_router_test.cpp / gnani_provider_test.cpp /
// test_fix_fb.cpp: doctest, the IHttpTransport fake seam, the log-file
// ReadAll pattern with the singleton-restore discipline.

#include <doctest/doctest.h>

#include "Fakes.h"
#include "test_env.h"

#include "core/Log.h"
#include "core/SttRouter.h"
#include "core/StreamingDictation.h"
#include "stt/cloud/ElevenLabsProvider.h"
#include "stt/cloud/ElevenLabsRequest.h"
#include "stt/cloud/GnaniProvider.h"
#include "stt/cloud/GnaniRequest.h"
#include "stt/cloud/MuseProvider.h"
#include "stt/cloud/MuseRequest.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lwf_test;

std::string TempDir(const char* name) {
    // W09-3/RV-FT N3: pid-scoped via the shared helper (lwf-<pid>- prefix)
    // so concurrent lwf_tests runs cannot collide.
    const std::string dir = lwf_test::TempPath(std::string("lwf_fix_fg_dir_") + name);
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

std::vector<float> ConstantAudio(std::size_t samples) {
    return std::vector<float>(samples, 0.3f);
}

// --- router seam fakes (mirror tests/stt_router_test.cpp) -----------------

class LocalFake final : public IInferenceProvider {
public:
    std::string Transcribe(const std::vector<float>&) override {
        ++transcribe_calls;
        return "local";
    }

    std::string TranscribeWithPrompt(const std::vector<float>&, const std::string& prompt) override {
        ++prompt_calls;
        last_prompt = prompt;
        return "local:" + prompt;
    }

    std::string ProcessText(const std::string& text, const std::string&) override {
        return "processed:" + text;
    }

    int transcribe_calls = 0;
    int prompt_calls = 0;
    std::string last_prompt;
};

class CloudFake final : public ISttProvider {
public:
    SttTranscription Transcribe(const std::vector<float>&, const SttCancelCheck& check) override {
        ++calls;
        last_cancel_check = check;
        if (script) {
            return script();
        }
        SttTranscription result;
        result.success = true;
        result.text = "cloud";
        return result;
    }

    int calls = 0;
    SttCancelCheck last_cancel_check;
    std::function<SttTranscription()> script;
};

// Issue #20: provider and consent are live sources. `live` is the mutable
// state the sources read - tests mutate it between utterances the way the
// running app's settings writes land in the SettingsStore.
struct LiveRouting {
    std::string provider = "gnani";
    bool consent = true;
    std::string key = "key-1";
};

SttRoutingConfig Routing(LiveRouting& live, const std::string& constructed_provider) {
    SttRoutingConfig config;
    config.cloud_provider_name = constructed_provider;
    config.provider_source = [&live] { return live.provider; };
    config.consent_source = [&live] { return live.consent; };
    config.api_key_source = [&live] { return live.key; };
    return config;
}

struct RouterHarness {
    // Raw observers; the router owns the instances. `live` is declared
    // before `router` so the sources capture fully-initialized state.
    LocalFake* local;
    CloudFake* cloud;
    LiveRouting live;
    SttRouter router;

    RouterHarness(std::string provider, bool consent, std::string key)
        : local(new LocalFake()), cloud(new CloudFake()),
          live{std::move(provider), consent, std::move(key)},
          router(std::unique_ptr<IInferenceProvider>(local),
                 std::unique_ptr<ISttProvider>(cloud), Routing(live, live.provider)) {}
};

SttTranscription CloudFailure(SttErrorCategory category) {
    SttTranscription failure;
    failure.success = false;
    failure.error = category;
    // One wire attempt, the shape the real providers record on a failure
    // (the router's W07-5 summary aggregates exactly these).
    SttAttemptStats attempt;
    attempt.provider = "gnani";
    attempt.error = category;
    failure.attempts.push_back(attempt);
    return failure;
}

SttTranscription CloudCancelled() {
    SttTranscription cancelled;
    cancelled.cancelled = true;
    cancelled.error = SttErrorCategory::Cancelled;
    return cancelled;
}

// --- W07-2 seam fakes ------------------------------------------------------

// Records that the provider handed its polled cancel check into the
// poll-function Post overload, then delegates to the W07-2 default
// implementation (the bridge onto the token-aware overload).
class RecordingTransport final : public IHttpTransport {
public:
    HttpResponse Post(const HttpRequest& request) override {
        ++single_arg_calls;
        (void)request;
        return Canned();
    }

    HttpResponse Post(const HttpRequest& request, const std::function<bool()>& cancel) override {
        ++function_arg_calls;
        saw_cancel = static_cast<bool>(cancel);
        return IHttpTransport::Post(request, cancel);
    }

    int single_arg_calls = 0;
    int function_arg_calls = 0;
    bool saw_cancel = false;

private:
    static HttpResponse Canned() {
        static const std::string body = R"({"transcript":"clip"})";
        HttpResponse response;
        response.status = 200;
        response.body.assign(body.begin(), body.end());
        return response;
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// W07-4: CRLF api keys never reach header composition
// ---------------------------------------------------------------------------

TEST_CASE("W07-4: request builders reject api keys carrying CR/LF") {
    const std::vector<float> pcm = ConstantAudio(160);

    SUBCASE("elevenlabs rejects CRLF keys and keeps clean ones") {
        ElevenLabsRequestOptions options;
        options.model = "scribe_v2";
        for (const char* key : {"fg-el-key\r\nInjected: true", "fg-el-key\r", "fg-el-key\n"}) {
            options.api_key = key;
            CAPTURE(options.api_key);
            CHECK_THROWS_AS(BuildElevenLabsRequest(pcm, 16000, options), std::runtime_error);
        }
        options.api_key = "fg-el-key";
        const HttpRequest request = BuildElevenLabsRequest(pcm, 16000, options);
        REQUIRE(request.headers.size() == 1);
        CHECK(request.headers[0].first == std::string("xi-api-key"));
        CHECK(request.headers[0].second == "fg-el-key");
    }

    SUBCASE("muse rejects CRLF keys and keeps the bearer shape for clean ones") {
        MuseRequestOptions options;
        options.model = "muse-voice-transcribe-1.0";
        for (const char* key : {"fg-muse-key\r\nInjected: true", "fg-muse-key\r",
                                 "fg-muse-key\n"}) {
            options.api_key = key;
            CAPTURE(options.api_key);
            CHECK_THROWS_AS(BuildMuseRequest(pcm, 16000, options), std::runtime_error);
        }
        options.api_key = "fg-muse-key";
        const HttpRequest request = BuildMuseRequest(pcm, 16000, options);
        REQUIRE(request.headers.size() == 1);
        CHECK(request.headers[0].first == std::string("Authorization"));
        CHECK(request.headers[0].second == "Bearer fg-muse-key");
    }

    SUBCASE("gnani keeps its R18-4 guard (the mirror this fix follows)") {
        GnaniRequestOptions options;
        options.model = "prisma-v3.0";
        options.api_key_id = "fg-key-id\r\nInjected: true";
        CHECK_THROWS_AS(BuildGnaniRequest(pcm, 16000, options), std::runtime_error);
        options.api_key_id = "fg-key-id";
        const HttpRequest request = BuildGnaniRequest(pcm, 16000, options);
        REQUIRE(request.headers.size() == 1);
        CHECK(request.headers[0].second == "fg-key-id");
    }
}

// ---------------------------------------------------------------------------
// W03-5: the cloud latch is per utterance, not per Transcribe call
// ---------------------------------------------------------------------------

TEST_CASE("W03-5: after a failed cloud attempt the rest of the utterance stays local") {
    RouterHarness h("gnani", true, "key-1");
    h.cloud->script = [] { return CloudFailure(SttErrorCategory::Auth); };

    // Utterance 1, first call: cloud is attempted and fails -> local serves.
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(ConstantAudio(1600)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 1);

    // Same utterance, next segment: cloud is NOT attempted again (the
    // latch), and local keeps serving every segment.
    h.cloud->script = [] {
        SttTranscription success;
        success.success = true;
        success.text = "cloud";
        return success;
    };
    CHECK(h.router.Transcribe(ConstantAudio(1600)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 2);

    // A new utterance starts clean: cloud is attempted (and may succeed).
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(ConstantAudio(1600)) == "cloud");
    CHECK(h.cloud->calls == 2);
    CHECK(h.local->transcribe_calls == 2);
}

TEST_CASE("W03-5: a cancelled cloud attempt is not a cloud failure (no latch)") {
    RouterHarness h("gnani", true, "key-1");
    h.router.OnUtteranceBegin();
    h.cloud->script = [] { return CloudCancelled(); };
    CHECK(h.router.Transcribe(ConstantAudio(1600)).empty());
    CHECK(h.local->transcribe_calls == 0);

    // Same utterance: a later segment may still try cloud.
    h.cloud->script = [] {
        SttTranscription success;
        success.success = true;
        success.text = "cloud";
        return success;
    };
    CHECK(h.router.Transcribe(ConstantAudio(1600)) == "cloud");
    CHECK(h.cloud->calls == 2);
}

TEST_CASE("W03-5: StreamingDictator flags utterance starts to its provider") {
    class ListeningStt final : public IInferenceProvider, public IUtteranceListener {
    public:
        std::string Transcribe(const std::vector<float>&) override {
            ++transcribes;
            return "seg";
        }

        std::string ProcessText(const std::string&, const std::string&) override { return {}; }

        void OnUtteranceBegin() override { ++begins; }

        int begins = 0;
        int transcribes = 0;
    };

    ListeningStt stt;
    StreamingDictator streamer(stt);
    streamer.Begin();
    streamer.Begin();
    CHECK(stt.begins == 2);
    CHECK(stt.transcribes == 0);

    // The notification is live for real work too: one utterance = one
    // Begin flag plus one Transcribe per committed segment.
    streamer.Begin();
    streamer.CommitSegment(ConstantAudio(1600));
    std::string text;
    REQUIRE(streamer.Finish({}, text));
    CHECK(text == "seg");
    CHECK(stt.begins == 3);
    CHECK(stt.transcribes == 1);
}

TEST_CASE("W03-5: one streaming utterance never re-tries cloud after its first failure") {
    // The production shape: the streamer drives the router segment by
    // segment; only the utterance boundary (Begin) may re-arm cloud. The
    // first segment fails in the cloud (auth), so the second must be
    // served by local, and the NEXT utterance may try cloud again.
    RouterHarness h("gnani", true, "key-1");
    h.cloud->script = [&h] {
        if (h.cloud->calls == 1) {
            return CloudFailure(SttErrorCategory::Auth);
        }
        SttTranscription success;
        success.success = true;
        success.text = "cloud-seg";
        return success;
    };
    StreamingDictator streamer(h.router);

    // Utterance 1: two committed segments.
    streamer.Begin();
    streamer.CommitSegment(ConstantAudio(1600));
    streamer.CommitSegment(ConstantAudio(1600));
    std::string text;
    REQUIRE(streamer.Finish({}, text));
    CHECK(h.cloud->calls == 1);             // cloud tried exactly once
    CHECK(h.local->transcribe_calls == 1);  // segment 1 (empty prompt)
    CHECK(h.local->prompt_calls == 1);      // segment 2 (rolling prompt)

    // Utterance 2: a fresh Begin re-arms cloud; it is tried again.
    streamer.Begin();
    streamer.CommitSegment(ConstantAudio(1600));
    REQUIRE(streamer.Finish({}, text));
    CHECK(h.cloud->calls == 2);
    CHECK(text == "cloud-seg");
}

// ---------------------------------------------------------------------------
// W07-5 / W07-6: the decision + attempt stats reach lwf.log
// ---------------------------------------------------------------------------

TEST_CASE("W07-5: provider attempt stats and router decisions reach lwf.log") {
    const std::string dir = TempDir("log");
    lwf::Log::Init(dir);
    const bool prior_transcript_logging = lwf::Log::TranscriptLogging();
    lwf::Log::SetLevel(lwf::LogLevel::Debug);

    SUBCASE("the provider's [stt] attempt line lands in the log file") {
        ScriptedHttpStep step;
        step.status = 401;
        step.body = R"({"error":"rejected fg-key-id"})";
        ScriptedHttpTransport transport({step});
        GnaniProviderSettings settings;
        settings.api_key_id = "fg-key-id";
        GnaniProvider provider(transport, settings);
        const SttTranscription result = provider.Transcribe(ConstantAudio(16000), {});
        CHECK(!result.success);
        CHECK(result.error == SttErrorCategory::Auth);

        const std::string log = ReadAll(dir + "/lwf.log");
        CHECK(log.find("[stt] provider=gnani") != std::string::npos);
        CHECK(log.find("status=401") != std::string::npos);
        CHECK(log.find("error=auth") != std::string::npos);
        CHECK(log.find("bytes=") != std::string::npos);
        // The log line carries no key material (the field set never grows).
        CHECK(log.find("fg-key-id") == std::string::npos);
    }

    SUBCASE("the router summarizes a failed decision in one line") {
        RouterHarness h("gnani", true, "key-1");
        h.router.OnUtteranceBegin();
        h.cloud->script = [] { return CloudFailure(SttErrorCategory::Auth); };
        CHECK(h.router.Transcribe(ConstantAudio(1600)) == "local");

        const std::string log = ReadAll(dir + "/lwf.log");
        CHECK(log.find("cloud stt failed: provider=gnani attempts=1 category=auth latency_ms=") !=
              std::string::npos);
        CHECK(log.find("falling back to local whisper for this utterance") != std::string::npos);
    }

    SUBCASE("the router notes a blocked segment after an in-utterance failure") {
        RouterHarness h("gnani", true, "key-1");
        h.router.OnUtteranceBegin();
        h.cloud->script = [] { return CloudFailure(SttErrorCategory::Auth); };
        CHECK(h.router.Transcribe(ConstantAudio(1600)) == "local");
        CHECK(h.router.Transcribe(ConstantAudio(1600)) == "local");
        CHECK(ReadAll(dir + "/lwf.log").find(
                  "cloud stt skipped: an earlier attempt failed in this utterance") !=
              std::string::npos);
    }

    SUBCASE("W07-6: a non-empty prompt dropped on the cloud path is logged") {
        RouterHarness h("gnani", true, "key-1");
        h.router.OnUtteranceBegin();
        CHECK(h.router.TranscribeWithPrompt(ConstantAudio(1600), "rolling context") == "cloud");
        CHECK(ReadAll(dir + "/lwf.log").find("cloud stt dropped streaming prompt") !=
              std::string::npos);
    }

    // R23-5 discipline (see test_log.cpp / test_fix_fb.cpp): Log is a
    // process-wide singleton - restore the flags observed on entry so later
    // suites stay quiet.
    lwf::Log::SetTranscriptLogging(prior_transcript_logging);
    lwf::Log::SetLevel(lwf::LogLevel::Info);
}

// ---------------------------------------------------------------------------
// W07-2: in-flight cloud POSTs are cancellable
// ---------------------------------------------------------------------------

TEST_CASE("W07-2: the provider passes its cancel check into the poll-function Post") {
    RecordingTransport transport;
    GnaniProviderSettings settings;
    settings.api_key_id = "fg-key-id";
    GnaniProvider provider(transport, settings);

    // With a live check: the function overload receives it and the default
    // W07-2 bridge forwards through the token overload to the plain Post.
    const SttTranscription ok = provider.Transcribe(ConstantAudio(1600), [] { return false; });
    CHECK(ok.success);
    CHECK(transport.function_arg_calls == 1);
    CHECK(transport.saw_cancel);
    CHECK(transport.single_arg_calls == 1);

    // With a null check: no polling bridge can run, the request still goes
    // out through the single-argument Post (the pre-W07-2 fake shape).
    const SttTranscription plain = provider.Transcribe(ConstantAudio(1600), {});
    CHECK(plain.success);
    CHECK(transport.function_arg_calls == 2);
    CHECK_FALSE(transport.saw_cancel);
    CHECK(transport.single_arg_calls == 2);
}

namespace {

// Shared shape for the three provider-level cancel cases: the transport
// parks in Post until the cancel token flips (ScriptedHttpTransport's
// abort_on_cancel step, the R19-2 pattern), then aborts with the
// Network-kind error the real WinHTTP client raises for a closed handle.
template <typename Provider, typename Settings>
SttTranscription TranscribeUntilCancelled(ScriptedHttpTransport& transport,
                                           const Settings& settings) {
    Provider provider(transport, settings);
    const SttCancelCheck check = [&transport] { return transport.entered() > 0; };
    return provider.Transcribe(ConstantAudio(16000), check);
}

}  // namespace

TEST_CASE("W07-2: a cancel that lands mid-post aborts the in-flight request") {
    ScriptedHttpStep step;
    step.abort_on_cancel = true;
    step.body = R"({"transcript":"clip"})";

    SUBCASE("gnani") {
        ScriptedHttpTransport transport({step});
        GnaniProviderSettings settings;
        settings.api_key_id = "fg-key-id";
        const SttTranscription result = TranscribeUntilCancelled<GnaniProvider>(transport, settings);
        CHECK(result.cancelled);
        CHECK(result.error == SttErrorCategory::Cancelled);
        CHECK(result.text.empty());
        CHECK(transport.Requests().size() == 1);
    }
    SUBCASE("elevenlabs") {
        ScriptedHttpTransport transport({step});
        ElevenLabsProviderSettings settings;
        settings.api_key = "fg-el-key";
        const SttTranscription result =
            TranscribeUntilCancelled<ElevenLabsProvider>(transport, settings);
        CHECK(result.cancelled);
        CHECK(result.error == SttErrorCategory::Cancelled);
        CHECK(result.text.empty());
        CHECK(transport.Requests().size() == 1);
    }
    SUBCASE("muse") {
        ScriptedHttpTransport transport({step});
        MuseProviderSettings settings;
        settings.api_key = "fg-muse-key";
        const SttTranscription result = TranscribeUntilCancelled<MuseProvider>(transport, settings);
        CHECK(result.cancelled);
        CHECK(result.error == SttErrorCategory::Cancelled);
        CHECK(result.text.empty());
        CHECK(transport.Requests().size() == 1);
    }
}

TEST_CASE("W07-2: SttRouter::RequestCancel unwedges a hung cloud transfer") {
    // Full production chain: router -> GnaniProvider -> poll-function Post
    // bridge -> token-aware transport. The cancel arrives from another
    // thread (the engine's) while the transfer is parked inside Post.
    ScriptedHttpStep step;
    step.abort_on_cancel = true;
    step.body = R"({"transcript":"clip"})";
    ScriptedHttpTransport transport({step});
    GnaniProviderSettings settings;
    settings.api_key_id = "fg-key-id";

    LiveRouting live;
    SttRouter router(std::unique_ptr<IInferenceProvider>(new LocalFake()),
                     std::unique_ptr<ISttProvider>(new GnaniProvider(transport, settings)),
                     Routing(live, "gnani"));

    std::string out = "unset";
    std::thread worker([&out, &router] { out = router.Transcribe(ConstantAudio(16000)); });
    const bool entered = transport.WaitForEntered(10000);
    if (entered) {
        router.RequestCancel();
    }
    worker.join();
    REQUIRE(entered);

    // A cancelled dictation is not a cloud failure: empty transcript, no
    // local re-run (the router's pinned contract).
    CHECK(out.empty());
}
