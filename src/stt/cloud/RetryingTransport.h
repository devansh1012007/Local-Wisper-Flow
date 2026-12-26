#pragma once

#include "stt/cloud/IHttpTransport.h"

#include <atomic>
#include <chrono>
#include <functional>

// Issue #38: decorator transport that adds the retry and deadline policy the
// cloud providers do not have. The providers loop clips over IHttpTransport::Post
// and a single 429, 5xx or connection reset aborts the whole utterance; this
// wrapper, injected between main and the real client, gives every Post:
//
//   * a retry - exactly one, after a fixed (jitter-free) backoff - for the
//     retryable outcomes only: HttpTransportError(Network) and HTTP 429/5xx
//     responses. 4xx auth/contract failures, Timeout-kind errors and anything
//     the transport could not classify are surfaced as-is (one wire request,
//     pre-#38 behavior); a cancel signal suppresses the retry as well.
//   * an utterance-level deadline: the wrapper is constructed with a total
//     budget; BeginUtterance() (called by the providers at the clip-loop
//     start) re-arms it per utterance, and a first Post without that call
//     arms it lazily. Each Post's remaining budget is deadline - now: the
//     timeout handed down is min(request.timeout_ms, remaining), a Post that
//     finds no budget left throws Timeout before touching the wire, and any
//     attempt that returns after the deadline is converted into a Timeout
//     failure. The budget is spent across ALL clips of the utterance, which
//     is what bounds the per-request phase timeouts a real client applies
//     (a slow transfer cannot outwait the utterance anymore).
//
// Concurrency contract: the providers call Post serially from one worker
// thread (the engine's STT call), so the wrapper state is plain; the cancel
// probe may be evaluated from the wrapper thread only. Session/connection
// reuse is not implemented here - the wrapper keeps the inner transport
// alive for its lifetime (constructed once around the real client in main),
// so the inner client sees all clips of every utterance and can reuse its
// session; see WindowsHttpClient for the per-client reuse story.
class RetryingTransport final : public IHttpTransport {
public:
    // total_budget: wall-clock budget for one utterance (all Posts between
    // BeginUtterance calls). backoff: fixed pause before the single retry.
    // Tests construct both deliberately (a 0 budget stages an exhausted
    // deadline without sleeping; a large budget with a 1 ms backoff keeps
    // retry tests fast).
    RetryingTransport(IHttpTransport& inner, std::chrono::milliseconds total_budget,
                      std::chrono::milliseconds backoff);

    void BeginUtterance() override;

    HttpResponse Post(const HttpRequest& request) override;
    HttpResponse Post(const HttpRequest& request, const std::atomic<bool>* cancel) override;
    HttpResponse Post(const HttpRequest& request, const std::function<bool()>& cancel) override;

    // Straight delegation: the model-list GET is not a dictation utterance
    // (no clips, no deadline, no retry - out of issue #38's scope).
    HttpResponse Get(const HttpRequest& request) override;

private:
    // attempt: invokes the inner transport with the right Post overload for
    // the entry point (the caller already reduced the request's timeout).
    // cancelled: null when the call has no cancel signal.
    HttpResponse RunPost(const HttpRequest& request, const std::function<bool()>& cancelled,
                         const std::function<HttpResponse(const HttpRequest&)>& attempt);

    std::chrono::milliseconds RemainingMs() const;
    HttpRequest WithReducedTimeout(const HttpRequest& request) const;

    IHttpTransport& inner_;
    std::chrono::steady_clock::time_point deadline_;
    std::chrono::milliseconds total_budget_;
    std::chrono::milliseconds backoff_;
    bool armed_ = false;
};
