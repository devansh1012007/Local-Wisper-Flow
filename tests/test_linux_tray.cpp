#include "os/LinuxTray.h"

#include <doctest/doctest.h>

#include <string>

using lwf::linuxtray::BuildTrayMenu;
using lwf::linuxtray::BuildTraySnapshot;
using lwf::linuxtray::ClassifySniMethod;
using lwf::linuxtray::LinuxTray;
using lwf::linuxtray::LinuxTrayAction;
using lwf::linuxtray::LinuxTrayState;
using lwf::linuxtray::MapFsmStateToTrayState;
using lwf::linuxtray::ResolveTrayMenuAction;
using lwf::linuxtray::SniMethodKind;

TEST_CASE("MapFsmStateToTrayState covers all FSM states, pause, and error precedence") {
    // Error wins over every FSM state and pause state.
    CHECK(MapFsmStateToTrayState(State::IDLE, true, true) == LinuxTrayState::Error);
    CHECK(MapFsmStateToTrayState(State::IDLE, false, true) == LinuxTrayState::Error);
    CHECK(MapFsmStateToTrayState(State::CAPTURING, true, true) == LinuxTrayState::Error);
    CHECK(MapFsmStateToTrayState(State::TRANSCRIBING, true, true) == LinuxTrayState::Error);

    // Paused applies when idle and disabled; in-flight sessions stay visible.
    CHECK(MapFsmStateToTrayState(State::IDLE, false, false) == LinuxTrayState::Paused);
    CHECK(MapFsmStateToTrayState(State::ARMED, false, false) == LinuxTrayState::Listening);
    CHECK(MapFsmStateToTrayState(State::CAPTURING, false, false) == LinuxTrayState::Listening);
    CHECK(MapFsmStateToTrayState(State::TRANSCRIBING, false, false) ==
          LinuxTrayState::Transcribing);

    // Normal enabled flow.
    CHECK(MapFsmStateToTrayState(State::IDLE, true, false) == LinuxTrayState::Idle);
    CHECK(MapFsmStateToTrayState(State::ARMED, true, false) == LinuxTrayState::Listening);
    CHECK(MapFsmStateToTrayState(State::CAPTURING, true, false) == LinuxTrayState::Listening);
    CHECK(MapFsmStateToTrayState(State::TRANSCRIBING, true, false) ==
          LinuxTrayState::Transcribing);
    CHECK(MapFsmStateToTrayState(State::POSTPROCESSING, true, false) ==
          LinuxTrayState::Transcribing);
    CHECK(MapFsmStateToTrayState(State::EMITTING, true, false) == LinuxTrayState::Transcribing);
}

TEST_CASE("BuildTraySnapshot sets distinct icons, status, and bounded tooltips") {
    const auto idle = BuildTraySnapshot(LinuxTrayState::Idle, true);
    const auto listening = BuildTraySnapshot(LinuxTrayState::Listening, true);
    const auto transcribing = BuildTraySnapshot(LinuxTrayState::Transcribing, true);
    const auto paused = BuildTraySnapshot(LinuxTrayState::Paused, false);
    const auto error = BuildTraySnapshot(LinuxTrayState::Error, true, "mic unavailable");

    CHECK(idle.icon_name != listening.icon_name);
    CHECK(listening.icon_name != transcribing.icon_name);
    CHECK(idle.icon_name != paused.icon_name);
    CHECK(error.icon_name != idle.icon_name);

    CHECK(idle.sni_status == "Active");
    CHECK(listening.sni_status == "Active");
    CHECK(transcribing.sni_status == "Active");
    CHECK(paused.sni_status == "Active");
    CHECK(error.sni_status == "NeedsAttention");
    CHECK(error.tooltip_body == "Error: mic unavailable");

    // Empty error detail degrades to a readable fallback.
    CHECK(BuildTraySnapshot(LinuxTrayState::Error, true).tooltip_body == "Error - check logs");

    // Long error details are bounded so panel tooltips cannot bloat.
    const std::string huge(300, 'x');
    const auto bounded = BuildTraySnapshot(LinuxTrayState::Error, true, huge);
    CHECK(bounded.tooltip_body.size() < 140);
    CHECK(bounded.tooltip_body.find("...") != std::string::npos);
}

