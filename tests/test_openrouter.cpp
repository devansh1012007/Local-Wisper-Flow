#include <doctest/doctest.h>

#include "Fakes.h"
#include "llm/OpenRouterContract.h"
#include "llm/OpenRouterModels.h"
#include "llm/OpenRouterProvider.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// N-3 (Wave-3 deferred-issues burndown, 2026-12-21): wired tests for the
// OpenRouter LLM provider (CL-J / commit f7e53e7 hardened it: Get seam,
// cancelable Post, chat template, 30s timeout, finish_reason). Every canned
// response follows src/llm/OpenRouterContract.h (vendor docs checked
// 2026-11-07) and everything runs hermetically through the IHttpTransport
// fakes in tests/Fakes.h - no network, deterministic.

using namespace lwf_test;

namespace {

OpenRouterSettings Settings() {
    OpenRouterSettings settings;
    settings.api_key = "or-secret-key";
    settings.model = "vendor/model-a";
    return settings;
}

std::string SuccessBody() {
    return R"({"id":"chatcmpl-1","object":"chat.completion","created":1700000000,"model":"vendor/model-a","choices":[{"index":0,"message":{"role":"assistant","content":"cleaned transcript"},"finish_reason":"stop"}]})";
}

std::string BodyWithFinishReason(const std::string& finish_reason) {
    if (finish_reason.empty()) {
        return R"({"id":"c","choices":[{"index":0,"message":{"role":"assistant","content":"no finish"}}]})";
    }
    return R"({"id":"c","choices":[{"index":0,"message":{"role":"assistant","content":"no finish"},)"
           R"("finish_reason":")" + finish_reason + R"("}]})";
}

struct RunResult {
    std::string content;
    OpenRouterOutcome outcome;
};

RunResult RunOnce(IHttpTransport& transport, const std::string& text = "hello",
                  const std::string& system_prompt = "be terse") {
    OpenRouterProvider provider(transport, Settings());
    RunResult result;
    result.content = provider.Process(text, system_prompt);
    result.outcome = provider.LastOutcome();
    return result;
}

// Transports without a Get override keep source compatibility with the base
// class default, which throws; the models fetch must map that to Network.
class PostOnlyTransport final : public IHttpTransport {
public:
    HttpResponse Post(const HttpRequest&) override { return {}; }
};

// Pins the provider's post-Post cancel check (R19-2): a RequestCancel that
// lands while the transfer is completing must make the provider discard the
// response and surface Cancelled. The seam passes the provider's own flag as
// a const pointer, so the fake flips it through a const_cast - the flag
// object itself is the provider's non-const member, never actually const.
class CancelMidPostTransport final : public IHttpTransport {
public:
    CancelMidPostTransport(int status, std::string body)
        : status_(status), body_(std::move(body)) {}

    HttpResponse Post(const HttpRequest&) override { return Canned(); }

    HttpResponse Post(const HttpRequest&, const std::atomic<bool>* cancel) override {
        if (cancel != nullptr) {
            const_cast<std::atomic<bool>*>(cancel)->store(true);
        }
        return Canned();
    }

private:
    HttpResponse Canned() const {
        HttpResponse response;
        response.status = status_;
        response.body.assign(body_.begin(), body_.end());
        return response;
    }

    int status_;
    std::string body_;
};

}  // namespace

TEST_CASE("openrouter provider requires an api key and a model") {
    ScriptedHttpTransport transport({});
    OpenRouterSettings settings = Settings();
    settings.api_key.clear();
    CHECK_THROWS_AS(OpenRouterProvider(transport, settings), std::runtime_error);
    settings.api_key = "or-secret-key";
    settings.model.clear();
    CHECK_THROWS_AS(OpenRouterProvider(transport, settings), std::runtime_error);
}

