#include "cli/CalibrateCommand.h"

#include <cmath>
#include <cstdio>

namespace lwf::cli::calibrate {

bool ShouldPersist(const vadcal::Suggestion& suggestion) {
    // NoSeparation means the speech segment was not measurably louder than
    // the measured noise ceiling (the user probably stayed silent, or the
    // mic captured nothing) - the suggestion for that pair is a refusal, not
    // a value to write over the user's working threshold.
    return suggestion.verdict != vadcal::Verdict::NoSeparation;
}

std::vector<std::string> FormatReport(const vadcal::SegmentStats& silence,
                                       const vadcal::SegmentStats& speech,
                                       const vadcal::Suggestion& suggestion,
                                       double current_threshold) {
    std::vector<std::string> lines;
    auto append_level = [&lines](const char* label, const vadcal::SegmentStats& stats) {
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "%s: peak %.4f, rms %.4f (%zu samples)", label,
                      stats.peak, stats.rms, stats.samples);
        lines.push_back(buffer);
    };
    append_level("measured silence", silence);
    append_level("measured speech  ", speech);

    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "suggested vad_threshold: %.3f (current %.3f)",
                  suggestion.vad_threshold, current_threshold);
    lines.push_back(buffer);
    lines.push_back("verdict: " + vadcal::VerdictAdvice(suggestion.verdict));
    if (suggestion.quiet_speech_boost) {
        lines.push_back(
            "gain hint: speech is quiet - enable quiet_speech_boost "
            "(applies after a daemon restart)");
    }
    return lines;
}

}  // namespace lwf::cli::calibrate
