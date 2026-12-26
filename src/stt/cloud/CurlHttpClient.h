#pragma once

#include "stt/cloud/IHttpTransport.h"

#include <atomic>
#include <string>
#include <utility>
#include <vector>

// libcurl-backed IHttpTransport for the Linux daemon (issue #55): the
// Windows build injects WindowsHttpClient (WinHTTP), this one is the Linux
// twin over libcurl. Constructed in main.cpp behind LWF_HAVE_CURL and
// injected into the cloud providers (Gnani/ElevenLabs/Muse) exactly like
// the Windows client - the providers themselves are portable lwf_core
// code and never knew which transport they were talking to.
//
// The transfer-shaping logic (URL/header assembly, timeout resolution,
// the progress-callback cancel decision, curl-result classification,
// response-header parsing) lives in the curlhttp namespace below as pure
// inline functions so tests pin it without a libcurl install - the same
// pattern as src/os/LinuxDownloader.cpp's curl-free decision helpers and
// src/audio/TonePlayerPolicy.h. CurlHttpClient.cpp is the only file that
// touches curl types, and it static_asserts the numeric curl constants
// below against the installed <curl/curl.h>.

namespace curlhttp {

// Transfer budget (ms) when the request carries none - mirrors
// WindowsHttpClient's 15000 fallback (R18-1: the timeout surfaces as
// HttpTransportErrorKind::Timeout so the providers pick their retry
// category).
constexpr int kDefaultTimeoutMs = 15000;

// The curl result codes the classification needs, in numeric form so this
// header stays curl-free (the tests pin the pure layer without libcurl;
// CurlHttpClient.cpp static_asserts these against the real CURLcode enum,
// whose numbering is ABI-stable).
constexpr int kCurlOk = 0;                 // CURLE_OK
constexpr int kCurlOperationTimedout = 28;  // CURLE_OPERATION_TIMEDOUT
constexpr int kCurlAbortedByCallback = 42;  // CURLE_ABORTED_BY_CALLBACK

// URL assembly: WindowsHttpClient opens every request on
// INTERNET_DEFAULT_HTTPS_PORT with WINHTTP_FLAG_SECURE, so the transport
// contract is HTTPS-only; an absent path normalizes to "/".
inline std::string BuildUrl(const std::string& host, const std::string& path) {
    return "https://" + host + (path.empty() ? std::string("/") : path);
}

// curl_slist entries for CURLOPT_HTTPHEADER: full "Name: value" lines
// without the trailing CRLF (libcurl appends it). Same order and content
// as WindowsHttpClient's extra_headers string: the request's headers
// first, the Content-Type line last, and no Content-Type at all when the
// request did not set one.
inline std::vector<std::string> BuildHeaderLines(const HttpRequest& request) {
    std::vector<std::string> lines;
    lines.reserve(request.headers.size() + 1);
    for (const auto& header : request.headers) {
        lines.push_back(header.first + ": " + header.second);
    }
    if (!request.content_type.empty()) {
        lines.push_back("Content-Type: " + request.content_type);
    }
    return lines;
}

// Timeout mapping: > 0 passes through, anything else (0 or negative, the
// "not configured" shapes) becomes the 15 s default - the exact contract
// of WindowsHttpClient's `timeout_ms > 0 ? timeout_ms : 15000`.
inline long ResolveTimeoutMs(int timeout_ms) {
    return timeout_ms > 0 ? static_cast<long>(timeout_ms)
                          : static_cast<long>(kDefaultTimeoutMs);
}

// The progress-callback decision (the R19-2 cancel mechanism): libcurl
// aborts the in-flight transfer with CURLE_ABORTED_BY_CALLBACK once the
// callback returns non-zero, which mirrors the Windows client's watcher
// closing the request handle - the transfer dies mid-request instead of
// at the next between-clips poll. 0 (null token or still false) keeps the
// transfer moving.
inline int ProgressAbortDecision(const std::atomic<bool>* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed) ? 1 : 0;
}

// Error mapping: only a curl timeout surfaces as HttpTransportErrorKind::
// Timeout (CURLE_OPERATION_TIMEDOUT, 28) - R18-1, the providers branch on
// the kind to pick their retry/error category. Everything else, including
// the abort-by-callback code 42 (the Windows client likewise surfaces a
// cancel as a Network-kind error and lets the provider's cancel_check
// classify it as Cancelled), maps to Network.
inline HttpTransportErrorKind ClassifyCurlError(int curl_code) {
    return curl_code == kCurlOperationTimedout ? HttpTransportErrorKind::Timeout
                                               : HttpTransportErrorKind::Network;
}

// Response-header parsing. libcurl's CURLOPT_HEADERFUNCTION delivers each
// response line separately (CRLF included, status lines and the blank
// terminator among them); this splits one line into name/value the way
// WindowsHttpClient's ParseResponseHeaders does: first colon separates,
// leading spaces are trimmed off the value, and lines without a colon or
// with an empty name (status lines, continuations, the terminator) are
// rejected. Returns false and leaves `out` untouched for such lines.
inline bool SplitHeaderLine(const std::string& line,
                            std::pair<std::string, std::string>& out) {
    std::size_t end = line.size();
    while (end > 0 && (line[end - 1] == '\r' || line[end - 1] == '\n')) {
        --end;
    }
    const std::string trimmed = line.substr(0, end);
    const std::size_t colon = trimmed.find(':');
    if (colon == std::string::npos || colon == 0) {
        return false;
    }
    std::size_t value_begin = colon + 1;
    while (value_begin < trimmed.size() && trimmed[value_begin] == ' ') {
        ++value_begin;
    }
    out.first = trimmed.substr(0, colon);
    out.second = trimmed.substr(value_begin);
    return true;
}

}  // namespace curlhttp

class CurlHttpClient final : public IHttpTransport {
public:
    CurlHttpClient() = default;
    ~CurlHttpClient() override = default;

    CurlHttpClient(const CurlHttpClient&) = delete;
    CurlHttpClient& operator=(const CurlHttpClient&) = delete;

    HttpResponse Post(const HttpRequest& request) override;
    // R19-2 (mirrored from WindowsHttpClient): cancels an in-flight
    // transfer once *cancel flips to true - via the libcurl progress
    // callback returning non-zero (CURLE_ABORTED_BY_CALLBACK), the
    // documented way to abort an easy-handle transfer mid-request. The
    // abort lands at libcurl's next progress tick, not at the instant the
    // token flips.
    HttpResponse Post(const HttpRequest& request, const std::atomic<bool>* cancel) override;
    // R19-1: GET with the same shape as Post (used by the OpenRouter model
    // list); the Windows client overrides it, this one does too.
    HttpResponse Get(const HttpRequest& request) override;

private:
    HttpResponse Execute(const HttpRequest& request, bool post,
                         const std::atomic<bool>* cancel);
};
