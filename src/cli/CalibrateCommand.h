#pragma once

// `local-wisper-flow calibrate` (issue #49): the one-click VAD / noise-floor
// calibration. Records a few seconds of silence and speech through the
// configured microphone, suggests (and writes) vad_threshold, hints the
// quiet_speech_boost gain setting, and SIGHUPs the daemon so the value
// applies live to the running engine (the reload block pushes it through
// DictationEngine::SetVadThreshold).
//
// Pure helpers (report formatting, the persistence policy) are unit-tested
// headless here; the interactive loop (stdin prompts, the capture device,
// the daemon pid) is app-only glue in Mains::CalibrateMain, exactly like the
// setup flow's mic test step. The math lives in core/VadCalibration.cpp and
// the capture harness in audio/VadCalibrator.cpp - both link into lwf_tests.

#include "core/VadCalibration.h"

#include <string>
#include <vector>

namespace lwf::cli::calibrate {

// True when the calibration result should be persisted at all: every verdict
// except NoSeparation writes vad_threshold. The refusal case (speech not
// measurably above the measured noise ceiling - user did not speak, dead
// mic) must never overwrite the user's working value with garbage. Pure.
bool ShouldPersist(const vadcal::Suggestion& suggestion);

// The report the CLI prints after a completed calibration: the measured
// levels, the suggestion against the current value, and the verdict advice
// line. Pure (the caller hands in the pre-calibration current threshold).
std::vector<std::string> FormatReport(const vadcal::SegmentStats& silence,
                                       const vadcal::SegmentStats& speech,
                                       const vadcal::Suggestion& suggestion,
                                       double current_threshold);

// The interactive flow (app-only: stdin/stdout, MiniaudioCapture, SIGHUP).
// Returns the process exit code.
int CalibrateMain();

}  // namespace lwf::cli::calibrate
