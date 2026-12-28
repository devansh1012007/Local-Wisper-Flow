#include "os/LinuxTrayModel.h"

#include "os/LinuxProcess.h"

#include <cstdlib>

namespace lwf::tray {

const char* ToString(TrayState state) {
    switch (state) {
        case TrayState::Idle:
            return "idle";
        case TrayState::Listening:
            return "listening";
        case TrayState::Transcribing:
            return "transcribing";
        case TrayState::Paused:
            return "paused";
        case TrayState::Error:
            return "error";
    }
    return "idle";
}

namespace {

const char* StatusFor(TrayState state) {
    switch (state) {
        case TrayState::Error:
            return "NeedsAttention";
        case TrayState::Listening:
        case TrayState::Transcribing:
        case TrayState::Paused:
            return "Active";
        case TrayState::Idle:
            return "Passive";
    }
    return "Passive";
}

// SECURITY: $TERMINAL is honored only as a single executable token. A value
// with whitespace or shell syntax is a command line, and parsing one would
// mean re-implementing shell word splitting (or handing it to a shell) - the
// one thing the shell-free runner exists to avoid. Such a value is refused.
bool IsPlainExecutableToken(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    for (const char ch : text) {
        const bool whitespace = ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
        const bool shell_syntax = ch == ';' || ch == '|' || ch == '&' || ch == '$' || ch == '`' ||
                                  ch == '>' || ch == '<' || ch == '(' || ch == ')' ||
                                  ch == '\'' || ch == '"' || ch == '\\';
        if (whitespace || shell_syntax) {
            return false;
        }
    }
    return true;
}

}  // namespace

TrayView MakeTrayView(TrayState state, bool dictation_enabled, const std::string& /*error_text*/) {
    TrayView view;
    view.status = StatusFor(state);
    view.icon_name = kIconName;
    view.title = kTitle;
    view.tooltip = std::string(kTitle) + " - " + ToString(state);
    view.status_item_label = std::string("Status: ") + ToString(state);
    view.pause_item_checked = !dictation_enabled;
    view.pause_item_label = dictation_enabled ? "Pause dictation" : "Resume dictation";
    return view;
}

std::vector<TrayMenuItem> MakeMenu(const TrayView& view) {
    return {
        {kMenuIdStatus, view.status_item_label, false, false, false},
        {kMenuIdTogglePause, view.pause_item_label, true, true, view.pause_item_checked},
        {kMenuIdSettings, "Settings", true, false, false},
    };
}

TrayAction ActionForMenuId(int id) {
    switch (id) {
        case kMenuIdTogglePause:
            return TrayAction::TogglePause;
        case kMenuIdSettings:
            return TrayAction::OpenSettings;
        default:
            return TrayAction::NoOp;
    }
}

std::vector<std::string> SettingsCommand(const std::string& app) {
    if (lwf::process::Exists("xdg-terminal-exec")) {
        return {"xdg-terminal-exec", app};
    }
    const char* terminal_env = std::getenv("TERMINAL");
    if (terminal_env == nullptr) {
        return {};
    }
    const std::string terminal(terminal_env);
    if (!IsPlainExecutableToken(terminal) || !lwf::process::Exists(terminal)) {
        return {};
    }
    return {terminal, "-e", app};
}

}  // namespace lwf::tray
