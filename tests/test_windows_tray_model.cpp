#include <doctest/doctest.h>

#include "os/WindowsTrayModel.h"

#include <string>

using lwf::wintray::FormatTooltipText;
using lwf::wintray::kNotifyTipMaxChars;
using lwf::wintray::MapStateToTrayStatus;
using lwf::wintray::SleepMenuItemFor;
using lwf::wintray::TooltipForStatus;
using lwf::wintray::TrayStatus;

TEST_CASE("GUI-12: MapStateToTrayStatus applies sleep/waking precedence over FSM and paused") {
    CHECK(MapStateToTrayStatus(State::IDLE, true, 0) == TrayStatus::Ready);
    CHECK(MapStateToTrayStatus(State::IDLE, false, 0) == TrayStatus::Paused);
    CHECK(MapStateToTrayStatus(State::ARMED, true, 0) == TrayStatus::Listening);
    CHECK(MapStateToTrayStatus(State::CAPTURING, true, 0) == TrayStatus::Listening);
    CHECK(MapStateToTrayStatus(State::TRANSCRIBING, true, 0) == TrayStatus::Thinking);
    CHECK(MapStateToTrayStatus(State::POSTPROCESSING, true, 0) == TrayStatus::Thinking);
    CHECK(MapStateToTrayStatus(State::EMITTING, true, 0) == TrayStatus::Thinking);

    CHECK(MapStateToTrayStatus(State::IDLE, true, 1) == TrayStatus::Sleeping);
    CHECK(MapStateToTrayStatus(State::IDLE, false, 1) == TrayStatus::Sleeping);
    CHECK(MapStateToTrayStatus(State::CAPTURING, true, 2) == TrayStatus::Waking);
}

TEST_CASE("GUI-12: TooltipForStatus and FormatTooltipText enforce NOTIFYICONDATAW bounds") {
    CHECK(std::string(TooltipForStatus(TrayStatus::Ready)).find("Ready") != std::string::npos);
    CHECK(std::string(TooltipForStatus(TrayStatus::Listening)).find("Listening") != std::string::npos);
    CHECK(std::string(TooltipForStatus(TrayStatus::Thinking)).find("Transcribing") != std::string::npos);
    CHECK(std::string(TooltipForStatus(TrayStatus::Paused)).find("Paused") != std::string::npos);
    CHECK(std::string(TooltipForStatus(TrayStatus::Sleeping)).find("Sleeping") != std::string::npos);
    CHECK(std::string(TooltipForStatus(TrayStatus::Waking)).find("Waking") != std::string::npos);

    CHECK(FormatTooltipText("") == "Local WisperFlow");
    CHECK(FormatTooltipText("Ready") == "Local WisperFlow - Ready");
    CHECK(FormatTooltipText("Local WisperFlow - Sleeping") == "Local WisperFlow - Sleeping");

    const std::string huge(300, 'x');
    const std::string fitted = FormatTooltipText(huge);
    CHECK(fitted.size() <= kNotifyTipMaxChars);
    CHECK(fitted.rfind("Local WisperFlow - ", 0) == 0);
}

TEST_CASE("GUI-12: SleepMenuItemFor returns live label and enabled state") {
    const auto awake = SleepMenuItemFor(0);
    CHECK(std::string(awake.label) == "Sleep (unload models)");
    CHECK(awake.enabled);

    const auto sleeping = SleepMenuItemFor(1);
    CHECK(std::string(sleeping.label) == "Wake models");
    CHECK(sleeping.enabled);

    const auto waking = SleepMenuItemFor(2);
    CHECK(std::string(waking.label) == "Waking up...");
    CHECK_FALSE(waking.enabled);
}
