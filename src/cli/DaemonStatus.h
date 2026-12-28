#pragma once

// Issue #88 (part 1 of 2): the live daemon status line. Doctor used to
// check that files exist while VAD, the hotkey or injection could still be
// dead inside the running daemon - the only honest source for "does
// dictation work right now" is the daemon itself. `--trigger status` (and
// doctor's "daemon (live)" row) ask it over the trigger socket and the
// daemon answers with ONE line of `key=value` pairs:
//
//   ok: engine=<ready|model_load_failed|unavailable>
//       vad=<active|off|unavailable>
//       capture=<ok|unavailable>
//       hotkey=<x11|x11-ungrabbed|evdev|none>
//       injection=<xtest|clipboard|wayland-manual|none>
//       state=<idle|armed|capturing|transcribing|postprocessing|emitting>
//       dictation=<enabled|paused>
//
// (one physical line, space separated). Every value comes from the fixed
// vocabulary below, so the line can never carry a path, a transcript or a
// secret; ParseDaemonStatus rejects anything outside it. A daemon that
// predates the command answers "err: unknown command" and doctor reports
// that as a daemon too old to probe; a newer daemon may add keys, which an
// older doctor ignores.
//
// Xlib-free and header-only on purpose: lwf_tests builds without X11, so
// the vocabulary, the formatter and the parser are pinned by unit tests
// and the daemon/doctor glue stays thin.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lwf::cli::trigger {

// Wire keys (shared by the formatter and the parser so the two can never
// drift).
inline constexpr std::string_view kStatusKeyEngine = "engine";
inline constexpr std::string_view kStatusKeyVad = "vad";
inline constexpr std::string_view kStatusKeyCapture = "capture";
inline constexpr std::string_view kStatusKeyHotkey = "hotkey";
inline constexpr std::string_view kStatusKeyInjection = "injection";
inline constexpr std::string_view kStatusKeyState = "state";
inline constexpr std::string_view kStatusKeyDictation = "dictation";

namespace status {

// engine= - what the running daemon can transcribe with.
inline constexpr std::string_view kEngineReady = "ready";
inline constexpr std::string_view kEngineModelLoadFailed = "model_load_failed";
inline constexpr std::string_view kEngineUnavailable = "unavailable";

// vad= - whether Silero VAD gates silence in the running engine.
inline constexpr std::string_view kVadActive = "active";
inline constexpr std::string_view kVadOff = "off";
inline constexpr std::string_view kVadUnavailable = "unavailable";

// capture= - whether the daemon's audio capture initialized (its E-10
// path). Without it nothing reaches the engine, whatever engine= says.
inline constexpr std::string_view kCaptureOk = "ok";
inline constexpr std::string_view kCaptureUnavailable = "unavailable";

// hotkey= - the backend the daemon is actually running. `x11-ungrabbed`
// is reported when the X11 listener is up but holds no key grab (every
// binding failed to grab, or none is configured): no hotkey event can
// arrive, which is a different fix from "no backend at all".
inline constexpr std::string_view kHotkeyX11 = "x11";
inline constexpr std::string_view kHotkeyX11Ungrabbed = "x11-ungrabbed";
inline constexpr std::string_view kHotkeyEvdev = "evdev";
inline constexpr std::string_view kHotkeyNone = "none";

// injection= - the path the daemon's injector takes for this session.
inline constexpr std::string_view kInjectionXtest = "xtest";
inline constexpr std::string_view kInjectionClipboard = "clipboard";
inline constexpr std::string_view kInjectionWaylandManual = "wayland-manual";
inline constexpr std::string_view kInjectionNone = "none";

// state= - the daemon's dictation FSM state (one token per State).
inline constexpr std::string_view kStateIdle = "idle";
inline constexpr std::string_view kStateArmed = "armed";
inline constexpr std::string_view kStateCapturing = "capturing";
inline constexpr std::string_view kStateTranscribing = "transcribing";
inline constexpr std::string_view kStatePostprocessing = "postprocessing";
inline constexpr std::string_view kStateEmitting = "emitting";

// dictation= - the live pause switch the engine gates on.
inline constexpr std::string_view kDictationEnabled = "enabled";
inline constexpr std::string_view kDictationPaused = "paused";

}  // namespace status

// The seven fields of the status line. Every member must be one of the
// vocabulary tokens above (the daemon fills it from them, the parser only
// ever stores vocabulary tokens) - which is also why string_view is safe
// here: the views point at static storage, never at a caller's buffer.
struct DaemonStatus {
    std::string_view engine;
    std::string_view vad;
    std::string_view capture;
    std::string_view hotkey;
    std::string_view injection;
    std::string_view state;
    std::string_view dictation;
};

// Renders the `key=value` payload (no "ok:" prefix, no newline). Pure -
// pinned by tests together with the parser as a round trip.
inline std::string FormatDaemonStatus(const DaemonStatus& s) {
    std::string out;
    out.reserve(128);
    const auto field = [&out](std::string_view key, std::string_view value) {
        if (!out.empty()) {
            out.push_back(' ');
        }
        out.append(key.data(), key.size());
        out.push_back('=');
        out.append(value.data(), value.size());
    };
    field(kStatusKeyEngine, s.engine);
    field(kStatusKeyVad, s.vad);
    field(kStatusKeyCapture, s.capture);
    field(kStatusKeyHotkey, s.hotkey);
    field(kStatusKeyInjection, s.injection);
    field(kStatusKeyState, s.state);
    field(kStatusKeyDictation, s.dictation);
    return out;
}

