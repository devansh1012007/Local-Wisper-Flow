// Issue #55: pins for the libcurl transport's pure seam (namespace curlhttp
// in src/stt/cloud/CurlHttpClient.h) - URL/header assembly from an
// HttpRequest, the timeout mapping, the progress-callback cancel decision
// and the curl-result classification. The seam is deliberately curl-free
// (CurlHttpClient.cpp static_asserts its constants against the real
// CURLcode enum), so these pins run on any box without libcurl; the
// socket I/O itself stays app/CI territory - the same honest-limits split
// WindowsHttpClient has (its CI covers the wire, the fakes cover the
// providers, and here the pinned pure parts cover the transfer shaping).
//
// The class declaration is compile-time-pinned as an IHttpTransport
// (is_base_of) without linking the curl-backed methods into the test
// binary - the transport implementation compiles into the app target only.

#include <doctest/doctest.h>

#include "stt/cloud/CurlHttpClient.h"

#include <atomic>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// The transport IS an IHttpTransport; static, so this needs no link-time
// presence of the curl-backed methods.
static_assert(std::is_base_of<IHttpTransport, CurlHttpClient>::value,
              "CurlHttpClient must implement the transport seam the providers take");

TEST_CASE("curl transport class declares the cancel-aware Post contract (#55)") {
    // Declaration-level pins for the R19-2/R19-1 overloads (the Windows
    // client's shape): taking these addresses only compiles when the class
    // declares them, and no link-time curl surface is pulled in because the
    // members are never called here.
    constexpr HttpResponse (CurlHttpClient::*kPost)(const HttpRequest&) =
        &CurlHttpClient::Post;
    constexpr HttpResponse (CurlHttpClient::*kPostWithCancel)(
        const HttpRequest&, const std::atomic<bool>*) = &CurlHttpClient::Post;
    constexpr HttpResponse (CurlHttpClient::*kGet)(const HttpRequest&) = &CurlHttpClient::Get;
    CHECK(kPost != nullptr);
    CHECK(kPostWithCancel != nullptr);
    CHECK(kGet != nullptr);
}

TEST_CASE("BuildUrl joins the HTTPS host and path like the Windows client") {
    CHECK(curlhttp::BuildUrl("host.example", "/v1/stt") ==
          "https://host.example/v1/stt");
    CHECK(curlhttp::BuildUrl("host.example", "") == "https://host.example/");
    CHECK(curlhttp::BuildUrl("host.example", "/") == "https://host.example/");
}

TEST_CASE("BuildHeaderLines renders slist lines with the content type last") {
    HttpRequest request;
    request.headers = {{"Accept", "application/json"}, {"x-api-key", "value"}};
    request.content_type = "audio/wav";
    const std::vector<std::string> lines = curlhttp::BuildHeaderLines(request);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "Accept: application/json");
    CHECK(lines[1] == "x-api-key: value");
    CHECK(lines[2] == "Content-Type: audio/wav");
}

TEST_CASE("BuildHeaderLines omits an absent content type and yields no lines for a bare request") {
    HttpRequest request;
    request.headers = {{"Accept", "application/json"}};
    const std::vector<std::string> lines = curlhttp::BuildHeaderLines(request);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "Accept: application/json");

    HttpRequest bare;
    CHECK(curlhttp::BuildHeaderLines(bare).empty());
}

TEST_CASE("ResolveTimeoutMs mirrors the Windows 15 s default") {
    CHECK(curlhttp::ResolveTimeoutMs(0) == curlhttp::kDefaultTimeoutMs);
    CHECK(curlhttp::ResolveTimeoutMs(-5) == curlhttp::kDefaultTimeoutMs);
    CHECK(curlhttp::kDefaultTimeoutMs == 15000);
    CHECK(curlhttp::ResolveTimeoutMs(250) == 250);
    CHECK(curlhttp::ResolveTimeoutMs(90000) == 90000);
}

TEST_CASE("ProgressAbortDecision aborts only on a flipped cancel token (#35/R19-2)") {
    CHECK(curlhttp::ProgressAbortDecision(nullptr) == 0);
    std::atomic<bool> token{false};
    CHECK(curlhttp::ProgressAbortDecision(&token) == 0);
    token.store(true, std::memory_order_relaxed);
    CHECK(curlhttp::ProgressAbortDecision(&token) == 1);
}

TEST_CASE("ClassifyCurlError maps timeouts to Timeout and the rest to Network") {
    CHECK(curlhttp::ClassifyCurlError(curlhttp::kCurlOperationTimedout) ==
          HttpTransportErrorKind::Timeout);
    CHECK(curlhttp::ClassifyCurlError(curlhttp::kCurlOk) == HttpTransportErrorKind::Network);
    // A cancel-driven abort (code 42) is Network-kind - the Windows client
    // surfaces an aborted transfer the same way and the provider's own
    // cancel_check reclassifies it as Cancelled.
    CHECK(curlhttp::ClassifyCurlError(curlhttp::kCurlAbortedByCallback) ==
          HttpTransportErrorKind::Network);
    CHECK(curlhttp::ClassifyCurlError(6) == HttpTransportErrorKind::Network);
    CHECK(curlhttp::ClassifyCurlError(7) == HttpTransportErrorKind::Network);
}

TEST_CASE("SplitHeaderLine parses response headers and rejects the rest") {
    std::pair<std::string, std::string> out{"sentinel", "sentinel"};
    CHECK(curlhttp::SplitHeaderLine("Content-Type: application/json\r\n", out));
    CHECK(out.first == "Content-Type");
    CHECK(out.second == "application/json");

    // Value keeps colons (Set-Cookie style), first colon separates.
    out = {};
    CHECK(curlhttp::SplitHeaderLine("X-Request-Id: a=b: 2\r\n", out));
    CHECK(out.first == "X-Request-Id");
    CHECK(out.second == "a=b: 2");

    // Leading spaces trimmed off the value (the Windows parser's rule).
    out = {};
    CHECK(curlhttp::SplitHeaderLine("Date:   Mon, 01 Jan 2026\r\n", out));
    CHECK(out.first == "Date");
    CHECK(out.second == "Mon, 01 Jan 2026");

    // Status lines, the blank terminator and empty names are rejected,
    // and a rejected line leaves `out` untouched.
    const std::pair<std::string, std::string> untouched{"sentinel", "sentinel"};
    out = untouched;
    CHECK_FALSE(curlhttp::SplitHeaderLine("HTTP/2 200\r\n", out));
    CHECK(out == untouched);
    CHECK_FALSE(curlhttp::SplitHeaderLine("HTTP/1.1 200 OK\r\n", out));
    CHECK_FALSE(curlhttp::SplitHeaderLine("\r\n", out));
    CHECK_FALSE(curlhttp::SplitHeaderLine(": novalue\r\n", out));
    CHECK_FALSE(curlhttp::SplitHeaderLine("no-colon-here", out));
}
