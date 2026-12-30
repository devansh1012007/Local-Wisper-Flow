// Issue #54 pins for the `stt test` pure layer (cli/SttTest.cpp): the
// refusal gate (consent/key/none-configured), the provider round-trip over
// the scripted transport (OK + failure categories - the fake keeps this
// hermetic; no real network), and the exact output lines the CLI prints.

#include "cli/SttTest.h"
#include "Fakes.h"
#include "stt/cloud/GnaniProvider.h"
#include "stt/cloud/GnaniContract.h"
#include "stt/cloud/LinuxCloudFactory.h"

#include <doctest/doctest.h>

#include <stdexcept>
#include <string>
#include <vector>

using namespace lwf_test;

namespace {

GnaniProviderSettings Settings() {
    GnaniProviderSettings settings;
    settings.api_key_id = "stt-key-id";
    return settings;
}

}  // namespace

TEST_CASE("the gate refuses a local provider with nothing to test") {
    const lwf::cli::SttTestResult result =
        lwf::cli::EvaluateSttTestGate("local", true, true);
    CHECK(result.gate == lwf::cli::SttTestGate::NoProvider);
    CHECK_FALSE(result.attempted);
    CHECK(result.detail == "no cloud provider configured (stt_provider=local)");
    const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] ==
          "stt test: local not tested - no cloud provider configured (stt_provider=local)");
}

TEST_CASE("the gate refuses a cloud provider without consent") {
    const lwf::cli::SttTestResult result =
        lwf::cli::EvaluateSttTestGate("gnani", false, true);
    CHECK(result.gate == lwf::cli::SttTestGate::ConsentMissing);
    CHECK_FALSE(result.attempted);
    CHECK(result.detail == "stt_consent_accepted is false");
    const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "stt test: gnani not tested - stt_consent_accepted is false");
}

TEST_CASE("the gate refuses a cloud provider without an api key") {
    const lwf::cli::SttTestResult result =
        lwf::cli::EvaluateSttTestGate("gnani", true, false);
    CHECK(result.gate == lwf::cli::SttTestGate::ApiKeyMissing);
    CHECK_FALSE(result.attempted);
    CHECK(result.detail == "GNANI_API_KEY is not set");
    const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "stt test: gnani not tested - GNANI_API_KEY is not set");
}

TEST_CASE("the gate refuses an unknown provider name") {
    const lwf::cli::SttTestResult result =
        lwf::cli::EvaluateSttTestGate("not-a-provider", true, true);
    CHECK(result.gate == lwf::cli::SttTestGate::ProviderUnknown);
    CHECK(result.detail == "unknown stt_provider 'not-a-provider'");
}

TEST_CASE("the gate passes a configured, consented, keyed provider") {
    const lwf::cli::SttTestResult result =
        lwf::cli::EvaluateSttTestGate("elevenlabs", true, true);
    CHECK(result.gate == lwf::cli::SttTestGate::CloudConfigured);
    CHECK_FALSE(result.attempted);  // the gate only decides; the round-trip runs separately
}

TEST_CASE("the round-trip reports ok for a green provider answer") {
    ScriptedHttpStep step;
    step.body = R"({"transcript":"clip"})";
    ScriptedHttpTransport transport({step});
    GnaniProvider provider(transport, Settings());

    const lwf::cli::SttTestResult result =
        lwf::cli::RunProviderConnectivityTest("gnani", provider);
    CHECK(result.attempted);
    CHECK(result.ok);
    CHECK(result.gate == lwf::cli::SttTestGate::CloudConfigured);
    CHECK(result.category == SttErrorCategory::None);
    CHECK(result.latency_ms >= 0);
    // Exactly one request (0.1 s of silence is a single clip), carrying a
    // WAV - silence, never real audio.
    // Snapshot once: taking begin()/end() from two separate Requests() calls
    // would pair iterators from two different temporary copies - formally UB
    // and an intermittent length_error on some runs.
    const std::vector<HttpRequest> requests = transport.Requests();
    REQUIRE(requests.size() == 1);
    const std::string body(requests[0].body.begin(), requests[0].body.end());
    CHECK(body.find("RIFF") != std::string::npos);
    CHECK(requests[0].host == GnaniContract::kHost);
    // The output line shape (latency varies; pin the frame around it).
    const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].rfind("stt test: gnani ok (0.1 s silence round-trip, latency ", 0) == 0);
    CHECK(lines[0].find(" ms)") != std::string::npos);
}