// Chat template (CL-J): host, path, bearer auth, JSON content type, and the
// documented {model, messages:[{role,content}...]} body.
TEST_CASE("openrouter provider sends the documented chat template") {
    ScriptedHttpTransport transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterProvider provider(transport, Settings());
    CHECK(provider.Process("hello world", "be terse") == "cleaned transcript");
    REQUIRE(transport.Requests().size() == 1);
    const HttpRequest request = transport.Requests()[0];
    CHECK(request.host == OpenRouterContract::kHost);
    CHECK(request.path == OpenRouterContract::kPath);
    REQUIRE(request.headers.size() == 1);
    CHECK(request.headers[0].first == OpenRouterContract::kApiKeyHeader);
    CHECK(request.headers[0].second == "Bearer or-secret-key");
    CHECK(request.content_type == OpenRouterContract::kContentType);

    const nlohmann::json body = nlohmann::json::parse(request.body.begin(), request.body.end());
    REQUIRE(body.is_object());
    CHECK(body.size() == 2);
    CHECK(body.at(OpenRouterContract::kModelField) == "vendor/model-a");
    const nlohmann::json& messages = body.at(OpenRouterContract::kMessagesField);
    REQUIRE(messages.is_array());
    CHECK(messages.size() == 2);
    CHECK(messages[0].at(OpenRouterContract::kRoleField) == OpenRouterContract::kSystemRole);
    CHECK(messages[0].at(OpenRouterContract::kContentField) == "be terse");
    CHECK(messages[1].at(OpenRouterContract::kRoleField) == OpenRouterContract::kUserRole);
    CHECK(messages[1].at(OpenRouterContract::kContentField) == "hello world");
}

TEST_CASE("openrouter provider omits the system message when the system prompt is empty") {
    ScriptedHttpTransport transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterProvider provider(transport, Settings());
    CHECK(provider.Process("hello world", "") == "cleaned transcript");
    REQUIRE(transport.Requests().size() == 1);
    const HttpRequest request = transport.Requests()[0];
    const nlohmann::json body = nlohmann::json::parse(request.body.begin(), request.body.end());
    const nlohmann::json& messages = body.at(OpenRouterContract::kMessagesField);
    REQUIRE(messages.is_array());
    CHECK(messages.size() == 1);
    CHECK(messages[0].at(OpenRouterContract::kRoleField) == OpenRouterContract::kUserRole);
    CHECK(messages[0].at(OpenRouterContract::kContentField) == "hello world");
}

// 30s timeout (CL-J): the provider expresses its timeout through the
// transport request; the contract default is 30000 ms.
TEST_CASE("openrouter provider requests the documented 30s timeout") {
    ScriptedHttpTransport transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterProvider provider(transport, Settings());
    CHECK(provider.Process("hello", "") == "cleaned transcript");
    REQUIRE(transport.Requests().size() == 1);
    CHECK(transport.Requests()[0].timeout_ms == OpenRouterContract::kDefaultTimeoutMs);
    CHECK(OpenRouterContract::kDefaultTimeoutMs == 30000);
}

TEST_CASE("openrouter provider honors timeout overrides and falls back to the default") {
    ScriptedHttpTransport transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterSettings settings = Settings();
    settings.timeout_ms = 12345;
    OpenRouterProvider provider(transport, settings);
    CHECK(provider.Process("hello", "") == "cleaned transcript");
    REQUIRE(transport.Requests().size() == 1);
    CHECK(transport.Requests()[0].timeout_ms == 12345);

    ScriptedHttpTransport zero_transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterSettings zero_settings = Settings();
    zero_settings.timeout_ms = 0;
    OpenRouterProvider zero_provider(zero_transport, zero_settings);
    zero_provider.Process("hello", "");
    REQUIRE(zero_transport.Requests().size() == 1);
    CHECK(zero_transport.Requests()[0].timeout_ms == OpenRouterContract::kDefaultTimeoutMs);
}

TEST_CASE("openrouter provider returns the assistant message and records the outcome") {
    ScriptedHttpTransport transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterProvider provider(transport, Settings());
    const std::string content = provider.Process("hello world", "be terse");
    CHECK(content == "cleaned transcript");
    const OpenRouterOutcome outcome = provider.LastOutcome();
    CHECK(outcome.error == OpenRouterError::None);
    CHECK(outcome.http_status == 200);
    CHECK(outcome.request_id == "chatcmpl-1");
    CHECK(outcome.bytes_sent > 0);
    CHECK(outcome.bytes_received > 0);
    CHECK(outcome.latency.count() >= 0);
}

