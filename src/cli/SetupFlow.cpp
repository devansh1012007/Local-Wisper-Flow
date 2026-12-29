#include "cli/SetupFlow.h"

#include "core/MessageCatalog.h"

#include <cctype>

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


// --- Issue #85: setup step 2's press-to-capture -------------------------------

std::string CurrentDictationKeyName(const SettingsStore& store) {
    const std::string chord = store.GetString("hotkey_ptt");
    if (!chord.empty()) {
        return lwf::linuxplatform::hotkey::DisplayChord(chord);
    }
    const int keysym = store.GetInt("hotkey_keysym");
    if (keysym > 0) {
        return lwf::linuxkeys::KeysymDisplayName(static_cast<std::uint32_t>(keysym));
    }
    // Neither the chord nor the keysym is set: the effective binding is the
    // code default through hotkey_code (LoadBindings), which setup does not
    // offer by name.
    return std::string();
}

std::string CapturedChordLine(const std::string& stored_label, const std::string& key) {
    return "  captured: " + lwf::linuxplatform::hotkey::DisplayChord(stored_label) + " (saved as " +
           key + ")";
}

std::vector<std::string> CaptureConflictLines(
    const std::string& stored_label,
    const std::vector<lwf::linuxplatform::hotkey::ChordConflict>& conflicts) {
    namespace rules = lwf::linuxplatform::hotkey;
    std::vector<std::string> lines;
    lines.push_back("  WARNING: " + rules::DisplayChord(stored_label) + " shadows " +
                    rules::JoinChordConflicts(conflicts) +
                    " - pressing one fires the other first");
    lines.push_back("  keep it anyway? [y/N]: ");
    return lines;
}

bool AnswerKeepsChord(const std::optional<std::string>& answer) {
    if (!answer.has_value()) {
        return false;  // closed stdin: the previous chord stays
    }
    // The same normalization as every other setup answer (Mains.cpp's
    // NormalizeAnswer): whitespace dropped, lowercased.
    std::string normalized;
    for (const char c : *answer) {
        if (std::isspace(static_cast<unsigned char>(c)) == 0) {
            normalized += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return normalized == "y" || normalized == "yes";
}

std::string ChordTestGrabLine(const lwf::linuxplatform::hotkey::TestReply& reply) {
    using lwf::linuxplatform::hotkey::TestGrab;
    switch (reply.grab) {
        case TestGrab::Grabbed:
            return "grabbed and ready";
        case TestGrab::Conflict:
            return "conflicts with another app on " + reply.conflict_keys;
        case TestGrab::NotGrabbed:
            return "not grabbed (another app may own it, or the layout lacks the key)";
    }
    return std::string();
}

std::string ChordTestResultLine(lwf::linuxplatform::hotkey::TestReplyKind kind) {
    using lwf::linuxplatform::hotkey::TestReplyKind;
    switch (kind) {
        case TestReplyKind::Fired:
            return "  test: the chord fired";
        case TestReplyKind::NotSeen:
            return "  test: the chord was not seen - it is saved; press it within seconds of "
                   "starting the test, or try again";
        case TestReplyKind::Testing:
        case TestReplyKind::Waiting:
            break;  // not a result: the test is still running
    }
    return std::string();
}

int RunDictationKeyCapture(const CaptureSeams& seams, ConfigManager& config) {
    namespace rules = lwf::linuxplatform::hotkey;
    using lwf::cli::trigger::Command;
    using lwf::cli::trigger::ClientResult;
    using lwf::linuxplatform::LearnOutcome;
    const std::string key = rules::kDefaultChordKey;
    constexpr std::int64_t kWindowMs = 11'000;  // the TUI's kHotkeyCaptureWindowMs
    const std::int64_t sent_at = seams.now();
    const ClientResult sent = seams.send(Command::LearnHotkey, key, 5000);
    const std::string refusal = lwf::cli::trigger::LearnHotkeyRefusalReason(sent);
    if (!refusal.empty()) {
        seams.print("  hotkey capture failed: " + refusal);
        return 0;
    }
    seams.print("  press the new chord now (Esc cancels; auto-cancels after 10 s)...");
    std::optional<lwf::linuxplatform::LearnStatus> status;
    while (seams.now() < sent_at + kWindowMs) {
        status = seams.read_status();
        if (status.has_value() &&
            lwf::linuxplatform::IsLearnStatusForCapture(*status, sent_at, kWindowMs)) {
            break;
        }
        seams.wait();
    }
    if (!status.has_value() ||
        !lwf::linuxplatform::IsLearnStatusForCapture(*status, sent_at, kWindowMs)) {
        seams.print("  hotkey capture failed: no chord captured");
        return 0;
    }
    std::string chord;
    switch (status->outcome) {
        case LearnOutcome::Captured:
            chord = status->detail;
            break;
        case LearnOutcome::Conflict: {
            // The daemon saved nothing. The other bindings are read from the
            // FILE, reloaded first: the daemon may have rewritten config.json
            // since setup loaded it (the TUI does the same before its check).
            config.Reload();
            const std::optional<Binding> parsed =
                HotkeyBinding::Parse(status->detail, BindingRole::PushToTalk);
            const std::vector<rules::ChordConflict> conflicts =
                parsed.has_value() ? rules::FindChordConflicts(key, *parsed, config.Store())
                                   : std::vector<rules::ChordConflict>{};
            for (const std::string& line : CaptureConflictLines(status->detail, conflicts)) {
                seams.print(line);
            }
            if (!AnswerKeepsChord(seams.read_line())) {
                seams.print("  cancelled - the previous chord stays");
                return 0;
            }
            if (!seams.save_and_reload(config, key, status->detail)) {
                // R14-5: the chord was never persisted - say so and fail.
                return 1;
            }
            chord = status->detail;
            break;
        }
        case LearnOutcome::Ignored:
            seams.print("  hotkey capture failed: " + status->detail);
            return 0;
        case LearnOutcome::Ended:
        case LearnOutcome::Cancelled:
        case LearnOutcome::TimedOut:
            seams.print("  hotkey capture failed: capture ended without a chord");
            return 0;
    }
    config.Reload();
    seams.print(CapturedChordLine(chord, key));

    // The test: the daemon reports the chord's grab state, then watches for
    // the chord to fire within its window.
    const ClientResult armed = seams.send(Command::TestHotkey, key, 5000);
    std::optional<rules::TestReply> reply = rules::ParseTestReply(armed.response);
    if (!reply.has_value()) {
        seams.print("  chord test failed: " +
                    (armed.response.empty() ? "no reply from the daemon" : armed.response));
        return 0;
    }
    seams.print("  test: " + ChordTestGrabLine(*reply) + " - press the chord now (5 s)...");
    const std::int64_t test_deadline = seams.now() + 7'000;
    while (reply->kind == rules::TestReplyKind::Testing ||
           reply->kind == rules::TestReplyKind::Waiting) {
        if (seams.now() >= test_deadline) {
            seams.print("  test: the daemon stopped answering");
            return 0;
        }
        seams.wait();
        const ClientResult polled = seams.send(Command::TestHotkey, key, 5000);
        const std::optional<rules::TestReply> next = rules::ParseTestReply(polled.response);
        if (!next.has_value()) {
            seams.print("  test: " +
                        (polled.response.empty() ? "no reply from the daemon" : polled.response));
            return 0;
        }
        reply = next;
    }
    seams.print(ChordTestResultLine(reply->kind));
    return 0;
}

}  // namespace lwf::cli::setup
