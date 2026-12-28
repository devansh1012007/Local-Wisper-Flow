#include "os/LinuxPlatform.h"

#include "core/Log.h"
#include "os/LinuxKeysym.h"

#include <algorithm>
#include <string>
#include <utility>

namespace lwf::linuxplatform {

std::vector<Binding> LoadBindingsLinux(const SettingsStore& settings) {
    std::vector<Binding> bindings = LoadBindings(settings);

    // An explicit hotkey_ptt chord wins outright: the packaged config ships
    // Right Alt as a keysym, which must not stay bound beside it (#57).
    if (!settings.GetString("hotkey_ptt").empty()) {
        return bindings;
    }
    // Otherwise LoadBindings fell back to the Windows hotkey_code (Right Alt),
    // and a configured keysym replaces that fallback.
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

    bindings.erase(
        std::remove_if(bindings.begin(), bindings.end(),
                       [](const Binding& binding) {
                           return binding.role == BindingRole::PushToTalk;
                       }),
        bindings.end());
    Binding binding;
    binding.role = BindingRole::PushToTalk;
    binding.keys.push_back(vk);
    binding.label = linuxkeys::KeysymDisplayName(value);
    bindings.push_back(std::move(binding));
    return bindings;
}

}  // namespace lwf::linuxplatform
