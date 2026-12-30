#pragma once

// Shared Linux cloud STT provider factory (Workstream A).
// Reused by the Linux daemon (src/main.cpp) and `local-wisper-flow stt test`
// (src/cli/Mains.cpp) so both wrap CurlHttpClient in RetryingTransport with
// the exact same deadline and backoff policy as Windows.

#include "core/ISttProvider.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

class CurlHttpClient;
class RetryingTransport;

namespace lwf::cloud {

// Owns the full transport -> retry wrapper -> provider chain in safe teardown
// order (provider destroyed first, then transport, then http_client).
struct LinuxCloudProviderBundle {
    std::unique_ptr<CurlHttpClient> http_client;
    std::unique_ptr<RetryingTransport> transport;
    // Invariant: if callers move `provider` out (e.g. into SttRouter), they MUST
    // keep this bundle (holding `transport` and `http_client`) alive until after
    // `provider` is destroyed.
    std::unique_ptr<ISttProvider> provider;
    // Diagnostic / log message (never contains API keys or transcripts).
    std::string status_message;

    LinuxCloudProviderBundle();
    ~LinuxCloudProviderBundle();
    LinuxCloudProviderBundle(LinuxCloudProviderBundle&&) noexcept;
    LinuxCloudProviderBundle& operator=(LinuxCloudProviderBundle&&) noexcept;
    LinuxCloudProviderBundle(const LinuxCloudProviderBundle&) = delete;
    LinuxCloudProviderBundle& operator=(const LinuxCloudProviderBundle&) = delete;
};

// Builds a Linux cloud STT provider wrapped in RetryingTransport matching
// Windows: utterance deadline = timeout_ms * (max_clips + 1), initial backoff
// = 250 ms. When LWF_HAVE_CURL is unset, consent/key checks fail, or
// provider_name is unknown/local, returns a bundle with null provider and an
// honest status_message.
LinuxCloudProviderBundle BuildLinuxCloudProvider(
    const std::string& provider_name,
    bool consent_accepted,
    const std::string& api_key,
    const std::string& language,
    int timeout_ms,
    std::size_t max_clips,
    const std::vector<std::string>& keyterms);

// Returns the contract host for a known cloud provider (for consent prompts
// and diagnostics without duplicating endpoint literals outside src/stt/cloud/).
// Returns empty string for "local" or unknown providers.
std::string CloudProviderHost(const std::string& provider_name);

}  // namespace lwf::cloud
