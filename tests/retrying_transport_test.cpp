#include <doctest/doctest.h>

#include "stt/cloud/GnaniProvider.h"
#include "stt/cloud/RetryingTransport.h"

#include "Fakes.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// Issue #38: the retry + total-deadline wrapper around IHttpTransport.
// The inner transport is a fake in every case (ScriptedHttpTransport from
// tests/Fakes.h for scripted outcomes, plus one local fake for the timing the
// scripted one cannot stage), so nothing here touches the network - the same
// discipline as the provider tests.

namespace {

using lwf_test::ScriptedHttpStep;
using lwf_test::ScriptedHttpTransport;

constexpr std::chrono::milliseconds kLarge{5000};  // budget: never the binding constraint
constexpr std::chrono::milliseconds kTinyBackoff{1};

HttpRequest Request(int timeout_ms) {
    HttpRequest request;
    request.host = "example.test";
    request.path = "/v1/stt";
    request.timeout_ms = timeout_ms;
    return request;
}

ScriptedHttpStep Status(int status) {
    ScriptedHttpStep step;
    step.status = status;
    return step;
}

// Catches the transport error the wrapper throws for `call` and returns the
// kind (or -1 when nothing was thrown).
template <typename Call>
int ThrownKind(const Call& call) {
    try {
        call();
    } catch (const HttpTransportError& error) {
        return static_cast<int>(error.Kind());
    }
    return -1;
}

// Inner fake whose Post sleeps a fixed time before answering - the one
// behavior ScriptedHttpTransport cannot stage (a slow transfer that outlives
// the wrapper's deadline, the exact shape issue #38 complains about).
// Records the (reduced) timeout it was handed per call.
class SleepingTransport final : public IHttpTransport {
public:
    explicit SleepingTransport(int sleep_ms, int status = 200)
        : sleep_ms_(sleep_ms), status_(status) {}

    HttpResponse Post(const HttpRequest& request) override {
        ++post_count;
        last_timeout_ms = request.timeout_ms;
        std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms_));
        HttpResponse response;
        response.status = status_;
        return response;
    }

    int post_count = 0;
    int last_timeout_ms = 0;

private:
    int sleep_ms_;
    int status_;
};

}  // namespace

