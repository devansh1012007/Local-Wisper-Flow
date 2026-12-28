#include "test_env.h"

#include "os/LinuxPlatform.h"
#include "os/LinuxKeysym.h"

#include <doctest/doctest.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

SettingsStore SettingsForTest(const char* name) {
    const std::string path = lwf_test::TempPath(name);
    std::remove(path.c_str());
    return SettingsStore(path);
}

std::vector<Binding> PushToTalkBindings(const SettingsStore& settings) {
    const auto all = lwf::linuxplatform::LoadBindingsLinux(settings);
    std::vector<Binding> result;
    for (const Binding& binding : all) {
        if (binding.role == BindingRole::PushToTalk) {
            result.push_back(binding);
        }
    }
    return result;
}

}  // namespace

TEST_CASE("Linux keysym unset preserves the legacy Right Alt fallback") {
    SettingsStore settings = SettingsForTest("linux-hotkey-legacy");
    REQUIRE(settings.GetString("hotkey_ptt").empty());
    CHECK(settings.GetInt("hotkey_keysym") == 0);

    const auto bindings = PushToTalkBindings(settings);
    REQUIRE(bindings.size() == 1);
    REQUIRE(bindings.front().keys.size() == 1);
    CHECK(bindings.front().keys.front() == HotkeyBinding::kRightAlt);
}

TEST_CASE("Linux keysym replaces the legacy Right Alt fallback") {
    SettingsStore settings = SettingsForTest("linux-hotkey-keysym");
    settings.SetInt("hotkey_keysym", static_cast<int>(lwf::linuxkeys::XK_Caps_Lock));

    const auto bindings = PushToTalkBindings(settings);
    REQUIRE(bindings.size() == 1);
    REQUIRE(bindings.front().keys.size() == 1);
    CHECK(bindings.front().keys.front() == HotkeyBinding::kCapsLock);
    CHECK(bindings.front().label == "CapsLock");
}

TEST_CASE("an explicit hotkey_ptt chord remains primary when a Linux keysym is set") {
    SettingsStore settings = SettingsForTest("linux-hotkey-explicit");
    settings.SetString("hotkey_ptt", "Ctrl+Space");
    settings.SetInt("hotkey_keysym", static_cast<int>(lwf::linuxkeys::XK_Caps_Lock));

    const auto bindings = PushToTalkBindings(settings);
    REQUIRE(bindings.size() == 2);
    CHECK(bindings[0].keys.size() == 2);
    CHECK(HotkeyBinding::Serialize(bindings[0]) == "Ctrl+Space");
    REQUIRE(bindings[1].keys.size() == 1);
    CHECK(bindings[1].keys.front() == HotkeyBinding::kCapsLock);
}

TEST_CASE("an invalid Linux keysym does not discard the legacy fallback") {
    SettingsStore settings = SettingsForTest("linux-hotkey-invalid");
    settings.SetInt("hotkey_keysym", 0xFFFFFFFF);

    const auto bindings = PushToTalkBindings(settings);
    REQUIRE(bindings.size() == 1);
    REQUIRE(bindings.front().keys.size() == 1);
    CHECK(bindings.front().keys.front() == HotkeyBinding::kRightAlt);
}