TEST_CASE("openrouter provider falls back to the legacy text field") {
    ScriptedHttpTransport transport({ScriptedHttpStep{
        200, R"({"id":"cmpl-2","choices":[{"index":0,"text":"legacy text","finish_reason":"stop"}]})"}});
    const RunResult result = RunOnce(transport);
    CHECK(result.content == "legacy text");
    CHECK(result.outcome.error == OpenRouterError::None);
}

TEST_CASE("openrouter provider returns content for stop and absent finish reasons") {
    ScriptedHttpTransport stop_transport({ScriptedHttpStep{200, BodyWithFinishReason("stop")}});
    const RunResult stop_result = RunOnce(stop_transport);
    CHECK(stop_result.content == "no finish");
    CHECK(stop_result.outcome.error == OpenRouterError::None);

    ScriptedHttpTransport absent_transport({ScriptedHttpStep{200, BodyWithFinishReason("")}});
    const RunResult absent_result = RunOnce(absent_transport);
    CHECK(absent_result.content == "no finish");
    CHECK(absent_result.outcome.error == OpenRouterError::None);

    // An empty content string is still a documented success.
    ScriptedHttpTransport empty_transport(
        {ScriptedHttpStep{200, R"({"choices":[{"message":{"role":"assistant","content":""},)"
                                R"("finish_reason":"stop"}]})"}});
    const RunResult empty_result = RunOnce(empty_transport);
    CHECK(empty_result.content.empty());
    CHECK(empty_result.outcome.error == OpenRouterError::None);
    CHECK(empty_result.outcome.http_status == 200);
}

// finish_reason (CL-J): "length" and "content_filter" are truncated output
// and must not pass as clean successes (R19-5).
TEST_CASE("openrouter provider treats length and content_filter finish reasons as incomplete") {
    ScriptedHttpTransport length_transport(
        {ScriptedHttpStep{200, R"({"id":"c1","choices":[{"index":0,"message":{"role":"assistant",)"
                               R"("content":"partial output"},"finish_reason":"length"}]})"}});
    const RunResult length_result = RunOnce(length_transport);
    CHECK(length_result.content.empty());
    CHECK(length_result.outcome.error == OpenRouterError::Malformed);
    CHECK(length_result.outcome.detail == "incomplete completion: finish_reason=length");

    ScriptedHttpTransport filter_transport(
        {ScriptedHttpStep{200, R"({"id":"c2","choices":[{"index":0,"message":{"role":"assistant",)"
                               R"("content":"partial output"},"finish_reason":"content_filter"}]})"}});
    const RunResult filter_result = RunOnce(filter_transport);
    CHECK(filter_result.content.empty());
    CHECK(filter_result.outcome.error == OpenRouterError::Malformed);
    CHECK(filter_result.outcome.detail == "incomplete completion: finish_reason=content_filter");
}