TEST_CASE("the round-trip maps transport failures to redacted categories") {
    // timeout (transport-level)
    {
        ScriptedHttpStep step;
        step.throw_timeout = true;
        ScriptedHttpTransport transport({step});
        GnaniProvider provider(transport, Settings());
        const lwf::cli::SttTestResult result =
            lwf::cli::RunProviderConnectivityTest("gnani", provider);
        CHECK(result.attempted);
        CHECK_FALSE(result.ok);
        CHECK(result.category == SttErrorCategory::Timeout);
        const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
        REQUIRE(lines.size() == 2);
        CHECK(lines[0].rfind("stt test: gnani failed (category=timeout, latency ", 0) == 0);
        CHECK(lines[1] == "  dictations fall back to local whisper with the same category");
    }
    // network (transport-level)
    {
        ScriptedHttpStep step;
        step.throw_network = true;
        ScriptedHttpTransport transport({step});
        GnaniProvider provider(transport, Settings());
        const lwf::cli::SttTestResult result =
            lwf::cli::RunProviderConnectivityTest("gnani", provider);
        CHECK_FALSE(result.ok);
        CHECK(result.category == SttErrorCategory::Network);
    }
    // auth (a 401 answer from the vendor)
    {
        ScriptedHttpStep step;
        step.status = 401;
        step.body = R"({"error":"key rejected"})";
        ScriptedHttpTransport transport({step});
        GnaniProvider provider(transport, Settings());
        const lwf::cli::SttTestResult result =
            lwf::cli::RunProviderConnectivityTest("gnani", provider);
        CHECK_FALSE(result.ok);
        CHECK(result.category == SttErrorCategory::Auth);
        const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
        REQUIRE(lines.size() == 2);
        CHECK(lines[0].rfind("stt test: gnani failed (category=auth, latency ", 0) == 0);
    }
    // server (a 500 answer)
    {
        ScriptedHttpStep step;
        step.status = 500;
        ScriptedHttpTransport transport({step});
        GnaniProvider provider(transport, Settings());
        const lwf::cli::SttTestResult result =
            lwf::cli::RunProviderConnectivityTest("gnani", provider);
        CHECK_FALSE(result.ok);
        CHECK(result.category == SttErrorCategory::Server);
    }
}

TEST_CASE("a provider that throws reports a failed test, not a crash") {
    // Providers never throw for wire failures; this pins that a construction
    // or contract error still answers as a failed test with the Unknown
    // category (and nothing from the exception text is echoed).
    class ThrowingProvider final : public ISttProvider {
    public:
        SttTranscription Transcribe(const std::vector<float>&, const SttCancelCheck&) override {
            throw std::runtime_error("explosive secret detail");
        }
    };
    ThrowingProvider provider;
    const lwf::cli::SttTestResult result =
        lwf::cli::RunProviderConnectivityTest("muse", provider);
    CHECK(result.attempted);
    CHECK_FALSE(result.ok);
    CHECK(result.category == SttErrorCategory::Unknown);
    const std::vector<std::string> lines = lwf::cli::FormatSttTestLines(result);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].rfind("stt test: muse failed (category=unknown, latency ", 0) == 0);
    CHECK(lines[0].find("explosive secret detail") == std::string::npos);
}

TEST_CASE("linux cloud factory resolves contract hosts and rejects local or unknown providers") {
    CHECK(lwf::cloud::CloudProviderHost("gnani") == GnaniContract::kHost);
    CHECK_FALSE(lwf::cloud::CloudProviderHost("elevenlabs").empty());
    CHECK_FALSE(lwf::cloud::CloudProviderHost("muse").empty());
    CHECK(lwf::cloud::CloudProviderHost("local").empty());
    CHECK(lwf::cloud::CloudProviderHost("bogus").empty());

    const auto local_bundle =
        lwf::cloud::BuildLinuxCloudProvider("local", false, "", "en", 5000, 2, {});
    CHECK(local_bundle.provider == nullptr);
    CHECK(local_bundle.status_message.find("local") != std::string::npos);

    const auto unknown_bundle =
        lwf::cloud::BuildLinuxCloudProvider("bogus", true, "k", "en", 5000, 2, {});
    CHECK(unknown_bundle.provider == nullptr);
    CHECK(unknown_bundle.status_message.find("unknown") != std::string::npos);
}

TEST_CASE("BuildLinuxCloudProvider enforces consent/key gates and handles extreme limits") {
    const auto no_consent = lwf::cloud::BuildLinuxCloudProvider(
        "elevenlabs", /*consent_accepted=*/false, "secret-key", "en", 15000, 40, {});
    CHECK(no_consent.provider == nullptr);
    CHECK_FALSE(no_consent.status_message.empty());
    CHECK(no_consent.status_message.find("secret-key") == std::string::npos);

    const auto no_key = lwf::cloud::BuildLinuxCloudProvider(
        "elevenlabs", /*consent_accepted=*/true, "", "en", -500, 999999, {});
    CHECK(no_key.provider == nullptr);
    CHECK_FALSE(no_key.status_message.empty());
}
