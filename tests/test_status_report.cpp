// Status + report tests (P2-4, FR-14): the one-screen status shape and the
// report redaction contract - the plant-phrase test plants a known
// transcript in the log tail and proves it cannot reach the report body.

#include "cli/StatusCommand.h"
#include "core/StatsStore.h"

#include <doctest/doctest.h>

#include <map>
#include <string>
#include <vector>

namespace {

lwf::cli::StatusSnapshot BaseSnapshot() {
    lwf::cli::StatusSnapshot s;
    s.version = "0.1.0";
    s.daemon_pid = 4242;
    s.session = "x11";
    s.caps.x11_hotkey = true;
    s.build_has_engine = true;
    s.model_name = "ggml-base.en.bin";
    s.model_state = "present, sha256 verified";
    s.today_dictations = 3;
    s.today_delivered = 2;
    s.today_failed = 1;
    s.today_words = 41;
    s.today_by_reason["InjectBlockedElevated"] = 1;
    s.config_path = "/home/u/.local/share/LocalWisperFlow/config.json";
    s.data_dir = "/home/u/.local/share/LocalWisperFlow";
    return s;
}

}  // namespace

TEST_CASE("status renders every contract line") {
    const auto lines = lwf::cli::FormatStatus(BaseSnapshot());
    REQUIRE(lines.size() >= 9);
    CHECK(lines[0] == "Local WisperFlow 0.1.0");
    bool saw_daemon = false, saw_session = false, saw_engine = false, saw_model = false,
         saw_today = false, saw_reason = false, saw_config = false, saw_data = false;
    for (const std::string& line : lines) {
        if (line.find("running (pid 4242)") != std::string::npos) saw_daemon = true;
        if (line.find("session:  x11") != std::string::npos) saw_session = true;
        if (line.find("engine:   full build") != std::string::npos) saw_engine = true;
        if (line.find("ggml-base.en.bin - present, sha256 verified") != std::string::npos)
            saw_model = true;
        if (line.find("3 dictations, 2 delivered, 1 failed, 41 words") != std::string::npos)
            saw_today = true;
        if (line.find("InjectBlockedElevated x1") != std::string::npos) saw_reason = true;
        if (line.find("config:   ") == 0) saw_config = true;
        if (line.find("data:     ") == 0) saw_data = true;
    }
    CHECK(saw_daemon);
    CHECK(saw_session);
    CHECK(saw_engine);
    CHECK(saw_model);
    CHECK(saw_today);
    CHECK(saw_reason);
    CHECK(saw_config);
    CHECK(saw_data);
}

TEST_CASE("status marks a light build engine honestly (E-01)") {
    lwf::cli::StatusSnapshot s = BaseSnapshot();
    s.build_has_engine = false;
    const auto lines = lwf::cli::FormatStatus(s);
    bool saw = false;
    for (const std::string& line : lines) {
        if (line.find("core build (no STT - E-01)") != std::string::npos) {
            saw = true;
        }
    }
    CHECK(saw);
}

TEST_CASE("RedactLine removes planted transcript phrases") {
    const std::vector<std::string> phrases = {"the quick brown fox", "hinglish sentence here"};
    CHECK(lwf::cli::RedactLine("engine: transcript was: the quick brown fox", phrases) ==
          "engine: transcript was: [redacted]");
    CHECK(lwf::cli::RedactLine("unrelated line", phrases) == "unrelated line");
    // all occurrences
    CHECK(lwf::cli::RedactLine("the quick brown fox and the quick brown fox", phrases) ==
          "[redacted] and [redacted]");
    // short phrases are ignored as noise
    CHECK(lwf::cli::RedactLine("ab", {"ab"}) == "ab");
    CHECK(lwf::cli::RedactLine("abc", {"ab"}) == "abc");
}

TEST_CASE("RenderReport never contains the planted transcript (FR-14)") {
    lwf::cli::ReportModel model;
    model.version = "0.1.0";
    model.generated_utc = "2026-12-19T00:00:00Z";
    model.session = "x11";
    {
        DayStats day;
        day.dictations = 2;
        day.delivered = 1;
        day.failed = 1;
        day.words = 20;
        day.by_reason["InjectFailed"] = 1;
        model.days["2026-12-19"] = day;
    }
    model.log_lines = {
        "2026-12-19 10:00:00 engine: injected: text ready",
        "2026-12-19 10:00:01 debug transcript: the quick brown fox jumps again",
        "2026-12-19 10:00:02 engine: dictation discarded: microphone lost",
    };
    model.redaction_phrases = {"the quick brown fox jumps again"};

    const std::string body = lwf::cli::RenderReport(model);
    CHECK(body.find("Local WisperFlow report") != std::string::npos);
    CHECK(body.find("2026-12-19: 2 dictations, 1 delivered, 1 failed, 20 words") !=
          std::string::npos);
    CHECK(body.find("InjectFailed x1") != std::string::npos);
    // The plant phrase must not appear anywhere in the report body.
    CHECK(body.find("the quick brown fox jumps again") == std::string::npos);
    CHECK(body.find("[redacted]") != std::string::npos);
    // clean log lines survive
    CHECK(body.find("injected: text ready") != std::string::npos);
}

