#pragma once

// Keep "compiled with the speech engine" separate from "a provider actually
// initialized". A full binary with a missing/corrupt model is degraded, but it
// is not a build that lacks the speech engine.
enum class SpeechRuntimeReadiness {
    BuildUnavailable,
    ProviderUnavailable,
    Ready,
};

constexpr SpeechRuntimeReadiness EvaluateSpeechRuntimeReadiness(
    bool full_build, bool local_provider_ready, bool cloud_provider_ready) noexcept {
    if (!full_build) {
        return SpeechRuntimeReadiness::BuildUnavailable;
    }
    return (local_provider_ready || cloud_provider_ready)
               ? SpeechRuntimeReadiness::Ready
               : SpeechRuntimeReadiness::ProviderUnavailable;
}