// Error taxonomy: vendor error_type metadata wins, then the HTTP status
// fallback; the vendor message is kept as the (redacted) detail.
TEST_CASE("openrouter provider classifies documented vendor error types") {
    struct ErrorCase {
        int status;
        const char* body;
        OpenRouterError expected;
        const char* detail_part;
    };
    const std::vector<ErrorCase> cases = {
        {401,
         R"({"error":{"message":"no auth credentials found","metadata":{"error_type":"authentication"}},"id":"req-401"})",
         OpenRouterError::Auth, "no auth credentials found"},
        {402,
         R"({"error":{"message":"insufficient credits","metadata":{"error_type":"payment_required"}}})",
         OpenRouterError::Auth, "insufficient credits"},
        {429,
         R"({"error":{"message":"rate limited","metadata":{"error_type":"rate_limit_exceeded"}}})",
         OpenRouterError::RateLimited, "rate limited"},
        {413,
         R"({"error":{"message":"payload too large","metadata":{"error_type":"payload_too_large"}}})",
         OpenRouterError::InvalidRequest, "payload too large"},
        {400,
         R"({"error":{"message":"context too long","metadata":{"error_type":"context_length_exceeded"}}})",
         OpenRouterError::InvalidRequest, "context too long"},
        // Unmapped vendor type falls back to the status mapping.
        {400,
         R"({"error":{"message":"moderation blocked","metadata":{"error_type":"moderation_blocked"}}})",
         OpenRouterError::InvalidRequest, "moderation blocked"},
        {403, R"({"error":"forbidden"})", OpenRouterError::Auth, "forbidden"},
        {408, "", OpenRouterError::Timeout, "request failed"},
        {503,
         R"({"error":{"message":"upstream overloaded","metadata":{"error_type":"provider_overloaded"}}})",
         OpenRouterError::Server, "upstream overloaded"},
        {402, R"({"error":{"code":"insufficient_credits"}})", OpenRouterError::Auth,
         "insufficient_credits"},
        {500, R"({"message":"upstream error"})", OpenRouterError::Server, "upstream error"},
        {500, R"({"detail":"upstream down"})", OpenRouterError::Server, "upstream down"},
    };
    for (const ErrorCase& ec : cases) {
        CAPTURE(ec.status);
        CAPTURE(ec.body);
        ScriptedHttpTransport transport({ScriptedHttpStep{ec.status, ec.body}});
        const RunResult result = RunOnce(transport);
        CHECK(result.content.empty());
        CHECK(result.outcome.error == ec.expected);
        CHECK(result.outcome.http_status == ec.status);
        CHECK(result.outcome.detail.find(ec.detail_part) != std::string::npos);
        CHECK(result.outcome.bytes_sent > 0);
    }
}

// The vendor error_type beats the HTTP status mapping (503 would map to
// Server, but a typed "timeout" error is a Timeout).
TEST_CASE("openrouter provider prefers the vendor error type over the status code") {
    ScriptedHttpTransport transport(
        {ScriptedHttpStep{503, R"({"error":{"message":"provider timed out",)"
                               R"("metadata":{"error_type":"timeout"}}})"}});
    const RunResult result = RunOnce(transport);
    CHECK(result.content.empty());
    CHECK(result.outcome.error == OpenRouterError::Timeout);
    CHECK(result.outcome.detail == "provider timed out");
}

TEST_CASE("openrouter provider records the vendor request id from error bodies") {
    ScriptedHttpTransport transport(
        {ScriptedHttpStep{401, R"({"error":{"message":"denied","metadata":)"
                               R"({"error_type":"authentication"}},"id":"req-401"})"}});
    const RunResult result = RunOnce(transport);
    CHECK(result.outcome.error == OpenRouterError::Auth);
    CHECK(result.outcome.request_id == "req-401");
}

TEST_CASE("openrouter provider classifies an error object inside a 200 body") {
    ScriptedHttpTransport transport(
        {ScriptedHttpStep{200, R"({"id":"chatcmpl-9","error":{"message":"upstream disconnected",)"
                               R"("metadata":{"error_type":"provider_overloaded"}}})"}});
    const RunResult result = RunOnce(transport);
    CHECK(result.content.empty());
    CHECK(result.outcome.error == OpenRouterError::Server);
    CHECK(result.outcome.detail == "upstream disconnected");
    CHECK(result.outcome.request_id == "chatcmpl-9");

    // An error object without metadata has no vendor type on a 200, so the
    // status mapping yields Unknown.
    ScriptedHttpTransport untyped_transport({ScriptedHttpStep{200, R"({"error":"boom"})"}});
    const RunResult untyped = RunOnce(untyped_transport);
    CHECK(untyped.content.empty());
    CHECK(untyped.outcome.error == OpenRouterError::Unknown);
    CHECK(untyped.outcome.detail == "boom");
}

TEST_CASE("openrouter provider classifies a per-choice error object") {
    ScriptedHttpTransport transport(
        {ScriptedHttpStep{200, R"({"id":"chatcmpl-10","choices":[{"error":{"message":"model refused",)"
                               R"("metadata":{"error_type":"refusal"}}}]})"}});
    const RunResult result = RunOnce(transport);
    CHECK(result.content.empty());
    CHECK(result.outcome.error == OpenRouterError::Auth);
    CHECK(result.outcome.detail == "model refused");
    CHECK(result.outcome.request_id == "chatcmpl-10");
}