TEST_CASE("RenderReport handles empty counters and logs") {
    lwf::cli::ReportModel model;
    model.version = "0.1.0";
    model.generated_utc = "2026-12-19T00:00:00Z";
    model.session = "headless";
    const std::string body = lwf::cli::RenderReport(model);
    CHECK(body.find("(no usage recorded yet)") != std::string::npos);
    CHECK(body.find("(log empty)") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Issue #54: the status screen's "last stt" row - the engine that handled
// the last completed dictation, from the persisted stats.json record (never
// from lwf.log). The row always prints; "no dictation yet" is the honest
// state before the first dictation, not a missing feature.
// ---------------------------------------------------------------------------

TEST_CASE("#54: status renders the last-engine row from the record") {
    for (const char* summary :
         {"cloud (gnani)",
          "local (fell back: provider=gnani error=timeout)",
          "local (gate: stt_consent_accepted is false)"}) {
        lwf::cli::StatusSnapshot s = BaseSnapshot();
        s.last_engine = summary;
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        const std::string expected = "last stt:  " + std::string(summary);
        for (const std::string& line : lines) {
            if (line == expected) {
                saw = true;
            }
        }
        CHECK(saw);
    }
}

TEST_CASE("status distinguishes evdev availability from the opt-in setting") {
    lwf::cli::StatusSnapshot snapshot;
    snapshot.version = "0.1.0";
    snapshot.session = "wayland";
    snapshot.caps.evdev_hotkey = true;
    snapshot.evdev_enabled = false;
    auto lines = lwf::cli::FormatStatus(snapshot);
    bool saw_available_disabled = false;
    for (const std::string& line : lines) {
        if (line.find("hotkey:   evdev available (disabled)") == 0) {
            saw_available_disabled = true;
        }
    }
    CHECK(saw_available_disabled);

    snapshot.evdev_enabled = true;
    lines = lwf::cli::FormatStatus(snapshot);
    bool saw_enabled = false;
    for (const std::string& line : lines) {
        if (line.find("hotkey:   evdev (enabled)") == 0) {
            saw_enabled = true;
        }
    }
    CHECK(saw_enabled);

    snapshot.caps.evdev_hotkey = false;
    lines = lwf::cli::FormatStatus(snapshot);
    bool saw_unavailable = false;
    for (const std::string& line : lines) {
        if (line.find("hotkey:   evdev enabled (unavailable") == 0) {
            saw_unavailable = true;
        }
    }
    CHECK(saw_unavailable);
}

TEST_CASE("#54: status says no dictation yet when no engine record exists") {
    lwf::cli::StatusSnapshot s = BaseSnapshot();
    s.last_engine.clear();
    const auto lines = lwf::cli::FormatStatus(s);
    bool saw = false;
    for (const std::string& line : lines) {
        if (line == "last stt:  (no dictation yet)") {
            saw = true;
        }
    }
    CHECK(saw);
}

TEST_CASE("#54: the last-engine row lands between the model and the hotkey rows") {
    lwf::cli::StatusSnapshot s = BaseSnapshot();
    s.last_engine = "cloud (gnani)";
    const auto lines = lwf::cli::FormatStatus(s);
    std::size_t last_stt_at = std::string::npos;
    std::size_t model_at = std::string::npos;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find("last stt:  cloud (gnani)") == 0) last_stt_at = i;
        if (lines[i].find("model:    ") == 0) model_at = i;
    }
    REQUIRE(last_stt_at != std::string::npos);
    REQUIRE(model_at != std::string::npos);
    CHECK(last_stt_at == model_at + 1);
}


// Issue #55: the honest stt: line - what the config selects AND what
// actually routes (transport in the build, consent, env key), with the
// degrade reason spelled out for each missing input.
TEST_CASE("status reports the honest stt routing line (#55)") {
    lwf::cli::StatusSnapshot s = BaseSnapshot();
    s.stt_provider = "gnani";
    s.stt_cloud_transport = true;
    s.stt_consent = true;
    s.stt_api_key_present = true;
    const auto lines = lwf::cli::FormatStatus(s);
    bool saw = false;
    for (const std::string& line : lines) {
        if (line.find("stt:      gnani (cloud, consent accepted)") != std::string::npos) {
            saw = true;
        }
    }
    CHECK(saw);
}

TEST_CASE("status names the cloud degrade reasons (#55)") {
    lwf::cli::StatusSnapshot s = BaseSnapshot();
    s.stt_provider = "gnani";
    // no transport in the build
    {
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        for (const std::string& line : lines) {
            if (line.find("stt:      gnani selected, routing local (no libcurl transport in "
                          "this build)") != std::string::npos) {
                saw = true;
            }
        }
        CHECK(saw);
    }
    // transport present, consent missing
    s.stt_cloud_transport = true;
    {
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        for (const std::string& line : lines) {
            if (line.find("stt:      gnani selected, routing local (consent not "
                          "accepted)") != std::string::npos) {
                saw = true;
            }
        }
        CHECK(saw);
    }
    // consent recorded, key missing
    s.stt_consent = true;
    {
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        for (const std::string& line : lines) {
            if (line.find("stt:      gnani selected, routing local (API key not in the "
                          "environment)") != std::string::npos) {
                saw = true;
            }
        }
        CHECK(saw);
    }
}

TEST_CASE("status renders the local default and unknown providers honestly (#55)") {
    lwf::cli::StatusSnapshot s = BaseSnapshot();
    s.stt_provider = "local";
    {
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        for (const std::string& line : lines) {
            if (line == "stt:      local whisper") {
                saw = true;
            }
        }
        CHECK(saw);
    }
    // a light build has no local engine either
    s.build_has_engine = false;
    {
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        for (const std::string& line : lines) {
            if (line == "stt:      none (no STT engine in this build)") {
                saw = true;
            }
        }
        CHECK(saw);
    }
    s.build_has_engine = true;
    s.stt_provider = "vendor-x";
    {
        const auto lines = lwf::cli::FormatStatus(s);
        bool saw = false;
        for (const std::string& line : lines) {
            if (line.find("stt:      unknown 'vendor-x' - routing local") !=
                std::string::npos) {
                saw = true;
            }
        }
        CHECK(saw);
    }
}
