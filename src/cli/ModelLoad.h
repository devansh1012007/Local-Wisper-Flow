#pragma once

// Issue #88 (part 2a): the pure half of a model load check. The FULL build
// hands the daemon's own factory (LocalWhisperProvider / SileroVadProvider
// construction) to RunModelLoad; the file triage comes in as a fact so this
// header needs no vendor header and the light-build tests can drive it with
// throwing lambdas. Everything a doctor row may say about a failed load is
// decided here or in Diagnose - the loader's exception text is dropped on
// purpose (it carries the model path).

#include "cli/Doctor.h"

#include <chrono>
#include <exception>
#include <utility>

namespace lwf::cli {

template <class LoadFn>
LoadProbe RunModelLoad(ModelFileState file, LoadFn&& load) {
    LoadProbe probe;
    switch (file) {
        case ModelFileState::Missing:
            probe.state = LoadProbe::State::MissingFile;
            return probe;
        case ModelFileState::Unreadable:
            probe.state = LoadProbe::State::UnreadableFile;
            return probe;
        case ModelFileState::Present:
            break;
    }
    const auto begin = std::chrono::steady_clock::now();
    try {
        load();
    } catch (const std::bad_alloc&) {
        // The daemon classifies the same throw as ModelLoadFailed ("not
        // enough memory for the speech model").
        probe.state = LoadProbe::State::OutOfMemory;
        return probe;
    } catch (...) {
        // Every other throw - the factories' own runtime_errors and a
        // non-standard exception alike - says only that the loader rejected
        // a file it could read. Which of the vocabulary's reasons that is
        // depends on what else doctor knows about the file, so Diagnose
        // decides; nothing of the message is kept.
        probe.state = LoadProbe::State::Rejected;
        return probe;
    }
    probe.ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - begin)
            .count());
    probe.state = LoadProbe::State::Loaded;
    return probe;
}

}  // namespace lwf::cli
