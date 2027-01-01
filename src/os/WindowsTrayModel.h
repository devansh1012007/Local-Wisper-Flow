#pragma once

// Pure cross-platform presentation model for WindowsTray (GUI-12).
// Kept free of <windows.h> so Linux CI can unit-test menu IDs, tooltip
// formatting, state precedence, and Sleep/Wake menu labels directly.

#include "core/DictationFSM.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace lwf::wintray {

inline constexpr int kMenuEnable = 1001;
inline constexpr int kMenuSettings = 1002;
inline constexpr int kMenuHistory = 1003;
inline constexpr int kMenuLogs = 1004;
inline constexpr int kMenuAutostart = 1005;
inline constexpr int kMenuQuit = 1006;
inline constexpr int kMenuSleep = 1007;

// NOTIFYICONDATAW::szTip holds 128 wchar_t including the NUL terminator.
inline constexpr std::size_t kNotifyTipMaxChars = 127;

enum class TrayStatus : int {
    Ready = 0,
    Listening = 1,
    Thinking = 2,
    Paused = 3,
    Sleeping = 4,
    Waking = 5,
};

struct SleepMenuSpec {
    const char* label;
    bool enabled;
};

// Maps engine FSM state + enabled flag + sleep_state (0=Awake, 1=Sleeping, 2=Waking)
// to a single tray status for live tooltip rendering.
inline TrayStatus MapStateToTrayStatus(State fsm_state, bool dictation_enabled, int sleep_state) {
    if (sleep_state == 2) {
        return TrayStatus::Waking;
    }
    if (sleep_state == 1) {
        return TrayStatus::Sleeping;
    }
    if (fsm_state == State::ARMED || fsm_state == State::CAPTURING) {
        return TrayStatus::Listening;
    }
    if (fsm_state == State::TRANSCRIBING || fsm_state == State::POSTPROCESSING ||
        fsm_state == State::EMITTING) {
        return TrayStatus::Thinking;
    }
    return dictation_enabled ? TrayStatus::Ready : TrayStatus::Paused;
}

inline const char* TooltipForStatus(TrayStatus status) {
    switch (status) {
        case TrayStatus::Ready:
            return "Local WisperFlow - Ready";
        case TrayStatus::Listening:
            return "Local WisperFlow - Listening...";
        case TrayStatus::Thinking:
            return "Local WisperFlow - Transcribing...";
        case TrayStatus::Paused:
            return "Local WisperFlow - Paused";
        case TrayStatus::Sleeping:
            return "Local WisperFlow - Sleeping";
        case TrayStatus::Waking:
            return "Local WisperFlow - Waking up...";
    }
    return "Local WisperFlow";
}

inline std::string FormatTooltipText(const std::string& status_text) {
    if (status_text.empty()) {
        return "Local WisperFlow";
    }
    std::string out = status_text;
    if (out.rfind("Local WisperFlow", 0) != 0) {
        out = "Local WisperFlow - " + out;
    }
    if (out.size() > kNotifyTipMaxChars) {
        out.resize(kNotifyTipMaxChars);
        // Never split a multi-byte UTF-8 sequence at the truncation boundary.
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
            out.pop_back();
        }
    }
    return out;
}

inline SleepMenuSpec SleepMenuItemFor(int sleep_state) {
    if (sleep_state == 2) {
        return {"Waking up...", false};
    }
    if (sleep_state == 1) {
        return {"Wake models", true};
    }
    return {"Sleep (unload models)", true};
}

}  // namespace lwf::wintray
