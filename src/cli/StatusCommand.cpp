#include "cli/StatusCommand.h"

#include "core/ConsentGate.h"
#include "core/MessageCatalog.h"

namespace lwf::cli {

std::vector<std::string> FormatStatus(const StatusSnapshot& s) {
    std::vector<std::string> lines;
    lines.push_back("Local WisperFlow " + s.version);
    lines.push_back("daemon:   " +
                    (s.daemon_pid > 0 ? "running (pid " + std::to_string(s.daemon_pid) + ")"
                                     : std::string("not running")));
    lines.push_back("session:  " + s.session);
    lines.push_back("engine:   " +
                    std::string(s.build_has_engine ? "full build"
                                                   : "core build (no STT - E-01)"));
    {
        // Issue #55: report what actually routes. A cloud provider only
        // routes when this build carries the libcurl transport, consent is
        // recorded and the key is in the environment (the router
        // re-evaluates all three live per utterance); anything else routes
        // local and the line says why - the honest degrade.
        std::string line = "stt:      ";
        if (!IsKnownCloudProvider(s.stt_provider)) {
            if (s.stt_provider == "local" || s.stt_provider.empty()) {
                line += s.build_has_engine ? "local whisper"
                                           : "none (no STT engine in this build)";
            } else {
                line += "unknown '" + s.stt_provider + "' - routing local";
            }
        } else if (!s.stt_cloud_transport) {
            line += s.stt_provider + " selected, routing local (no libcurl transport in this build)";
        } else if (!s.stt_consent) {
            line += s.stt_provider + " selected, routing local (consent not accepted)";
        } else if (!s.stt_api_key_present) {
            line += s.stt_provider +
                    " selected, routing local (API key not in the environment)";
        } else {
            line += s.stt_provider + " (cloud, consent accepted)";
        }
        lines.push_back(line);
    }
    lines.push_back("model:    " + s.model_name + " - " + s.model_state);
    // Issue #54: the engine that handled the last completed dictation and,
    // when local, why (fell back / gate). The row always prints - "no
    // dictation yet" is the honest state, not a missing feature - and it
    // comes from the persisted redacted record, not the log.
    lines.push_back("last stt:  " +
                    (s.last_engine.empty() ? std::string("(no dictation yet)")
                                            : s.last_engine));
    {
        // Issue #83: the same pure plan the factory follows (LinuxPlatform)
        // names the backend; the portal cases are new, every older phrase is
        // unchanged.
        std::string evdev_phrase = "none";
        if (s.evdev_enabled && s.caps.evdev_hotkey) {
            evdev_phrase = "evdev (enabled)";
        } else if (s.evdev_enabled) {
            evdev_phrase = "evdev enabled (unavailable: /dev/input not readable)";
        } else if (s.caps.evdev_hotkey) {
            evdev_phrase = "evdev available (disabled)";
        }
        const auto plan = lwf::linuxplatform::PlanHotkeyBackend(
            s.session == "x11", s.session == "wayland", s.wayland_backend, s.caps.portal_hotkey,
            s.evdev_enabled, s.caps.x11_hotkey);
        std::string backend;
        switch (plan.token) {
            case lwf::linuxplatform::HotkeyBackendToken::Portal:
                backend = "portal (GlobalShortcuts)";
                break;
            case lwf::linuxplatform::HotkeyBackendToken::PortalUnsupported:
                backend = "portal unsupported (this desktop's xdg-desktop-portal lacks "
                          "org.freedesktop.portal.GlobalShortcuts); " +
                          evdev_phrase;
                break;
            default:
                backend = s.caps.x11_hotkey ? std::string("X11 grab") : evdev_phrase;
                break;
        }
        lines.push_back("hotkey:   " + backend);
    }
    lines.push_back("today:    " + std::to_string(s.today_dictations) + " dictations, " +
                    std::to_string(s.today_delivered) + " delivered, " +
                    std::to_string(s.today_failed) + " failed, " +
                    std::to_string(s.today_words) + " words");
    if (!s.today_by_reason.empty()) {
        for (const auto& kv : s.today_by_reason) {
            lines.push_back("          " + kv.first + " x" + std::to_string(kv.second));
        }
    }
    // U3 (2026-12-21 review): a quarantined config must not read as healthy.
    // The load already renamed the file; the honest line names both facts.
    // A lingering .bad from an earlier run gets the same honesty.
    std::string config_note;
    if (s.config_quarantined) {
        config_note = " (corrupt - quarantined to config.json.bad, using defaults)";
    } else if (s.config_bad_lingers) {
        config_note = " (no config - the corrupt one was quarantined to "
                      "config.json.bad)";
    }
    lines.push_back("config:   " + s.config_path + config_note);
    lines.push_back("data:     " + s.data_dir);

    // U7 (2026-12-21 review): decode the E-codes this screen printed, once
    // per code, straight from the message catalog - a code with no lookup
    // path is noise. Only the codes status itself can surface (E-01 engine,
    // E-02/E-03 model state) are collected, so the screen stays one page.
    {
        std::vector<std::string> codes;
        if (!s.build_has_engine) {
            codes.push_back("E-01");
        }
        for (const char* id : {"E-02", "E-03"}) {
            if (s.model_state.find(id) != std::string::npos) {
                codes.push_back(id);
            }
        }
        for (const std::string& code : codes) {
            const std::string decoded = lwf::catalog::DecodeLine(code);
            if (!decoded.empty()) {
                lines.push_back("          " + decoded);
            }
        }
    }

    // U4 (2026-12-21 review): a cold start (daemon down, model missing, no
    // engine) used to list the problems with no pointer to what to do next.
    // One conditional footer names the guided path and the fix-command
    // surface; status stays informational (exit 0).
    const bool model_missing = s.model_state.find("missing") != std::string::npos;
    const bool problems = s.daemon_pid <= 0 || model_missing || !s.build_has_engine ||
                          s.config_quarantined || s.config_bad_lingers;
    if (problems) {
        lines.push_back("next:     local-wisper-flow setup (guided first run); "
                        "doctor prints exact fix commands");
    }
    return lines;
}

std::string RedactLine(std::string line, const std::vector<std::string>& phrases) {
    for (const std::string& phrase : phrases) {
        if (phrase.size() < 3) {
            continue;  // avoid redacting noise substrings everywhere
        }
        std::size_t pos = 0;
        while ((pos = line.find(phrase, pos)) != std::string::npos) {
            line.replace(pos, phrase.size(), "[redacted]");
            pos += std::string("[redacted]").size();
        }
    }
    return line;
}

std::vector<std::string> RedactionPhrasesFromHistory(const HistoryStore& history,
                                                    std::size_t limit) {
    // FR-14: the phrases come from history (last `limit` entries, text and
    // raw). Pure over the store - ReportMain passes a READ-ONLY
    // (enabled=false) HistoryStore, so this gathering can never compact,
    // erase or rewrite history.jsonl (the P0 was exactly that).
    std::vector<std::string> phrases;
    const std::vector<HistoryEntry> entries = history.Search("", limit);
    phrases.reserve(entries.size() * 2);
    for (const HistoryEntry& entry : entries) {
        if (!entry.text.empty()) {
            phrases.push_back(entry.text);
        }
        if (!entry.raw.empty()) {
            phrases.push_back(entry.raw);
        }
    }
    return phrases;
}

std::string RenderReport(const ReportModel& model) {
    std::string out;
    out += "Local WisperFlow report\n";
    out += "generated: " + model.generated_utc + "\n";
    out += "version:   " + model.version + "\n";
    out += "session:   " + model.session + "\n\n";

    out += "capability set\n";
    for (const std::string& row : FormatChecks(model.capability_rows)) {
        out += row + "\n";
    }
    out += "\n";

    out += "counters (local stats.json, nothing leaves this machine)\n";
    for (const auto& day : model.days) {
        out += "  " + day.first + ": " + std::to_string(day.second.dictations) +
               " dictations, " + std::to_string(day.second.delivered) + " delivered, " +
               std::to_string(day.second.failed) + " failed, " +
               std::to_string(day.second.words) + " words\n";
        for (const auto& reason : day.second.by_reason) {
            out += "    " + reason.first + " x" + std::to_string(reason.second) + "\n";
        }
    }
    if (model.days.empty()) {
        out += "  (no usage recorded yet)\n";
    }
    out += "\n";

    out += "recent log lines (transcripts removed)\n";
    for (const std::string& line : model.log_lines) {
        out += "  " + RedactLine(line, model.redaction_phrases) + "\n";
    }
    if (model.log_lines.empty()) {
        out += "  (log empty)\n";
    }
    return out;
}

ReportArgs ParseReportArgs(const std::vector<std::string>& args) {
    ReportArgs parsed;
    const std::string usage = "usage: local-wisper-flow report [--out FILE]";
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--out") {
            if (i + 1 >= args.size()) {
                // R16-3: a trailing --out has no value; say so instead of
                // silently writing the default path.
                parsed.error = usage;
                return parsed;
            }
            ++i;
            parsed.out_path = args[i];
        } else if (args[i].rfind("--out=", 0) == 0) {
            // W08-3: the common --key=value spelling used to be silently
            // ignored and the report landed on the default path.
            parsed.out_path = args[i].substr(6);
            if (parsed.out_path.empty()) {
                parsed.error = usage;
                return parsed;
            }
        } else {
            parsed.error = "unknown argument: " + args[i] + "\n" + usage;
            return parsed;
        }
    }
    return parsed;
}

}  // namespace lwf::cli
