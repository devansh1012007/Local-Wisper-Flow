#include "stt/cloud/CurlHttpClient.h"

#include <curl/curl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

// The curl constants the curlhttp seam carries numerically (kept curl-free
// so tests pin the seam without libcurl) are pinned here against the
// installed header; the CURLcode numbering is part of libcurl's ABI.
static_assert(CURLE_OK == curlhttp::kCurlOk, "CURLE_OK drifted from the seam constant");
static_assert(CURLE_OPERATION_TIMEDOUT == curlhttp::kCurlOperationTimedout,
              "CURLE_OPERATION_TIMEDOUT drifted from the seam constant");
static_assert(CURLE_ABORTED_BY_CALLBACK == curlhttp::kCurlAbortedByCallback,
              "CURLE_ABORTED_BY_CALLBACK drifted from the seam constant");

namespace {

struct TransferContext {
    std::vector<std::uint8_t>* body = nullptr;
    std::vector<std::pair<std::string, std::string>>* headers = nullptr;
};

std::size_t WriteBody(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* ctx = static_cast<TransferContext*>(userdata);
    const std::size_t bytes = size * nmemb;
    const auto* begin = reinterpret_cast<const std::uint8_t*>(ptr);
    ctx->body->insert(ctx->body->end(), begin, begin + bytes);
    return bytes;
}

std::size_t ReceiveHeader(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* ctx = static_cast<TransferContext*>(userdata);
    const std::size_t bytes = size * nmemb;
    // curl delivers every response line separately (status lines and the
    // blank terminator included); the seam's SplitHeaderLine keeps the
    // header-shaped ones.
    const std::string line(ptr, ptr + bytes);
    std::pair<std::string, std::string> header;
    if (curlhttp::SplitHeaderLine(line, header)) {
        ctx->headers->push_back(std::move(header));
    }
    return bytes;
}

int ProgressPoll(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    // The R19-2 abort seam: a non-zero return makes libcurl abort the
    // in-flight transfer (CURLE_ABORTED_BY_CALLBACK) - the Linux twin of
    // WindowsHttpClient's watcher closing the request handle. The token
    // is flipped by the IHttpTransport function-Post poller (20 ms
    // cadence); the abort lands at libcurl's next progress tick.
    return curlhttp::ProgressAbortDecision(
        static_cast<const std::atomic<bool>*>(userdata));
}

}  // namespace

HttpResponse CurlHttpClient::Post(const HttpRequest& request) {
    return Post(request, nullptr);
}

HttpResponse CurlHttpClient::Post(const HttpRequest& request,
                                  const std::atomic<bool>* cancel) {
    return Execute(request, /*post=*/true, cancel);
}

HttpResponse CurlHttpClient::Get(const HttpRequest& request) {
    return Execute(request, /*post=*/false, nullptr);
}

HttpResponse CurlHttpClient::Execute(const HttpRequest& request, bool post,
                                     const std::atomic<bool>* cancel) {
    CURL* curl = ::curl_easy_init();
    if (curl == nullptr) {
        throw HttpTransportError(HttpTransportErrorKind::Network, "curl_easy_init failed");
    }

    const std::string url = curlhttp::BuildUrl(request.host, request.path);
    ::curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    // Timeout mapping: the request's timeout (15 s default, the Windows
    // client's contract) caps both the connect phase and the whole
    // transfer. CURLOPT_TIMEOUT_MS subsumes WindowsHttpClient's four
    // per-phase caps (resolve/connect/send/receive, each the same value
    // there), so this is at least as strict; a timeout surfaces as
    // CURLE_OPERATION_TIMEDOUT -> HttpTransportErrorKind::Timeout.
    const long timeout_ms = curlhttp::ResolveTimeoutMs(request.timeout_ms);
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, timeout_ms);
    // The daemon is multithreaded (engine worker, hotkey threads); NOSIGNAL
    // keeps libcurl from raising SIGALRM-based timeouts.
    ::curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, "LocalWisperFlow");
    // Redirects are deliberately NOT followed: an auth-keyed POST should
    // never silently re-send to a second host. A 3xx answer surfaces as an
    // ordinary response with that status, which the providers classify
    // through their per-vendor response parsing.

    HttpResponse response;
    TransferContext ctx;
    ctx.body = &response.body;
    ctx.headers = &response.headers;
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBody);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    ::curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, ReceiveHeader);
    ::curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);

    struct curl_slist* header_list = nullptr;
    for (const std::string& line : curlhttp::BuildHeaderLines(request)) {
        header_list = ::curl_slist_append(header_list, line.c_str());
        if (header_list == nullptr) {
            ::curl_slist_free_all(header_list);
            ::curl_easy_cleanup(curl);
            throw HttpTransportError(HttpTransportErrorKind::Network,
                                     "curl_slist_append failed");
        }
    }
    ::curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);

    if (post) {
        // The body may contain embedded NULs (WAV/multipart bytes), so the
        // size is always explicit; POSTFIELDS does not copy, and the
        // request's buffer outlives the transfer.
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                           static_cast<curl_off_t>(request.body.size()));
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDS,
                           request.body.empty()
                               ? ""
                               : reinterpret_cast<const char*>(request.body.data()));
    } else {
        ::curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    }

    if (cancel != nullptr) {
        // Abort-on-cancel is opt-in (the plain Post leaves NOPROGRESS at its
        // default, progress callbacks off): the token outlives the transfer
        // - it lives in the IHttpTransport function-Post frame that called
        // this overload.
        ::curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        ::curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ProgressPoll);
        ::curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
    }

    const CURLcode code = ::curl_easy_perform(curl);
    // R18-3 mirror: read the status while the handle is valid; a transfer
    // that failed before a response leaves status 0, which the providers
    // classify as an opaque Network outcome.
    long status = 0;
    ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    response.status = static_cast<int>(status);
    ::curl_slist_free_all(header_list);
    ::curl_easy_cleanup(curl);

    if (code != CURLE_OK) {
        // Same message shape as the Windows client: a numeric error, no
        // host, no URL, no body bytes (the providers redact what() into
        // the attempt detail, and this stays redaction-free by content).
        throw HttpTransportError(
            curlhttp::ClassifyCurlError(static_cast<int>(code)),
            "curl transfer failed (curl error " + std::to_string(static_cast<int>(code)) +
                ")");
    }
    return response;
}
