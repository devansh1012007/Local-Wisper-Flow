#include "os/LinuxPlatform.h"

#include "core/Log.h"
#include "os/LinuxKeysym.h"

#include <algorithm>
#include <string>
#include <utility>

namespace lwf::linuxplatform {

std::vector<Binding> LoadBindingsLinux(const SettingsStore& settings) {
    std::vector<Binding> bindings = LoadBindings(settings);

    // hotkey_ptt is the explicit cross-platform binding. When it is unset,
    // LoadBindings falls back to the legacy Windows hotkey_code (Right Alt by
    // default). A configured Linux keysym must replace that fallback, not be
    // appended as a second PTT trigger.
    const bool has_explicit_ptt = !settings.GetString("hotkey_ptt").empty();
    const int keysym = settings.GetInt("hotkey_keysym");
    if (keysym <= 0) {
        return bindings;
    }

    const std::uint32_t value = static_cast<std::uint32_t>(keysym);
    const std::uint32_t vk = linuxkeys::KeysymToCoreVk(value);
    if (vk == 0) {
        lwf::Log::Warning("hotkey_keysym " + std::to_string(keysym) +
                          " has no core key mapping; ignored");
        return bindings;
    }

    if (!has_explicit_ptt) {
        bindings.erase(
            std::remove_if(bindings.begin(), bindings.end(),
                           [](const Binding& binding) {
                               return binding.role == BindingRole::PushToTalk;
                           }),
            bindings.end());
    }

    const bool already_present = std::any_of(
        bindings.begin(), bindings.end(), [vk](const Binding& binding) {
            return binding.role == BindingRole::PushToTalk &&
                   binding.keys.size() == 1 && binding.keys.front() == vk;
        });
    if (!already_present) {
        Binding binding;
        binding.role = BindingRole::PushToTalk;
        binding.keys.push_back(vk);
        binding.label = linuxkeys::KeysymDisplayName(value);
        bindings.push_back(std::move(binding));
    }
    return bindings;
}

}  // namespace lwf::linuxplatform
