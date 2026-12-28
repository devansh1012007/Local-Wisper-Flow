#include <doctest/doctest.h>
#include "test_env.h"

#include "cli/CalibrateCommand.h"
#include "core/SettingsStore.h"
#include "core/VadCalibration.h"
#include "ui/tui/SettingsMenuModel.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

// Issue #49: pins for the calibrate command's pure helpers (cli/
// CalibrateCommand.cpp) and for the TUI-facing half of the calibration's
// "applies live" contract: the schema's hot_apply flag (the single source
// of truth for the [applies now]/[restart] row label and MarkSaved's
// restart list) must now classify vad_threshold as live, because the
// daemon's SIGHUP reload pushes it into the running engine.

namespace {

std::string TempConfigPath(const char* tag) {
    return std::string(lwf_test::TempPath("lwf-test-calib-")) + tag + ".json";
}

vadcal::SegmentStats Stats(double peak, double rms) {
    vadcal::SegmentStats stats;
    stats.peak = peak;
    stats.rms = rms;
    stats.samples = 48000;
    return stats;
}

}  // namespace

TEST_CASE("calibrate policy: only NoSeparation refuses to persist") {
    CHECK(lwf::cli::calibrate::ShouldPersist(
        vadcal::Suggestion{0.6, false, vadcal::Verdict::Ok}));
    CHECK(lwf::cli::calibrate::ShouldPersist(
        vadcal::Suggestion{0.4725, true, vadcal::Verdict::TooQuiet}));
    CHECK(lwf::cli::calibrate::ShouldPersist(
        vadcal::Suggestion{0.68, false, vadcal::Verdict::TooNoisy}));
    CHECK(lwf::cli::calibrate::ShouldPersist(
        vadcal::Suggestion{0.6, false, vadcal::Verdict::Clipping}));
    CHECK_FALSE(lwf::cli::calibrate::ShouldPersist(
        vadcal::Suggestion{0.6, false, vadcal::Verdict::NoSeparation}));
}

TEST_CASE("calibrate report: measured levels, suggestion and advice lines") {
    const vadcal::Suggestion suggestion{0.68, false, vadcal::Verdict::TooNoisy};
    const std::vector<std::string> lines =
        lwf::cli::calibrate::FormatReport(Stats(0.04, 0.03), Stats(0.31, 0.087), suggestion,
                                          0.6);

    REQUIRE(lines.size() == 4);
    CHECK(lines[0] == "measured silence: peak 0.0400, rms 0.0300 (48000 samples)");
    CHECK(lines[1] == "measured speech  : peak 0.3100, rms 0.0870 (48000 samples)");
    CHECK(lines[2] == "suggested vad_threshold: 0.680 (current 0.600)");
    // The verdict line carries the pure core's advice verbatim.
    CHECK(lines[3] == "verdict: " + vadcal::VerdictAdvice(vadcal::Verdict::TooNoisy));
}

TEST_CASE("calibrate report: the quiet-speech boost hint gets its own line") {
    const vadcal::Suggestion suggestion{0.4725, true, vadcal::Verdict::TooQuiet};
    const std::vector<std::string> lines =
        lwf::cli::calibrate::FormatReport(Stats(0.0005, 0.0002), Stats(0.003, 0.003),
                                          suggestion, 0.6);
    REQUIRE(lines.size() == 5);
    CHECK(lines[4].find("quiet_speech_boost") != std::string::npos);
    CHECK(lines[4].find("restart") != std::string::npos);
}

TEST_CASE("the TUI row for vad_threshold is labelled applies-now") {
    const std::string path = TempConfigPath("labels");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    bool found = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !found;
         ++group) {
        SettingsMenuModel walker(store);
        for (int step = 0; step < group; ++step) {
            walker.Apply(SettingsMenuModel::Action::Down);
        }
        walker.Apply(SettingsMenuModel::Action::Enter);
        for (const auto& row : walker.item_rows()) {
            if (row.key != "vad_threshold") {
                continue;
            }
            found = true;
            // Issue #49: the schema's hot_apply flag is live now, so the
            // row's marker must say so (the flag is the single source of
            // truth both fields are derived from - they must agree).
            CHECK(row.hot_apply);
            CHECK(row.linux_applies_now);
            const std::string composed =
                SettingsMenuModel::ComposeItemRow(row, false, 100);
            CHECK(composed.find("[applies now]") != std::string::npos);
            CHECK(composed.find("[restart]") == std::string::npos);
        }
    }
    REQUIRE(found);
    std::remove(path.c_str());
}

TEST_CASE("a saved vad_threshold edit is not listed as restart-only") {
    const std::string path = TempConfigPath("marksaved");
    std::remove(path.c_str());
    SettingsStore store(path);
    SettingsMenuModel model(store);

    // Edit the threshold through the editor path (numeric edit is the TUI's
    // bounded adjust flow for the value; the web GUI's slider is the other
    // surface). One model instance owns the whole journey: edit -> dirty ->
    // save -> reload notification.
    bool edited = false;
    for (int group = 0; group < static_cast<int>(model.group_names().size()) && !edited;
         ++group) {
        for (int step = 0; step < group; ++step) {
            model.Apply(SettingsMenuModel::Action::Down);
        }
        model.Apply(SettingsMenuModel::Action::Enter);
        for (int item = 0; item < static_cast<int>(model.item_rows().size()) && !edited;
             ++item) {
            if (model.item_rows()[item].key != "vad_threshold") {
                continue;
            }
            for (int move = 0; move < item; ++move) {
                model.Apply(SettingsMenuModel::Action::Down);
            }
            model.Apply(SettingsMenuModel::Action::Enter);
            REQUIRE(model.page() == SettingsMenuModel::Page::Editor);
            model.SetEditorText("0.75");
            REQUIRE_FALSE(model.CommitEditor().has_value());
            edited = true;
        }
        model.Apply(SettingsMenuModel::Action::Back);
    }
    REQUIRE(edited);
    CHECK(store.GetDouble("vad_threshold") == doctest::Approx(0.75));
    CHECK(model.dirty());

    // The calibration-era contract: after a save + daemon reload, the
    // restart list must NOT name vad_threshold (the reload pushes it into
    // the running engine live), so the save status says everything the
    // daemon reloaded applies now.
    const std::vector<std::string> restart_keys = model.ChangedRestartOnlyKeys();
    CHECK(std::find(restart_keys.begin(), restart_keys.end(), "vad_threshold") ==
          restart_keys.end());
    const std::string status = model.MarkSaved(true, true);
    CHECK(status.find("apply now") != std::string::npos);
    std::remove(path.c_str());
}
