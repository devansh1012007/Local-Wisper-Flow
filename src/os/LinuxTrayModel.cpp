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
    view.state_word = ToString(state);
    view.status_item_label = std::string("Status: ") + ToString(state);
    view.pause_item_checked = !dictation_enabled;
    view.pause_item_label = kPauseItemLabel;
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

TrayAction ActionForMenuEvent(int id, const std::string& event_id) {
    if (event_id != "clicked") {
        return TrayAction::NoOp;
    }
    return ActionForMenuId(id);
}

SniProperties MakeSniProperties(const TrayView& view) {
    SniProperties props;
    props.title = view.title;
    props.status = view.status;
    props.icon_name = view.icon_name;
    props.attention_icon_name = view.icon_name;
    props.tooltip_icon_name = view.icon_name;
    props.tooltip_title = view.title;
    props.tooltip_description = view.state_word;
    return props;
}

TrayViewDiff DiffTrayViews(const TrayView& before, const TrayView& after) {
    TrayViewDiff diff;
    diff.status_changed = before.status != after.status;
    diff.tooltip_changed = before.tooltip != after.tooltip || before.title != after.title;
    diff.menu_changed = before.status_item_label != after.status_item_label ||
                        before.pause_item_label != after.pause_item_label ||
                        before.pause_item_checked != after.pause_item_checked;
    return diff;
}

MenuValue MenuValue::AsBool(bool value) {
    MenuValue v;
    v.kind = Kind::Bool;
    v.boolean = value;
    return v;
}

MenuValue MenuValue::AsInt32(std::int32_t value) {
    MenuValue v;
    v.kind = Kind::Int32;
    v.integer = value;
    return v;
}

MenuValue MenuValue::AsString(std::string value) {
    MenuValue v;
    v.kind = Kind::String;
    v.text = std::move(value);
    return v;
}

bool MenuValue::operator==(const MenuValue& other) const {
    if (kind != other.kind) {
        return false;
    }
    switch (kind) {
        case Kind::Bool:
            return boolean == other.boolean;
        case Kind::Int32:
            return integer == other.integer;
        case Kind::String:
            return text == other.text;
    }
    return false;
}

const MenuValue* MenuNode::Find(const std::string& name) const {
    for (const auto& entry : properties) {
        if (entry.first == name) {
            return &entry.second;
        }
    }
    return nullptr;
}

bool MenuNode::operator==(const MenuNode& other) const {
    return id == other.id && properties == other.properties && children == other.children;
}

MenuNode BuildMenuLayout(const TrayView& view) {
    MenuNode root;
    root.id = 0;
    root.properties.emplace_back("type", MenuValue::AsString(kMenuNodeTypeStandard));
    root.properties.emplace_back("children-display", MenuValue::AsString("menu"));
    for (const TrayMenuItem& item : MakeMenu(view)) {
        MenuNode node;
        node.id = item.id;
        node.properties.emplace_back("type", MenuValue::AsString(kMenuNodeTypeStandard));
        node.properties.emplace_back("label", MenuValue::AsString(item.label));
        node.properties.emplace_back("enabled", MenuValue::AsBool(item.enabled));
        if (item.checkable) {
            // DBusMenu toggle-state: 1 = toggled, 0 = not toggled.
            node.properties.emplace_back("checkable", MenuValue::AsBool(true));
            node.properties.emplace_back("toggle-type", MenuValue::AsString("checkmark"));
            node.properties.emplace_back("toggle-state",
                                         MenuValue::AsInt32(item.checked ? 1 : 0));
        }
        root.children.push_back(std::move(node));
    }
    return root;
}

const MenuNode* FindMenuNode(const MenuNode& root, int id) {
    if (root.id == id) {
        return &root;
    }
    for (const MenuNode& child : root.children) {
        if (const MenuNode* found = FindMenuNode(child, id)) {
            return found;
        }
    }
    return nullptr;
}

SettingsApp ResolveSettingsApp(const std::string& exe_dir) {
    SettingsApp app;
    app.path = "local-wisper-flow";
    if (!exe_dir.empty() && exe_dir.front() == '/') {
        const std::string sibling = exe_dir.back() == '/' ? exe_dir + app.path
                                                          : exe_dir + "/" + app.path;
        if (lwf::process::Exists(sibling)) {
            app.path = sibling;
            app.source = SettingsAppSource::ExeSibling;
        }
    }
    return app;
}

std::vector<std::string> BuildSettingsCommand(
    const std::string& terminal_env, const std::function<bool(const std::string&)>& exists,
    const std::string& app) {
    // $TERMINAL first: the user's explicit choice, in the -e form the project
    // has always used for it. A value that cannot be that - unset, empty, a
    // command line, shell syntax, or a name nothing provides - is skipped.
    if (!terminal_env.empty() && IsPlainExecutableToken(terminal_env) && exists(terminal_env)) {
        return {terminal_env, "-e", app};
    }
    for (const TerminalCandidate& candidate : kTerminalCandidates) {
        if (exists(candidate.executable)) {
            std::vector<std::string> argv = {candidate.executable};
            if (candidate.command_option != nullptr) {
                argv.push_back(candidate.command_option);
            }
            argv.push_back(app);
            return argv;
        }
    }
    return {};
}

std::vector<std::string> SettingsCommand(const std::string& app) {
    const char* terminal_env = std::getenv("TERMINAL");
    return BuildSettingsCommand(terminal_env != nullptr ? terminal_env : "", lwf::process::Exists,
                                app);
}

}  // namespace lwf::tray
