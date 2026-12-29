#include "os/LinuxWaylandPaste.h"

#include "os/LinuxProcess.h"

#include <sys/stat.h>

#include <vector>

namespace lwf::waylandpaste {
namespace {

// evdev keycodes (linux/input-event-codes.h): KEY_LEFTCTRL, KEY_V.
constexpr int kEvdevLeftCtrl = 29;
constexpr int kEvdevV = 47;

// A socket at `path`: the same presence rule the D-Bus wrapper applies to
// the session bus socket (stat, then S_ISSOCK), without connecting to it.
bool IsSocket(const std::string& path) {
    if (path.empty() || path[0] != '/') {
        return false;  // relative paths depend on the working directory
    }
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        return false;
    }
    return S_ISSOCK(st.st_mode);
}

std::string KeyArg(int keycode, std::uint32_t state) {
    return std::to_string(keycode) + ":" + std::to_string(state);
}

}  // namespace

ParsedBackend ParseBackend(const std::string& value) {
    ParsedBackend parsed;
    if (value.empty() || value == kManualValue) {
        parsed.backend = Backend::Manual;
        parsed.known = true;
        return parsed;
    }
    if (value == kPortalValue) {
        parsed.backend = Backend::Portal;
        parsed.known = true;
        return parsed;
    }
    if (value == kYdotoolValue) {
        parsed.backend = Backend::Ydotool;
        parsed.known = true;
        return parsed;
    }
    parsed.backend = Backend::Manual;
    parsed.known = false;
    return parsed;
}

const char* ToString(Backend backend) {
    switch (backend) {
        case Backend::Portal:
            return kPortalValue;
        case Backend::Ydotool:
            return kYdotoolValue;
        case Backend::Manual:
            break;
    }
    return kManualValue;
}

const std::vector<ChordKey>& PasteChord() {
    static const std::vector<ChordKey> chord = {
        {kKeysymControlLeft, kKeyPressed},
        {kKeysymV, kKeyPressed},
        {kKeysymV, kKeyReleased},
        {kKeysymControlLeft, kKeyReleased},
    };
    return chord;
}

std::vector<std::string> YdotoolKeyArgs() {
    return {"key", KeyArg(kEvdevLeftCtrl, kKeyPressed), KeyArg(kEvdevV, kKeyPressed),
            KeyArg(kEvdevV, kKeyReleased), KeyArg(kEvdevLeftCtrl, kKeyReleased)};
}

std::vector<std::string> YdotoolKeyHelpArgs() {
    return {"key", "--help"};
}

bool HelpNamesKeycodeSyntax(const std::string& help_output) {
    return help_output.find(kYdotoolKeycodeSyntaxMarker) != std::string::npos;
}

std::vector<std::string> YdotoolSocketCandidates(const std::string& socket_env,
                                                 const std::string& runtime_dir) {
    std::vector<std::string> candidates;
    if (!socket_env.empty() && socket_env[0] == '/') {
        candidates.push_back(socket_env);
    }
    if (!runtime_dir.empty() && runtime_dir[0] == '/') {
        candidates.push_back(runtime_dir + "/.ydotool_socket");
    }
    candidates.push_back("/run/ydotoold/socket");
    candidates.push_back("/tmp/.ydotool_socket");
    return candidates;
}

std::string FindYdotoolSocket(const std::string& socket_env, const std::string& runtime_dir) {
    for (const std::string& candidate : YdotoolSocketCandidates(socket_env, runtime_dir)) {
        if (IsSocket(candidate)) {
            return candidate;
        }
    }
    return std::string();
}

YdotoolAvailability ProbeYdotool(const std::string& socket_env, const std::string& runtime_dir) {
    YdotoolAvailability availability;
    availability.binary_on_path = lwf::process::Exists(kYdotoolBinary);
    availability.socket_present = !FindYdotoolSocket(socket_env, runtime_dir).empty();
    return availability;
}

}  // namespace lwf::waylandpaste
