#include "core/SpeechRuntimeReadiness.h"

#include <doctest/doctest.h>

TEST_CASE("speech runtime readiness distinguishes build, provider and ready states") {
    using State = SpeechRuntimeReadiness;

    CHECK(EvaluateSpeechRuntimeReadiness(false, false, false) ==
          State::BuildUnavailable);
    // A provider pointer must not make a light binary look like a full build.
    CHECK(EvaluateSpeechRuntimeReadiness(false, true, true) ==
          State::BuildUnavailable);

    // Full build but neither local nor cloud provider initialized: model
    // missing/invalid or cloud consent/credentials prevented startup.
    CHECK(EvaluateSpeechRuntimeReadiness(true, false, false) ==
          State::ProviderUnavailable);

    CHECK(EvaluateSpeechRuntimeReadiness(true, true, false) == State::Ready);
    CHECK(EvaluateSpeechRuntimeReadiness(true, false, true) == State::Ready);
    CHECK(EvaluateSpeechRuntimeReadiness(true, true, true) == State::Ready);
}