TEST_CASE("openrouter provider rejects malformed success bodies") {
    struct MalformedCase {
        const char* body;
        const char* detail_part;
    };
    const std::vector<MalformedCase> cases = {
        {"not-json-at-all", "unparseable response body"},
        {"[1,2,3]", "success body is not a JSON object"},
        {R"({"id":"x"})", "no choices field in success body"},
        {R"({"choices":[]})", "no choices field in success body"},
        {R"({"choices":["nope"]})", "choice is not a JSON object"},
        {R"({"choices":[{"message":{"role":"assistant","content":null}}]})",
         "empty content in success body"},
        {R"({"choices":[{"finish_reason":"stop"}]})", "no content field in success body"},
    };
    for (const MalformedCase& mc : cases) {
        CAPTURE(mc.body);
        ScriptedHttpTransport transport({ScriptedHttpStep{200, mc.body}});
        const RunResult result = RunOnce(transport);
        CHECK(result.content.empty());
        CHECK(result.outcome.error == OpenRouterError::Malformed);
        CHECK(result.outcome.http_status == 200);
        CHECK(result.outcome.detail.find(mc.detail_part) != std::string::npos);
    }
}

TEST_CASE("openrouter provider maps transport timeouts and network failures") {
    ScriptedHttpStep timeout_step;
    timeout_step.throw_timeout = true;
    ScriptedHttpTransport timeout_transport({timeout_step});
    const RunResult timeout_result = RunOnce(timeout_transport);
    CHECK(timeout_result.content.empty());
    CHECK(timeout_result.outcome.error == OpenRouterError::Timeout);
    CHECK(timeout_result.outcome.detail == "timed out");
    CHECK(timeout_result.outcome.bytes_sent > 0);

    ScriptedHttpStep network_step;
    network_step.throw_network = true;
    ScriptedHttpTransport network_transport({network_step});
    const RunResult network_result = RunOnce(network_transport);
    CHECK(network_result.content.empty());
    CHECK(network_result.outcome.error == OpenRouterError::Network);
    CHECK(network_result.outcome.detail == "connection reset");
}

TEST_CASE("openrouter provider redacts the api key from failure details") {
    ScriptedHttpTransport echo_transport(
        {ScriptedHttpStep{401, R"({"error":{"message":"bad bearer or-secret-key token"}})"}});
    const RunResult echo = RunOnce(echo_transport);
    CHECK(echo.outcome.error == OpenRouterError::Auth);
    CHECK(echo.outcome.detail == "bad bearer [redacted] token");

    // A decoded newline turns the message into header lines the auth-value
    // redactor folds (Authorization: ... -> "Authorization: [redacted]").
    ScriptedHttpTransport header_transport(
        {ScriptedHttpStep{401, R"({"error":{"message":"denied\nAuthorization: Bearer or-secret-key\n"}})"}});
    const RunResult header = RunOnce(header_transport);
    CHECK(header.outcome.error == OpenRouterError::Auth);
    CHECK(header.outcome.detail.find("denied") != std::string::npos);
    CHECK(header.outcome.detail.find("Authorization: [redacted]") != std::string::npos);
    CHECK(header.outcome.detail.find("or-secret-key") == std::string::npos);
}

TEST_CASE("openrouter provider skips the transport for empty text") {
    ScriptedHttpTransport transport({});
    OpenRouterProvider provider(transport, Settings());
    CHECK(provider.Process("", "be terse").empty());
    CHECK(provider.LastOutcome().error == OpenRouterError::None);
    CHECK(transport.entered() == 0);
}

TEST_CASE("openrouter provider clears a stale cancel before the next request") {
    ScriptedHttpTransport transport({ScriptedHttpStep{200, SuccessBody()}});
    OpenRouterProvider provider(transport, Settings());
    provider.RequestCancel();
    CHECK(provider.Process("hello", "be terse") == "cleaned transcript");
    CHECK(provider.LastOutcome().error == OpenRouterError::None);
    REQUIRE(transport.Requests().size() == 1);
}