TEST_CASE("BuildTrayMenu reflects state and toggles Pause/Resume label") {
    const auto enabled_menu = BuildTrayMenu(LinuxTrayState::Idle, true);
    REQUIRE(enabled_menu.size() == 7);
    CHECK_FALSE(enabled_menu[0].enabled);
    CHECK(enabled_menu[0].label == "Status: Idle");
    CHECK(enabled_menu[1].id == lwf::linuxtray::kMenuIdTogglePause);
    CHECK(enabled_menu[1].label == "Pause Dictation");
    CHECK(enabled_menu[2].id == lwf::linuxtray::kMenuIdOpenSettings);
    CHECK(enabled_menu[2].label == "Open Settings");
    CHECK(enabled_menu[3].id == lwf::linuxtray::kMenuIdSleep);
    CHECK(enabled_menu[3].enabled);
    CHECK(enabled_menu[4].separator);
    CHECK(enabled_menu[5].id == lwf::linuxtray::kMenuIdRestart);
    CHECK(enabled_menu[5].label == "Restart Daemon");
    CHECK(enabled_menu[6].id == lwf::linuxtray::kMenuIdQuit);

    const auto paused_menu = BuildTrayMenu(LinuxTrayState::Paused, false);
    REQUIRE(paused_menu.size() == 7);
    CHECK(paused_menu[0].label == "Status: Paused");
    CHECK(paused_menu[1].label == "Resume Dictation");
    CHECK(paused_menu[5].id == lwf::linuxtray::kMenuIdRestart);
    CHECK(paused_menu[6].id == lwf::linuxtray::kMenuIdQuit);

    const auto sleeping_menu = BuildTrayMenu(LinuxTrayState::Sleeping, true);
    REQUIRE(sleeping_menu.size() == 7);
    CHECK(sleeping_menu[0].label == "Status: Sleeping");
    CHECK_FALSE(sleeping_menu[3].enabled);
    CHECK(MapFsmStateToTrayState(State::IDLE, true, false, true) == LinuxTrayState::Sleeping);
}

TEST_CASE("ResolveTrayMenuAction maps known IDs and ignores unknown ones") {
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdTogglePause) ==
          LinuxTrayAction::TogglePause);
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdOpenSettings) ==
          LinuxTrayAction::OpenSettings);
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdSleep) == LinuxTrayAction::Sleep);
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdRestart) == LinuxTrayAction::Restart);
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdQuit) == LinuxTrayAction::Quit);
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdStatus) == LinuxTrayAction::None);
    CHECK(ResolveTrayMenuAction(lwf::linuxtray::kMenuIdSeparator) == LinuxTrayAction::None);
    CHECK(ResolveTrayMenuAction(999) == LinuxTrayAction::None);
}

TEST_CASE("ClassifySniMethod routes SNI, Properties, and DBusMenu methods") {
    CHECK(ClassifySniMethod(lwf::linuxtray::kSniInterface, "Activate") == SniMethodKind::Activate);
    CHECK(ClassifySniMethod(lwf::linuxtray::kSniInterface, "ContextMenu") ==
          SniMethodKind::ContextMenu);
    CHECK(ClassifySniMethod(lwf::linuxtray::kDbusPropertiesInterface, "Get") ==
          SniMethodKind::PropertiesGet);
    CHECK(ClassifySniMethod(lwf::linuxtray::kDbusPropertiesInterface, "GetAll") ==
          SniMethodKind::PropertiesGetAll);
    CHECK(ClassifySniMethod(lwf::linuxtray::kDbusMenuInterface, "GetLayout") ==
          SniMethodKind::MenuGetLayout);
    CHECK(ClassifySniMethod(lwf::linuxtray::kDbusMenuInterface, "Event") ==
          SniMethodKind::MenuEvent);
    CHECK(ClassifySniMethod(lwf::linuxtray::kSniInterface, "DoesNotExist") ==
          SniMethodKind::Unknown);
    CHECK(ClassifySniMethod("org.example.Other", "Activate") == SniMethodKind::Unknown);
}

TEST_CASE("LinuxTray updates snapshot idempotently and drains actions FIFO") {
    LinuxTray tray;
    // On CI/headless (no libdbus-1 or no watcher), Start() returns false safely.
    if (!LinuxTray::DbusAvailable()) {
        CHECK_FALSE(tray.Start());
        CHECK_FALSE(tray.IsRunning());
    }

    const std::uint32_t rev0 = tray.MenuRevision();
    CHECK_FALSE(tray.UpdateState(LinuxTrayState::Idle, true));
    CHECK(tray.MenuRevision() == rev0);

    CHECK(tray.UpdateState(LinuxTrayState::Listening, true));
    CHECK(tray.MenuRevision() == rev0 + 1);
    CHECK(tray.CurrentSnapshot().state == LinuxTrayState::Listening);

    // Duplicate update is suppressed.
    CHECK_FALSE(tray.UpdateState(LinuxTrayState::Listening, true));
    CHECK(tray.MenuRevision() == rev0 + 1);

    CHECK(tray.UpdateState(LinuxTrayState::Error, true, "device lost"));
    CHECK(tray.CurrentSnapshot().sni_status == "NeedsAttention");

    tray.EnqueueAction(LinuxTrayAction::None);
    tray.EnqueueAction(LinuxTrayAction::TogglePause);
    tray.EnqueueAction(LinuxTrayAction::OpenSettings);
    tray.EnqueueAction(LinuxTrayAction::Quit);

    LinuxTrayAction action = LinuxTrayAction::None;
    REQUIRE(tray.PollAction(action));
    CHECK(action == LinuxTrayAction::TogglePause);
    REQUIRE(tray.PollAction(action));
    CHECK(action == LinuxTrayAction::OpenSettings);
    REQUIRE(tray.PollAction(action));
    CHECK(action == LinuxTrayAction::Quit);
    CHECK_FALSE(tray.PollAction(action));

    // Stop() is safe and idempotent.
    tray.Stop();
    tray.Stop();
}
