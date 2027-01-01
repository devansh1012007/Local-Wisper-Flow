#include "os/ModelSleepState.h"

#include <doctest/doctest.h>

#include <chrono>
#include <string>

TEST_CASE("ModelSleepController: exact wake notification message") {
    CHECK(std::string(lwf::kWakeNotificationMessage) ==
          "model waking up from sleep, wait for 2 mins");
}

TEST_CASE("ModelSleepController: sleep, wake-on-hotkey deduplication, and recovery") {
    lwf::ModelSleepController ctrl;
    CHECK(ctrl.State() == lwf::SleepState::Awake);
    CHECK_FALSE(ctrl.IsSleepingOrWaking());
    CHECK(ctrl.TriggerWakeOnHotkey() == lwf::WakeTriggerResult::NotSleeping);

    // Enter sleep once; second call is a no-op.
    CHECK(ctrl.EnterSleep());
    CHECK(ctrl.State() == lwf::SleepState::Sleeping);
    CHECK(ctrl.IsSleepingOrWaking());
    CHECK_FALSE(ctrl.EnterSleep());

    // First hotkey press transitions Sleeping -> Waking.
    CHECK(ctrl.TriggerWakeOnHotkey() == lwf::WakeTriggerResult::StartedWaking);
    CHECK(ctrl.State() == lwf::SleepState::Waking);
    CHECK(ctrl.IsSleepingOrWaking());

    // Second press while waking is deduplicated.
    CHECK(ctrl.TriggerWakeOnHotkey() == lwf::WakeTriggerResult::AlreadyWaking);
    CHECK_FALSE(ctrl.EnterSleep());

    // Failed reload returns to Sleeping so next hotkey retries.
    ctrl.CompleteWake(false);
    CHECK(ctrl.State() == lwf::SleepState::Sleeping);
    CHECK(ctrl.TriggerWakeOnHotkey() == lwf::WakeTriggerResult::StartedWaking);

    // Successful reload returns to Awake.
    ctrl.CompleteWake(true);
    CHECK(ctrl.State() == lwf::SleepState::Awake);
    CHECK_FALSE(ctrl.IsSleepingOrWaking());
    CHECK(ctrl.TriggerWakeOnHotkey() == lwf::WakeTriggerResult::NotSleeping);
}

TEST_CASE("ModelSleepController: repeat wake notice rate limiting") {
    lwf::ModelSleepController ctrl;
    const auto t0 = std::chrono::steady_clock::now();
    ctrl.RecordWakeNotice(t0);
    CHECK_FALSE(ctrl.ShouldEmitRepeatWakeNotice(t0 + std::chrono::milliseconds(500)));
    CHECK(ctrl.ShouldEmitRepeatWakeNotice(t0 + std::chrono::milliseconds(3500)));
    CHECK_FALSE(ctrl.ShouldEmitRepeatWakeNotice(t0 + std::chrono::milliseconds(4000)));
}

TEST_CASE("ModelSleepState: IsSessionStartingEvent classification") {
    CHECK(lwf::IsSessionStartingEvent(EngineEventType::PttPress));
    CHECK(lwf::IsSessionStartingEvent(EngineEventType::Toggle));
    CHECK(lwf::IsSessionStartingEvent(EngineEventType::CommandMode));
    CHECK(lwf::IsSessionStartingEvent(EngineEventType::Retry));
    CHECK_FALSE(lwf::IsSessionStartingEvent(EngineEventType::PttRelease));
    CHECK_FALSE(lwf::IsSessionStartingEvent(EngineEventType::Cancel));
}