TEST_CASE("openrouter provider reports busy while a request is in flight") {
    ScriptedHttpStep step;
    step.body = SuccessBody();
    step.wait_for_release = true;
    ScriptedHttpTransport transport({step});
    OpenRouterProvider provider(transport, Settings());

    std::string in_flight;
    std::thread worker([&in_flight, &provider] { in_flight = provider.Process("hello", "be terse"); });
    const bool entered = transport.WaitForEntered(10000);
    // The entered==false skip is backstopped by the REQUIRE after join.
    std::future<std::string> busy_probe;
    bool probe_ready = false;
    if (entered) {
        // RV-W6 nit: the probe runs on its own thread behind a bounded wait -
        // if try_to_lock ever regressed into a blocking lock, an unbounded
        // main-thread probe would deadlock here (main blocked on the provider
        // mutex, worker blocked on Release) instead of failing.
        busy_probe = std::async(std::launch::async, [&provider] {
            return provider.Process("hello", "be terse");
        });
        probe_ready =
            busy_probe.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        CHECK(probe_ready);
        if (probe_ready) {
            const std::string busy = busy_probe.get();
            CHECK(busy.empty());
            CHECK(provider.LastOutcome().error == OpenRouterError::Busy);
            CHECK(provider.LastOutcome().detail == "previous request still in flight");
        }
    }
    transport.Release();
    worker.join();
    if (entered && !probe_ready) {
        // After Release() the in-flight call finishes on its own (busy
        // rejection or a mapped transport error - Process catches both), so
        // the future completes without rethrowing; drain it so nothing
        // outlives the reads below.
        (void)busy_probe.get();
    }
    REQUIRE(entered);
    CHECK(in_flight == "cleaned transcript");
    CHECK(provider.LastOutcome().error == OpenRouterError::None);
    CHECK(provider.LastOutcome().http_status == 200);
}

// Cancelable Post (CL-J, R19-2): RequestCancel while the transfer is hung
// aborts it promptly and the provider classifies the outcome as Cancelled.
TEST_CASE("openrouter provider unwedges a hung transfer when cancel lands mid-post") {
    ScriptedHttpStep step;
    step.abort_on_cancel = true;
    ScriptedHttpTransport transport({step});
    OpenRouterProvider provider(transport, Settings());

    std::string content;
    std::thread worker([&content, &provider] { content = provider.Process("hello", "be terse"); });
    const bool entered = transport.WaitForEntered(10000);
    if (entered) {
        provider.RequestCancel();
    }
    worker.join();
    REQUIRE(entered);
    CHECK(content.empty());
    const OpenRouterOutcome outcome = provider.LastOutcome();
    CHECK(outcome.error == OpenRouterError::Cancelled);
    CHECK(outcome.detail == "transfer aborted by cancel");
    CHECK(outcome.bytes_sent > 0);
    CHECK(outcome.bytes_received == 0);
}

TEST_CASE("openrouter provider reports cancelled when the token lands while the response completes") {
    CancelMidPostTransport transport(200, SuccessBody());
    OpenRouterProvider provider(transport, Settings());
    CHECK(provider.Process("hello", "be terse").empty());
    const OpenRouterOutcome outcome = provider.LastOutcome();
    CHECK(outcome.error == OpenRouterError::Cancelled);
    CHECK(outcome.detail == "cancelled");
    CHECK(outcome.http_status == 200);
    CHECK(outcome.bytes_received > 0);
}

// Get seam (CL-J, R19-1): the models listing through OpenRouterModels.
TEST_CASE("openrouter models fetch requests the documented models endpoint") {
    ScriptedHttpTransport transport(
        {ScriptedHttpStep{200, R"({"data":[{"id":"a-1/model"}]})"}});
    const OpenRouterModels::ModelList result =
        OpenRouterModels::FetchOpenRouterModels(transport, "or-secret-key");
    CHECK(result.status == OpenRouterModels::FetchStatus::Ok);
    REQUIRE(transport.Requests().size() == 1);
    const HttpRequest request = transport.Requests()[0];
    CHECK(request.host == OpenRouterContract::kHost);
    CHECK(request.path == OpenRouterContract::kModelsPath);
    REQUIRE(request.headers.size() == 1);
    CHECK(request.headers[0].first == OpenRouterContract::kApiKeyHeader);
    CHECK(request.headers[0].second == "Bearer or-secret-key");
    CHECK(request.content_type.empty());
    CHECK(request.body.empty());
    CHECK(request.timeout_ms == OpenRouterContract::kDefaultTimeoutMs);
}

