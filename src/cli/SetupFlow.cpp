#include "cli/SetupFlow.h"

#include "core/MessageCatalog.h"
#include "stt/cloud/LinuxCloudFactory.h"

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

std::vector<std::string> HotkeyMenuLines(int current_keysym,
                                         const std::string& current_ptt,
                                         bool capture_available) {
    std::vector<std::string> lines;
    lines.push_back("1) Right Alt (recommended on most keyboards)");
    lines.push_back("2) Caps Lock");
    const bool has_current = current_keysym > 0 || !current_ptt.empty();
    int next_num = 3;
    if (has_current) {
        lines.push_back(std::to_string(next_num++) + ") Keep the current key");
    }
    if (capture_available) {
        lines.push_back(std::to_string(next_num++) +
                        ") Press to capture a hotkey chord (Escape cancels)");
    } else {
        lines.push_back(std::to_string(next_num++) +
                        ") Press to capture a hotkey chord (unavailable headless - falls back to text entry)");
    }
    lines.push_back(std::to_string(next_num++) + ") Type a hotkey chord (e.g. Ctrl+Shift+F9)");
    return lines;
}

std::pair<bool, std::string> ResolveTypedChord(const std::string& input, BindingRole role) {
    const std::size_t begin = input.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {false, "no chord entered"};
    }
    const std::size_t end = input.find_last_not_of(" \t\r\n");
    const std::string trimmed = input.substr(begin, end - begin + 1);
    return lwf::linuxhotkey::TestChordSupport(trimmed, role);
}

std::vector<std::string> FormatCaptureSummary(
    const std::string& chord,
    const std::vector<lwf::linuxhotkey::ConflictWarning>& warnings) {
    std::vector<std::string> lines;
    lines.push_back("captured chord: " + chord);
    if (warnings.empty()) {
        lines.push_back("conflict check: OK (no conflicts detected)");
    } else {
        for (const lwf::linuxhotkey::ConflictWarning& warning : warnings) {
            lines.push_back("WARNING: " + warning.message);
        }
    }
    return lines;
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
    lines.push_back(std::to_string(index) +
                    ") Skip for now (dictation needs a model - `model install` later)");
    return lines;
}

int ModelChoiceIndex(const std::string& answer, const std::vector<model::Row>& rows) {
    // R14-3: empty catalog has no valid default model; only legacy "9" skips ("1" returns -2).
    if (rows.empty()) {
        if (answer == "9") {
            return -1;
        }
        return -2;
    }
    const int skip_choice = static_cast<int>(rows.size()) + 1;
    const auto choice = ParseChoice(answer, 1, skip_choice);
    if (!choice.has_value()) {
        return -2;  // invalid input, ask again
    }
    if (*choice == skip_choice) {
        return -1;  // explicit skip
    }
    return *choice - 1;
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

std::vector<std::string> SttProviderMenuLines(const std::string& current_provider) {
    std::vector<std::string> lines;
    const std::string current = current_provider.empty() ? "local" : current_provider;
    lines.push_back("1) local (on-device whisper, private)");
    lines.push_back("2) gnani (cloud, requires GNANI_API_KEY)");
    lines.push_back("3) elevenlabs (cloud, requires ELEVENLABS_API_KEY)");
    lines.push_back("4) muse (cloud, requires META_MODEL_API_KEY)");
    lines.push_back("5) Keep current (" + current + ")");
    lines.push_back("Note: Cloud keys can be set in the TUI (press K -> secrets.env); cloud STT also requires stt_consent_accepted.");
    return lines;
}

std::optional<std::string> ParseSttProviderChoice(const std::string& answer,
                                                  const std::string& current_provider) {
    (void)current_provider;
    const auto choice = ParseChoice(answer, 5, 5);
    if (!choice.has_value()) {
        return std::nullopt;
    }
    switch (*choice) {
        case 1:
            return std::string("local");
        case 2:
            return std::string("gnani");
        case 3:
            return std::string("elevenlabs");
        case 4:
            return std::string("muse");
        case 5:
            return std::string("");  // keep current / skip
        default:
            return std::nullopt;
    }
}

std::string CloudConsentHostFor(const std::string& provider) {
    return lwf::cloud::CloudProviderHost(provider);
}

}  // namespace lwf::cli::setup