namespace detail {

// One bit per status field, in wire order. The parser ORs a field's bit in
// when it accepts the field and requires All at the end, so every field is
// present exactly once or the line is refused. A new field takes the next
// bit and joins All; the per-field "missing" checks in
// tests/test_trigger_socket.cpp fail if it does not, because a stale All
// would accept a line that lacks the new field.
enum StatusField : std::uint32_t {
    Engine = 1u << 0,
    Vad = 1u << 1,
    Capture = 1u << 2,
    Hotkey = 1u << 3,
    Injection = 1u << 4,
    State = 1u << 5,
    Dictation = 1u << 6,
    All = Engine | Vad | Capture | Hotkey | Injection | State | Dictation,
};

template <std::size_t N>
bool MatchVocabulary(std::string_view token, const std::array<std::string_view, N>& allowed,
                     std::string_view& out) {
    for (const std::string_view candidate : allowed) {
        if (token == candidate) {
            out = candidate;  // the vocabulary token, not the input slice
            return true;
        }
    }
    return false;
}

}  // namespace detail

// Parses the daemon's one-line reply (`ok: <pairs>`, exactly what
// trigger::Send returns in ClientResult::response). nullopt for anything
// else: a missing "ok: " prefix (an "err:" reply from a daemon too old to
// know the command, or a client error), a malformed or duplicate token, a
// value outside the vocabulary, or a missing field. Unknown KEYS are
// ignored so a newer daemon can add fields without blinding an older
// doctor. Pure - pinned by tests.
inline std::optional<DaemonStatus> ParseDaemonStatus(const std::string& reply) {
    constexpr std::string_view kOkPrefix = "ok: ";
    std::string_view line(reply);
    if (line.size() < kOkPrefix.size() || line.substr(0, kOkPrefix.size()) != kOkPrefix) {
        return std::nullopt;
    }
    line.remove_prefix(kOkPrefix.size());

    DaemonStatus s;
    std::uint32_t seen = 0;  // detail::StatusField bits of the fields accepted so far
    // One value per key: a duplicate or a value outside the key's
    // vocabulary fails the whole line.
    const auto accept = [&s, &seen](detail::StatusField field, const auto& allowed,
                                    std::string_view value, std::string_view& out) {
        if ((seen & field) != 0 || !detail::MatchVocabulary(value, allowed, out)) {
            return false;
        }
        seen |= field;
        return true;
    };
    while (!line.empty()) {
        const std::size_t space = line.find(' ');
        const std::string_view token = line.substr(0, space);
        const std::size_t eq = token.find('=');
        if (token.empty() || eq == std::string_view::npos || eq == 0 || eq + 1 == token.size()) {
            return std::nullopt;  // double space, or key without value
        }
        const std::string_view key = token.substr(0, eq);
        const std::string_view value = token.substr(eq + 1);
        bool ok = true;
        if (key == kStatusKeyEngine) {
            ok = accept(detail::Engine,
                        std::array{status::kEngineReady, status::kEngineModelLoadFailed,
                                   status::kEngineUnavailable},
                        value, s.engine);
        } else if (key == kStatusKeyVad) {
            ok = accept(detail::Vad,
                        std::array{status::kVadActive, status::kVadOff, status::kVadUnavailable},
                        value, s.vad);
        } else if (key == kStatusKeyCapture) {
            ok = accept(detail::Capture,
                        std::array{status::kCaptureOk, status::kCaptureUnavailable}, value,
                        s.capture);
        } else if (key == kStatusKeyHotkey) {
            ok = accept(detail::Hotkey, std::array{status::kHotkeyX11, status::kHotkeyX11Ungrabbed,
                                                   status::kHotkeyEvdev, status::kHotkeyNone},
                        value, s.hotkey);
        } else if (key == kStatusKeyInjection) {
            ok = accept(detail::Injection,
                        std::array{status::kInjectionXtest, status::kInjectionClipboard,
                                   status::kInjectionWaylandManual, status::kInjectionNone},
                        value, s.injection);
        } else if (key == kStatusKeyState) {
            ok = accept(detail::State,
                        std::array{status::kStateIdle, status::kStateArmed, status::kStateCapturing,
                                   status::kStateTranscribing, status::kStatePostprocessing,
                                   status::kStateEmitting},
                        value, s.state);
        } else if (key == kStatusKeyDictation) {
            ok = accept(detail::Dictation,
                        std::array{status::kDictationEnabled, status::kDictationPaused}, value,
                        s.dictation);
        }
        // Any other key is ignored (forward compatibility).
        if (!ok) {
            return std::nullopt;
        }
        if (space == std::string_view::npos) {
            break;
        }
        if (space + 1 == line.size()) {
            return std::nullopt;  // trailing space
        }
        line.remove_prefix(space + 1);
    }
    if (seen != detail::All) {
        return std::nullopt;  // a field is missing
    }
    return s;
}

}  // namespace lwf::cli::trigger