TEST_CASE("openrouter models fetch omits the auth header without a key") {
    ScriptedHttpTransport transport(
        {ScriptedHttpStep{200, R"({"data":[{"id":"a-1/model"}]})"}});
    const OpenRouterModels::ModelList result = OpenRouterModels::FetchOpenRouterModels(transport, "");
    CHECK(result.status == OpenRouterModels::FetchStatus::Ok);
    REQUIRE(transport.Requests().size() == 1);
    CHECK(transport.Requests()[0].headers.empty());
}

TEST_CASE("openrouter models fetch dedupes and sorts ids case-insensitively") {
    ScriptedHttpTransport transport({ScriptedHttpStep{
        200,
        R"({"data":[{"id":"z-9/model"},{"id":"a-1/model"},{"id":"a-1/model"},{"other":1},)"
        R"({"id":42},{"id":"B-Model"}]})"}});
    const OpenRouterModels::ModelList result =
        OpenRouterModels::FetchOpenRouterModels(transport, "or-secret-key");
    REQUIRE(result.status == OpenRouterModels::FetchStatus::Ok);
    REQUIRE(result.modelIds.size() == 3);
    CHECK(result.modelIds[0] == "a-1/model");
    CHECK(result.modelIds[1] == "B-Model");
    CHECK(result.modelIds[2] == "z-9/model");
    CHECK(result.errorDetail.empty());
}

TEST_CASE("openrouter models fetch maps failures") {
    ScriptedHttpTransport not_ok_transport(
        {ScriptedHttpStep{404, R"({"error":{"message":"no such model or-secret-key"}})"}});
    const OpenRouterModels::ModelList not_ok =
        OpenRouterModels::FetchOpenRouterModels(not_ok_transport, "or-secret-key");
    CHECK(not_ok.status == OpenRouterModels::FetchStatus::NonOk);
    CHECK(not_ok.errorDetail.find("no such model") != std::string::npos);
    CHECK(not_ok.errorDetail.find("or-secret-key") == std::string::npos);
    CHECK(not_ok.errorDetail.find("[redacted]") != std::string::npos);

    ScriptedHttpTransport bad_json_transport({ScriptedHttpStep{200, "not-json"}});
    const OpenRouterModels::ModelList bad_json =
        OpenRouterModels::FetchOpenRouterModels(bad_json_transport, "or-secret-key");
    CHECK(bad_json.status == OpenRouterModels::FetchStatus::BadJson);
    CHECK(bad_json.errorDetail == "unparseable response body");

    ScriptedHttpTransport no_data_transport({ScriptedHttpStep{200, R"({"object":"list"})"}});
    const OpenRouterModels::ModelList no_data =
        OpenRouterModels::FetchOpenRouterModels(no_data_transport, "or-secret-key");
    CHECK(no_data.status == OpenRouterModels::FetchStatus::BadJson);
    CHECK(no_data.errorDetail == "missing or invalid data field in response body");

    ScriptedHttpTransport empty_transport({ScriptedHttpStep{200, R"({"data":[]})"}});
    const OpenRouterModels::ModelList empty =
        OpenRouterModels::FetchOpenRouterModels(empty_transport, "or-secret-key");
    CHECK(empty.status == OpenRouterModels::FetchStatus::Empty);
    CHECK(empty.modelIds.empty());
    CHECK(empty.errorDetail.empty());

    ScriptedHttpStep network_step;
    network_step.throw_network = true;
    ScriptedHttpTransport network_transport({network_step});
    const OpenRouterModels::ModelList network =
        OpenRouterModels::FetchOpenRouterModels(network_transport, "or-secret-key");
    CHECK(network.status == OpenRouterModels::FetchStatus::Network);
    CHECK(network.errorDetail == "connection reset");

    PostOnlyTransport post_only;
    const OpenRouterModels::ModelList no_get =
        OpenRouterModels::FetchOpenRouterModels(post_only, "or-secret-key");
    CHECK(no_get.status == OpenRouterModels::FetchStatus::Network);
    CHECK(no_get.errorDetail == "IHttpTransport::Get is not implemented by this transport");
}
