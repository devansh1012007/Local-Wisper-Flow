#include "stt/cloud/RetryingTransport.h"

#include <algorithm>
#include <optional>
#include <thread>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;

// Cancel polling cadence during the retry backoff (same 20 ms cadence as the
// IHttpTransport function-cancel bridge and WindowsHttpClient's watcher).
constexpr std::chrono::milliseconds kCancelPollMs{20};

HttpTransportError DeadlineError(const char* context) {
    return HttpTransportError(HttpTransportErrorKind::Timeout,
                              std::string("cloud utterance deadline ") + context);
}

// Retryable HTTP statuses: rate limiting and server-side faults. Everything
// else - auth, contract, payload, unknown - is surfaced unretried so the
// provider's response parser keeps classifying it (issue #38: a 401 must not
// burn a second request).
bool RetryableStatus(int status) {
    return status == 429 || status >= 500;
}

bool SafeProbe(const std::function<bool()>& cancelled) {
    if (!cancelled) {
        return false;
    }
    try {
        return cancelled();
    } catch (...) {
        // A throwing check disables this probe only - the caller's own
        // between-requests poll still re-raises the failure (same contract
        // as the function-cancel bridge in IHttpTransport).
        return false;
    }
}

}  // namespace

RetryingTransport::RetryingTransport(IHttpTransport& inner, std::chrono::milliseconds total_budget,
                                     std::chrono::milliseconds backoff)
    : inner_(inner), total_budget_(total_budget), backoff_(backoff) {}

void RetryingTransport::BeginUtterance() {
    deadline_ = Clock::now() + total_budget_;
    armed_ = true;
}

HttpResponse RetryingTransport::Post(const HttpRequest& request) {
    return RunPost(request, nullptr, [this](const HttpRequest& reduced) {
        return inner_.Post(reduced);
    });
}

HttpResponse RetryingTransport::Post(const HttpRequest& request, const std::atomic<bool>* cancel) {
    std::function<bool()> cancelled;
    if (cancel != nullptr) {
        cancelled = [cancel] { return cancel->load(std::memory_order_relaxed); };
    }
    return RunPost(request, cancelled, [this, cancel](const HttpRequest& reduced) {
        return inner_.Post(reduced, cancel);
    });
}

HttpResponse RetryingTransport::Post(const HttpRequest& request,
                                     const std::function<bool()>& cancel) {
    return RunPost(request, cancel, [this, &cancel](const HttpRequest& reduced) {
        return inner_.Post(reduced, cancel);
    });
}

HttpResponse RetryingTransport::Get(const HttpRequest& request) {
    return inner_.Get(request);
}

std::chrono::milliseconds RetryingTransport::RemainingMs() const {
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - Clock::now());
    return remaining < std::chrono::milliseconds{0} ? std::chrono::milliseconds{0} : remaining;
}

HttpRequest RetryingTransport::WithReducedTimeout(const HttpRequest& request) const {
    HttpRequest reduced = request;
    int remaining = static_cast<int>(RemainingMs().count());
    if (remaining <= 0) {
        // The entry checks rule this out; the clamp keeps a boundary tick
        // from turning into the client-side "no timeout" default.
        remaining = 1;
    }
    if (reduced.timeout_ms <= 0 || reduced.timeout_ms > remaining) {
        reduced.timeout_ms = remaining;
    }
    return reduced;
}

HttpResponse RetryingTransport::RunPost(
    const HttpRequest& request, const std::function<bool()>& cancelled,
    const std::function<HttpResponse(const HttpRequest&)>& attempt) {
    if (!armed_) {
        // No BeginUtterance call reached the wrapper (a caller that does not
        // know the seam): arm from the first Post so the deadline still holds.
        BeginUtterance();
    }
    if (RemainingMs().count() <= 0) {
        throw DeadlineError("exhausted before the request");
    }

    // --- first attempt ------------------------------------------------------
    HttpResponse response;
    bool have_response = false;
    std::optional<HttpTransportError> first_error;
    try {
        response = attempt(WithReducedTimeout(request));
        have_response = true;
    } catch (const HttpTransportError& error) {
        if (RemainingMs().count() <= 0) {
            // The transfer outlived the utterance budget: per-phase client
            // timeouts can drift past a request's own timeout (issue #38),
            // so the deadline is the binding constraint and surfaces as
            // Timeout instead of the original transport error.
            throw DeadlineError("exhausted during the request");
        }
        if (SafeProbe(cancelled)) {
            // Never retry after a cancel; rethrow so the provider's own
            // cancel classification (Cancelled) stays in charge.
            throw;
        }
        if (error.Kind() != HttpTransportErrorKind::Network) {
            // Timeouts and unclassified transport errors are not retryable:
            // re-sending the whole clip buys nothing the deadline allows.
            throw;
        }
        first_error = error;
    }

    if (have_response && RemainingMs().count() <= 0) {
        // A response that arrived after the utterance budget was spent is a
        // Timeout failure, not a late success (issue #38: the total deadline
        // is the hard bound on the whole utterance).
        throw DeadlineError("exhausted during the request");
    }

    bool retry = false;
    if (have_response) {
        retry = RetryableStatus(response.status);
        if (retry && SafeProbe(cancelled)) {
            retry = false;  // never retry after a cancel
        }
    } else {
        retry = true;  // Network-kind error with cancel and deadline cleared
    }
    if (!retry) {
        return response;
    }

    // --- the single retry ---------------------------------------------------
    // The retry needs the budget to cover the backoff (deadline - now >
    // backoff); without it the ORIGINAL failure surfaces - one wire request,
    // the pre-#38 outcome for that clip.
    if (RemainingMs() <= backoff_) {
        if (first_error.has_value()) {
            throw *first_error;
        }
        return response;
    }
    // Fixed, jitter-free pause; the cancel signal is polled so a cancel that
    // lands during the backoff suppresses the retry (the Network-kind error
    // thrown here is what the providers classify as Cancelled upstream).
    for (std::chrono::milliseconds slept{0}; slept < backoff_;) {
        if (SafeProbe(cancelled)) {
            throw HttpTransportError(HttpTransportErrorKind::Network,
                                     "retry abandoned: cancelled during the backoff");
        }
        const std::chrono::milliseconds slice = std::min(kCancelPollMs, backoff_ - slept);
        std::this_thread::sleep_for(slice);
        slept += slice;
    }
    if (RemainingMs().count() <= 0) {
        if (first_error.has_value()) {
            throw *first_error;
        }
        return response;
    }

    HttpResponse retried;
    try {
        retried = attempt(WithReducedTimeout(request));
    } catch (const HttpTransportError& error) {
        if (RemainingMs().count() <= 0) {
            throw DeadlineError("exhausted during the retry");
        }
        throw;  // one retry only - the second failure stands as-is
    }
    if (RemainingMs().count() <= 0) {
        throw DeadlineError("exhausted during the retry");
    }
    return retried;
}