TEST_CASE("retries a 429 once with backoff and returns the retried response") {
    ScriptedHttpTransport inner({Status(429), Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    const HttpResponse response = wrapper.Post(Request(1000));
    CHECK(response.status == 200);
    CHECK(inner.Requests().size() == 2);
}

TEST_CASE("retries a network error once and returns the retried response") {
    ScriptedHttpStep reset;
    reset.throw_network = true;
    ScriptedHttpTransport inner({reset, Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    const HttpResponse response = wrapper.Post(Request(1000));
    CHECK(response.status == 200);
    CHECK(inner.Requests().size() == 2);
}

TEST_CASE("retries a 5xx once") {
    ScriptedHttpTransport inner({Status(503), Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    CHECK(wrapper.Post(Request(1000)).status == 200);
    CHECK(inner.Requests().size() == 2);
}

TEST_CASE("does not retry an auth failure") {
    ScriptedHttpTransport inner({Status(401)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    const HttpResponse response = wrapper.Post(Request(1000));
    CHECK(response.status == 401);  // surfaced unretried for the provider to classify
    CHECK(inner.Requests().size() == 1);
}

TEST_CASE("does not retry a timeout error") {
    ScriptedHttpStep timeout_step;
    timeout_step.throw_timeout = true;
    ScriptedHttpTransport inner({timeout_step, Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    CHECK(ThrownKind([&] { wrapper.Post(Request(1000)); }) ==
          static_cast<int>(HttpTransportErrorKind::Timeout));
    CHECK(inner.Requests().size() == 1);
}

TEST_CASE("passes a non-transport exception through unretried") {
    // The script holds one retryable step but exhausts on the second call,
    // which raises std::runtime_error - not a HttpTransportError - and must
    // reach the caller unchanged (the wrapper only retries transport errors).
    ScriptedHttpTransport inner({Status(429)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    CHECK_THROWS_AS(wrapper.Post(Request(1000)), std::runtime_error);
    CHECK(inner.Requests().size() == 2);
}

TEST_CASE("each request gets its own single retry") {
    ScriptedHttpTransport inner({Status(429), Status(200), Status(429), Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    wrapper.BeginUtterance();
    CHECK(wrapper.Post(Request(1000)).status == 200);
    CHECK(wrapper.Post(Request(1000)).status == 200);
    CHECK(inner.Requests().size() == 4);
}

TEST_CASE("skips the retry when the budget cannot cover the backoff") {
    // Attempt 1 succeeds on the wire (a fast 429) but the remaining budget
    // (10 ms) cannot cover the backoff (50 ms): no second request, and the
    // ORIGINAL 429 response surfaces for the provider to classify.
    ScriptedHttpTransport inner({Status(429), Status(200)});
    RetryingTransport wrapper(inner, std::chrono::milliseconds(10),
                              std::chrono::milliseconds(50));
    const HttpResponse response = wrapper.Post(Request(1000));
    CHECK(response.status == 429);
    CHECK(inner.Requests().size() == 1);
}

TEST_CASE("fails with Timeout when the deadline is exhausted before the request") {
    ScriptedHttpTransport inner({Status(200)});
    RetryingTransport wrapper(inner, std::chrono::milliseconds{0}, kTinyBackoff);
    wrapper.BeginUtterance();
    CHECK(ThrownKind([&] { wrapper.Post(Request(1000)); }) ==
          static_cast<int>(HttpTransportErrorKind::Timeout));
    CHECK(inner.Requests().empty());  // never touched the wire
}

TEST_CASE("arms the deadline lazily when no BeginUtterance call arrives") {
    // Same wrapper, no BeginUtterance(): the first Post arms the budget, so
    // the wrapper still enforces it across the utterance.
    SleepingTransport inner(25);
    RetryingTransport wrapper(inner, std::chrono::milliseconds(40), kTinyBackoff);
    CHECK(wrapper.Post(Request(1000)).status == 200);  // 25 ms spent
    CHECK(ThrownKind([&] { wrapper.Post(Request(1000)); }) ==
          static_cast<int>(HttpTransportErrorKind::Timeout));
    CHECK(inner.post_count == 2);  // the second Post dispatched, then overran
}

TEST_CASE("converts a response that outlives the deadline into a Timeout failure") {
    // The slow-transfer shape from issue #38: the inner transport's phases
    // let it outwait the request's own timeout, so the wrapper's utterance
    // deadline is what turns the late completion into a failure.
    SleepingTransport inner(80);
    RetryingTransport wrapper(inner, std::chrono::milliseconds(30), kTinyBackoff);
    CHECK(ThrownKind([&] { wrapper.Post(Request(0)); }) ==
          static_cast<int>(HttpTransportErrorKind::Timeout));
    CHECK(inner.post_count == 1);
}

TEST_CASE("spends one deadline across all clips of the utterance") {
    SleepingTransport inner(60);
    RetryingTransport wrapper(inner, std::chrono::milliseconds(100), kTinyBackoff);
    wrapper.BeginUtterance();
    CHECK(wrapper.Post(Request(0)).status == 200);  // 60 of the 100 ms budget
    CHECK(ThrownKind([&] { wrapper.Post(Request(0)); }) ==
          static_cast<int>(HttpTransportErrorKind::Timeout));
    CHECK(inner.post_count == 2);
}

TEST_CASE("BeginUtterance re-arms the deadline for the next utterance") {
    SleepingTransport inner(25);
    RetryingTransport wrapper(inner, std::chrono::milliseconds(40), kTinyBackoff);
    CHECK(wrapper.Post(Request(1000)).status == 200);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));  // deadline passes
    CHECK(ThrownKind([&] { wrapper.Post(Request(1000)); }) ==
          static_cast<int>(HttpTransportErrorKind::Timeout));
    wrapper.BeginUtterance();  // a new utterance gets a fresh budget
    CHECK(wrapper.Post(Request(1000)).status == 200);
    CHECK(inner.post_count == 2);
}

TEST_CASE("hands the inner transport the reduced per-request timeout") {
    // Per-request timeout below the remaining budget: passed through whole.
    SleepingTransport exact(0);
    RetryingTransport passthrough(exact, std::chrono::milliseconds(10000), kTinyBackoff);
    passthrough.Post(Request(5000));
    CHECK(exact.last_timeout_ms == 5000);

    // Remaining budget below the per-request timeout: clamped to what the
    // utterance deadline still allows (a few ms of scheduling slop).
    SleepingTransport clamped(0);
    RetryingTransport shrinking(clamped, std::chrono::milliseconds(50), kTinyBackoff);
    shrinking.Post(Request(10000));
    CHECK(clamped.last_timeout_ms <= 50);
    CHECK(clamped.last_timeout_ms >= 40);
}

TEST_CASE("hands the retry the remaining budget as its timeout") {
    // First attempt answers 429 instantly; the retry must run with a
    // timeout no larger than the budget left after the backoff. The
    // contract is the UPPER bound (never more than the remainder); the
    // floor guards against a degenerate slice. Budget generous + floor at
    // two-thirds: Windows sleep granularity (~15.6 ms a slice) can burn
    // two slices (the attempt's 0 ms sleep + the 1 ms backoff) before the
    // retry, which flaked the old 50 ms budget's 40 ms floor at 34 ms on
    // the MSVC leg (two slices + jitter ~ 16 ms).
    SleepingTransport inner(0, 429);
    RetryingTransport wrapper(inner, std::chrono::milliseconds(150), kTinyBackoff);
    const HttpResponse response = wrapper.Post(Request(5000));
    CHECK(response.status == 429);  // the retry also answered 429 and stands
    CHECK(inner.post_count == 2);
    CHECK(inner.last_timeout_ms <= 150);
    CHECK(inner.last_timeout_ms >= 100);
}

TEST_CASE("does not retry when the cancel signal fires before the request") {
    // The token is already set, so the inner transport aborts in flight and
    // the wrapper rethrows instead of burning a retry (issue #38: never
    // retry after a cancel).
    std::atomic<bool> cancel{true};
    ScriptedHttpStep aborting;
    aborting.abort_on_cancel = true;
    ScriptedHttpTransport inner({aborting, Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    CHECK(ThrownKind([&] { wrapper.Post(Request(1000), &cancel); }) ==
          static_cast<int>(HttpTransportErrorKind::Network));
    CHECK(inner.Requests().size() == 1);
}

TEST_CASE("suppresses the retry when cancelled during the backoff") {
    // Cancel lands between the 429 and the retry: the backoff polling sees
    // the token, the retry never happens, and the thrown Network-kind error
    // is what the providers classify as Cancelled upstream.
    std::atomic<bool> cancel{false};
    ScriptedHttpTransport inner({Status(429), Status(200)});
    RetryingTransport wrapper(inner, kLarge, std::chrono::milliseconds(150));
    bool threw_network = false;
    std::thread worker([&] {
        try {
            wrapper.Post(Request(1000), &cancel);
        } catch (const HttpTransportError& error) {
            threw_network = error.Kind() == HttpTransportErrorKind::Network;
        }
    });
    REQUIRE(inner.WaitForEntered(2000));
    // Let attempt 1 return and the backoff start (the 429 and the retry
    // decision are immediate), then flip the cancel mid-backoff.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    cancel.store(true);
    worker.join();
    CHECK(threw_network);
    CHECK(inner.Requests().size() == 1);  // the retry never reached the wire
}

TEST_CASE("the function cancel path retries normally while the check stays false") {
    // The provider-facing overload: the cancel check is polled (and bridged
    // by the inner transport), and a never-cancelled dictation still gets
    // its one retry.
    ScriptedHttpTransport inner({Status(429), Status(200)});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    const std::function<bool()> never_cancelled = [] { return false; };
    CHECK(wrapper.Post(Request(1000), never_cancelled).status == 200);
    CHECK(inner.Requests().size() == 2);
}

TEST_CASE("Get is delegated to the inner transport without retry or deadline") {
    ScriptedHttpTransport inner({ScriptedHttpStep{200, "models"}});
    RetryingTransport wrapper(inner, std::chrono::milliseconds{0}, kTinyBackoff);
    // The deadline is armed and exhausted - the model-list GET must not care.
    wrapper.BeginUtterance();
    const HttpResponse response = wrapper.Get(Request(1000));
    CHECK(response.status == 200);
    const std::string body(response.body.begin(), response.body.end());
    CHECK(body == "models");
    CHECK(inner.Requests().size() == 1);
}

TEST_CASE("the provider keeps its cancelled semantics through the wrapper") {
    // Integration: GnaniProvider + wrapper + scripted fake. The cancel lands
    // while the clip's POST is in flight; the wrapper rethrows the aborted
    // transfer instead of retrying it, and the provider still classifies the
    // outcome as Cancelled (the W07-2 contract, now with #38's wrapper in
    // the middle).
    ScriptedHttpStep aborting;
    aborting.abort_on_cancel = true;
    ScriptedHttpTransport inner({aborting});
    RetryingTransport wrapper(inner, kLarge, std::chrono::milliseconds(150));
    GnaniProviderSettings settings;
    settings.api_key_id = "key-id-1";
    GnaniProvider provider(wrapper, settings);

    std::atomic<bool> cancelled{false};
    SttTranscription result;
    std::thread worker([&] {
        result = provider.Transcribe(std::vector<float>(16000, 0.2f),
                                     [&cancelled] { return cancelled.load(); });
    });
    REQUIRE(inner.WaitForEntered(2000));
    cancelled.store(true);
    worker.join();

    CHECK(result.cancelled);
    CHECK(result.error == SttErrorCategory::Cancelled);
    CHECK(result.text.empty());
    CHECK(inner.Requests().size() == 1);  // no retry after the cancel
}

TEST_CASE("the provider utterance succeeds over a wrapper retry") {
    // The issue #38 acceptance shape: one clip, first wire request 429s,
    // backoff retry succeeds - the utterance succeeds with exactly two wire
    // requests, where the pre-#38 stack failed the whole utterance.
    ScriptedHttpTransport inner({Status(429),
                                 ScriptedHttpStep{200, R"({"transcript":"clip"})"}});
    RetryingTransport wrapper(inner, kLarge, kTinyBackoff);
    GnaniProviderSettings settings;
    settings.api_key_id = "key-id-1";
    GnaniProvider provider(wrapper, settings);
    const SttTranscription result =
        provider.Transcribe(std::vector<float>(16000, 0.2f), {});
    CHECK(result.success);
    CHECK(result.text == "clip");
    CHECK(result.error == SttErrorCategory::None);
    CHECK(inner.Requests().size() == 2);
    REQUIRE(result.attempts.size() == 1);  // one successful attempt is recorded
    CHECK(result.attempts[0].http_status == 200);
}
