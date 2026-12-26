#include "cli/SetupFlow.h"

#include "core/MessageCatalog.h"

namespace lwf::cli::setup {

std::optional<int> ParseChoice(const std::string& answer, int default_choice, int max) {
    if (answer.empty()) {
        return default_choice;
    }
    try {
        const int value = std::stoi(answer);
        if (value >= 1 && value <= max) {
            return value;
        }
    } catch (const std::exception&) {
        // Not a number (or out of int range): an invalid answer, handled
        // by the documented invalid branch - the caller asks again.
    }
    return std::nullopt;
}

std::uint32_t HotkeyKeysymFor(int option) {
    switch (option) {
        case 1:
            return 0xffea;  // XK_Alt_R (Right Alt) - spec 3.3 recommendation
        case 2:
            return 0xffe5;  // XK_Caps_Lock
        default:
            return 0;
    }
}

int EffectiveHotkeyChoice(int choice, int current_keysym) {
    if (choice == 3 && current_keysym <= 0) {
        return 1;  // no current key: "keep" means the default (Right Alt)
    }
    return choice;
}

std::vector<std::string> ModelMenu(const std::vector<model::Row>& rows) {
    std::vector<std::string> lines;
    int index = 1;
    for (const model::Row& row : rows) {
        std::string size;
        if (row.size_bytes >= 1024ull * 1024 * 1024) {
            size = std::to_string(row.size_bytes / (1024ull * 1024 * 1024)) + " GiB";
        } else {
            size = std::to_string(row.size_bytes / (1024ull * 1024)) + " MiB";
        }
        std::string state = row.installed ? " (already installed)" : "";
        lines.push_back(std::to_string(index) + ") " + row.name + " (" + size + ")" + state);
        ++index;
    }
    lines.push_back("9) Skip for now (dictation needs a model - `model install` later)");
    return lines;
}

int ModelChoiceIndex(const std::string& answer, const std::vector<model::Row>& rows) {
    const auto choice = ParseChoice(answer, 1, 9);
    if (!choice.has_value()) {
        return -2;  // invalid input, ask again
    }
    if (*choice == 9) {
        return -1;  // explicit skip
    }
    const int index = *choice - 1;
    if (index >= static_cast<int>(rows.size())) {
        return -2;
    }
    return index;
}

std::string MicTestUnavailableNote() {
    return lwf::catalog::FormatForNotification(ErrorCode::EngineUnavailable);
}

std::vector<std::string> MicDeviceMissingLines(const std::string& mic_device,
                                               const std::vector<std::string>& devices) {
    std::vector<std::string> lines;
    lines.push_back("FAIL: the configured microphone (mic_device '" + mic_device +
                    "') matches no capture device (E-10)");
    if (devices.empty()) {
        lines.push_back("no capture devices found to test");
    } else {
        lines.push_back("available capture devices:");
        for (const std::string& name : devices) {
            lines.push_back("  " + name);
        }
    }
    lines.push_back("dictation falls back to the session default - set mic_device to "
                    "an available device, or clear it (config.json or the settings "
                    "TUI: local-wisper-flow)");
    return lines;
}

}  // namespace lwf::cli::setup
