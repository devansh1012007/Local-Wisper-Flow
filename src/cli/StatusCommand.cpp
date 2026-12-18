#include "cli/StatusCommand.h"

namespace lwf::cli {

std::vector<std::string> FormatStatus(const StatusSnapshot& s) {
    std::vector<std::string> lines;
    lines.push_back("Local Wisper Flow " + s.version);
    lines.push_back("daemon:   " +
                    (s.daemon_pid > 0 ? "running (pid " + std::to_string(s.daemon_pid) + ")"
                                     : std::string("not running")));
    lines.push_back("session:  " + s.session);
    lines.push_back("engine:   " +
                    std::string(s.build_has_engine ? "full build"
                                                   : "core build (no STT - E-01)"));
    lines.push_back("model:    " + s.model_name + " - " + s.model_state);
    {
        std::string backend = "none";
        if (s.caps.x11_hotkey) {
            backend = "X11 grab";
        } else if (s.caps.evdev_hotkey) {
            backend = "evdev (opt-in)";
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
    lines.push_back("config:   " + s.config_path);
    lines.push_back("data:     " + s.data_dir);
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

std::string RenderReport(const ReportModel& model) {
    std::string out;
    out += "Local Wisper Flow report\n";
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

}  // namespace lwf::cli
