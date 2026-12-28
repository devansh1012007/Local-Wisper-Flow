#pragma once

// `local-wisper-flow stt test` (issue #54): a provider connectivity/key
// check that never transcribes real audio - 0.1 s of silence through the
// provider's own Transcribe (the provider already owns the network call; no
// new network surface is introduced, scripts/check_no_network.sh stays
// green). The result is a redacted category plus latency - never a key,
// never a transcript, never an endpoint.
//
// Layering: the refusal gate, the round-trip and the output lines are pure
// and linked into lwf_tests (exercised through the scripted HTTP transport
// fake). SttTestMain (Mains.cpp) is the app-only glue that reads the config
// and the environment and - where a real cloud stack exists - constructs
// the provider over the real transport. The Linux CLI has no cloud stack
// (the HTTP client is Windows-only; the daemon routes local), so its green
// gate reports the honest degrade instead of a fake result.

#include "core/ISttProvider.h"

#include <string>
#include <vector>

namespace lwf::cli {

enum class SttTestGate {
    CloudConfigured,  // provider + consent + key present: the test may run
    NoProvider,       // stt_provider=local: nothing to test
    ConsentMissing,   // consent not accepted
    ApiKeyMissing,    // the provider's key environment variable is not set
    ProviderUnknown,  // unknown stt_provider name
};

struct SttTestResult {
    SttTestGate gate = SttTestGate::NoProvider;
    // A provider round-trip ran (versus a refusal or a degrade).
    bool attempted = false;
    bool ok = false;
    std::string provider;
    // The redacted failure category of the round-trip (None on success).
    SttErrorCategory category = SttErrorCategory::None;
    int latency_ms = 0;
    // The refusal or degrade reason (ConsentGate's reason, or the glue's
    // "no cloud stack in this build" line) - config/build vocabulary only.
    std::string detail;
};

// The refusal decisions before any byte moves (pure; reads the same inputs
// ConsentGate reads, so the test button can never bypass the consent gate).
SttTestResult EvaluateSttTestGate(const std::string& provider, bool consent_accepted,
                                  bool api_key_present);

// The round-trip: 0.1 s of silence (1600 zero samples at the providers'
// 16 kHz) through the provider's Transcribe. No real speech is recorded or
// sent; the cancel check never fires. The latency is the wall time of the
// call; the category is the result's error category (None on success).
SttTestResult RunProviderConnectivityTest(const std::string& provider, ISttProvider& impl);

// The exact CLI output lines for a result (pure; pinned by tests):
//   refusal:  "stt test: <provider> not tested - <reason>"
//   ok:       "stt test: <provider> ok (0.1 s silence round-trip, latency N ms)"
//   failure:  "stt test: <provider> failed (category=<c>, latency N ms)" plus
//             one fallback context line.
std::vector<std::string> FormatSttTestLines(const SttTestResult& result);

// CLI entry point (app-only, Mains.cpp): gathers the config + environment,
// runs the gate, and either refuses, degrades honestly (no cloud stack in
// this build) or runs the provider round-trip. Prints the lines; returns the
// process exit code (0 only for a green round-trip).
int SttTestMain();

}  // namespace lwf::cli
