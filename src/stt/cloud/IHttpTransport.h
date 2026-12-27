#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Transport-level request. Providers build it via the per-vendor
// Build*Request() helpers; only timeout_ms is tuned afterwards.
struct HttpRequest {
    std::string host;
    std::string path;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string content_type;
    std::vector<std::uint8_t> body;
    int timeout_ms = 0;
};

struct HttpResponse {
    int status = 0;
    std::vector<std::uint8_t> body;
    std::vector<std::pair<std::string, std::string>> headers;

    // Case-insensitive header lookup; empty string when absent.
    std::string Header(const char* name) const {
        std::string lower;
        for (const char* p = name; p != nullptr && *p != '\0'; ++p) {
            const char c = *p;
            lower.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
        }
        for (const auto& header : headers) {
            std::string key;
            key.reserve(header.first.size());
            for (const char c : header.first) {
                key.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
            }
            if (key == lower) {
                return header.second;
            }
        }
        return {};
    }
};

enum class HttpTransportErrorKind { Timeout, Network };

class HttpTransportError : public std::exception {
public:
    HttpTransportError(HttpTransportErrorKind kind, std::string message)
        : kind_(kind), message_(std::move(message)) {}

    HttpTransportErrorKind Kind() const { return kind_; }

    const char* what() const noexcept override { return message_.c_str(); }

private:
    HttpTransportErrorKind kind_;
    std::string message_;
};

// The only network seam of the cloud STT stack. Production injects the
// platform HTTP client (WindowsHttpClient on Windows, CurlHttpClient on
// Linux - issue #55); tests and the benchmark inject fakes, which is what
// keeps the no-network gate honest on this box.
class IHttpTransport {
public:
    virtual ~IHttpTransport() = default;

    virtual HttpResponse Post(const HttpRequest& request) = 0;

    // R19-2: cancel-token-aware POST. Transports that can abort an
    // in-flight transfer override this; the default implementation ignores
    // the token and forwards to the single-argument Post above, so every
    // existing fake and caller keeps compiling and behaving as before.
    // (Deliberately an overload, not a defaulted pure virtual: existing
    // fakes declare `Post(const HttpRequest&) override` and would stop
    // overriding a re-shaped pure virtual.)
    virtual HttpResponse Post(const HttpRequest& request, const std::atomic<bool>* cancel) {
        (void)cancel;
        return Post(request);
    }

    // W07-2: poll-function-aware POST for callers that hold a polled cancel
    // check (SttCancelCheck, i.e. std::function<bool()> - the STT providers)
    // instead of a token. While Post blocks the caller thread nobody can
    // evaluate the check, so the default bridges it onto a token with a
    // short-lived poller thread (same 20 ms cadence as WindowsHttpClient's
    // CancelWatcher) and delegates to the token-aware overload above:
    // transports that abort in-flight transfers on the token (the Windows
    // client, R19-2) then cancel mid-request, and plain fakes keep behaving
    // exactly as before - the poller is created and joined inside this call,
    // so every check access stays ordered between two main-thread polls.
    // A null or throwing check disables the polling (the caller-thread
    // between-requests poll still runs and reports).
    virtual HttpResponse Post(const HttpRequest& request, const std::function<bool()>& cancel) {
        if (!cancel) {
            return Post(request);
        }
        std::atomic<bool> token{false};
        std::atomic<bool> stop{false};
        std::thread poller([&cancel, &token, &stop] {
            while (!stop.load(std::memory_order_relaxed)) {
                bool requested = false;
                try {
                    requested = cancel();
                } catch (...) {
                    return;  // the caller-thread poll re-raises the failure
                }
                if (requested) {
                    token.store(true, std::memory_order_relaxed);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        HttpResponse response;
        try {
            response = Post(request, &token);
        } catch (...) {
            stop.store(true, std::memory_order_relaxed);
            poller.join();
            throw;
        }
        stop.store(true, std::memory_order_relaxed);
        poller.join();
        return response;
    }

    // Issue #38: one call at the start of an utterance's clip loop. The
    // providers know the utterance boundary (their Transcribe call is one
    // utterance); the transports do not - a plain client cannot act on it,
    // so the default is a no-op and every existing fake and real client
    // keeps compiling and behaving as before. RetryingTransport (the
    // retry + total-deadline decorator) overrides it to re-arm its
    // utterance-level deadline; without the call it would have to arm
    // lazily from the first Post, which is exactly what a default-constructed
    // wrapper does anyway, so transports that never hear the call degrade
    // gracefully instead of misbehaving.
    virtual void BeginUtterance() {}

    // R19-1: GET with the same shape as Post (used by the OpenRouter model
    // list). Default implementation throws so transports without GET stay
    // source-compatible; the real client overrides it.
    virtual HttpResponse Get(const HttpRequest& request) {
        (void)request;
        throw HttpTransportError(HttpTransportErrorKind::Network,
                                 "IHttpTransport::Get is not implemented by this transport");
    }
};
