// Report redaction tests (FA cluster, post-fix review 2026-12-21): the P0
// regression pin and the CLI fixes that came with it.
//
// (a) P0: `report` used to wipe history.jsonl. ReportMain constructs
//     HistoryStore(path, enabled=false, keep_raw=false, max_entries=0,
//     max_age_days=0) READ-ONLY - the ctor must not compact a disabled
//     store, and degenerate retention args (<=0) must mean "unlimited",
//     never "erase everything". The file must stay byte-identical and
//     Search must still see the entries.
// (b) FR-14 wiring: the redaction phrases come from that read-only store
//     (RedactionPhrasesFromHistory) and transcripts planted in a log tail
//     cannot reach the rendered report body.
// (c) The CLI fixes shipped with the cluster: U2 (real permission modes in
//     the report's capability rows), U3 (quarantine truth), U4 (status
//     next-step footer), U5 (enable vs --now), U6 (doctor labels),
//     U7 (E-code decode), U10 (TERM + drift rows), W08-3/W08-4 (argument
//     parsing helpers for the dispatcher).

#include "cli/Autostart.h"
#include "cli/Doctor.h"
#include "cli/ModelCommand.h"
#include "cli/StatusCommand.h"
#include "core/HistoryStore.h"
#include "core/MessageCatalog.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

std::string TempPath(const char* name) {
    // W09-3: pid-scoped so concurrent lwf_tests runs cannot collide on the
    // same .jsonl fixture (matches the pid-scoped fake-asset dirs below).
    return (std::filesystem::temp_directory_path() /
            ("lwf_report_" + lwf_test::PidToken() + "_" + name + ".jsonl"))
        .string();
}

std::string ReadAll(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Seeds history.jsonl the way the daemon writes it (one JSON object per
// line; raw only when the daemon had keep_raw on).
void SeedHistory(const std::string& path, const std::vector<HistoryEntry>& entries) {
    std::ofstream file(path, std::ios::trunc);
    for (const HistoryEntry& entry : entries) {
        file << "{\"ts\":" << entry.timestamp << ",\"text\":\"" << entry.text << "\"";
        if (!entry.raw.empty()) {
            file << ",\"raw\":\"" << entry.raw << "\"";
        }
        file << "}\n";
    }
}

HistoryEntry Entry(std::int64_t ts, std::string text, std::string raw = "") {
    HistoryEntry entry;
    entry.timestamp = ts;
    entry.text = std::move(text);
    entry.raw = std::move(raw);
    entry.app_profile = "default";
    entry.duration_ms = 1200;
    entry.language = "en";
    return entry;
}

// A fake systemctl for the autostart enable paths: answers per subcommand
// ($1 is always "--user"). enable -> `enable_exit`; everything else ->
// exit 0. Records its argv like the fake in test_cli_autostart.cpp.
void WriteFakeSystemctl(const std::string& dir, int enable_exit) {
    const std::string path = dir + "/bin/systemctl";
    std::filesystem::create_directories(dir + "/bin");
    std::ofstream out(path, std::ios::trunc);
    out << "#!/bin/sh\n"
        << "echo \"$@\" >> " << dir << "/ctl.log\n"
        << "if [ \"$2\" = \"enable\" ]; then exit " << enable_exit << "; fi\n"
        << "exit 0\n";
    out.close();
    ::chmod(path.c_str(), 0755);
}

const lwf::cli::CheckResult* Find(const std::vector<lwf::cli::CheckResult>& rows,
                                  const std::string& name) {
    for (const auto& row : rows) {
        if (row.name == name) {
            return &row;
        }
    }
    return nullptr;
}

// Scoped XDG_CONFIG_HOME/PATH override (the autostart tests need both to
// point at a sandbox); restores the previous values on scope exit so the
// other test files in this binary are unaffected.
class EnvScope {
public:
    EnvScope(const std::string& xdg_config, const std::string& path) {
        const char* old_xdg = std::getenv("XDG_CONFIG_HOME");
        had_xdg_ = old_xdg != nullptr;
        old_xdg_ = had_xdg_ ? old_xdg : "";
        const char* old_path = std::getenv("PATH");
        had_path_ = old_path != nullptr;
        old_path_ = had_path_ ? old_path : "";
        lwf_test::SetEnv("XDG_CONFIG_HOME", xdg_config.c_str());
        lwf_test::SetEnv("PATH", path.c_str());
    }
    ~EnvScope() {
        if (had_xdg_) {
            lwf_test::SetEnv("XDG_CONFIG_HOME", old_xdg_.c_str());
        } else {
            lwf_test::UnsetEnv("XDG_CONFIG_HOME");
        }
        if (had_path_) {
            lwf_test::SetEnv("PATH", old_path_.c_str());
        } else {
            lwf_test::UnsetEnv("PATH");
        }
    }
    EnvScope(const EnvScope&) = delete;
    EnvScope& operator=(const EnvScope&) = delete;

private:
    bool had_xdg_ = false;
    bool had_path_ = false;
    std::string old_xdg_;
    std::string old_path_;
};

}  // namespace

// ---------------------------------------------------------------------------
// (a) The P0: a read-only store can never rewrite history.jsonl.
// ---------------------------------------------------------------------------

TEST_CASE("read-only construction leaves history.jsonl byte-identical (P0)") {
    const std::string path = TempPath("readonly");
    std::filesystem::remove(path);
    SeedHistory(path, {Entry(NowSeconds() - 60, "Hello, world! This is a secret transcript."),
                       Entry(NowSeconds() - 30, "Second utterance alpha.")});
    const std::string before = ReadAll(path);
    struct stat before_st {};
    REQUIRE(::stat(path.c_str(), &before_st) == 0);

    // Exactly how ReportMain constructs the store: enabled=false,
    // max_entries=0, max_age_days=0. The ctor used to compact this into an
    // empty file (cutoff = now - 0 erased every entry, then the count cap
    // erased the rest).
    HistoryStore history(path, /*enabled=*/false, /*keep_raw=*/false,
                          /*max_entries=*/0, /*max_age_days=*/0);

    REQUIRE(history.Size() == 2);
    const auto entries = history.Search("", 50);
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].text == "Second utterance alpha.");  // newest first
    // The file on disk must be untouched - byte-identical, not just
    // "still exists" ...
    CHECK(ReadAll(path) == before);
    // ... and never rewritten: the modification timestamp is unchanged
    // (the old compaction replaced the file via tmp+rename).
    struct stat after_st {};
    REQUIRE(::stat(path.c_str(), &after_st) == 0);
    CHECK(before_st.st_mtim.tv_sec == after_st.st_mtim.tv_sec);
    CHECK(before_st.st_mtim.tv_nsec == after_st.st_mtim.tv_nsec);
}

TEST_CASE("degenerate retention args mean unlimited, never wipe (P0)") {
    // max_age_days=0 + enabled=true: ancient entries survive (the old code
    // computed cutoff = now - 0 and erased every entry as "expired").
    const std::string age_path = TempPath("age_zero");
    std::filesystem::remove(age_path);
    SeedHistory(age_path, {Entry(1000, "ancient one"), Entry(2000, "ancient two"),
                           Entry(NowSeconds(), "fresh")});
    {
        HistoryStore history(age_path, /*enabled=*/true, /*keep_raw=*/false,
                             /*max_entries=*/0, /*max_age_days=*/0);
        CHECK(history.Size() == 3);  // nothing erased by age
    }
    CHECK(ReadAll(age_path).find("ancient one") != std::string::npos);
    CHECK(ReadAll(age_path).find("ancient two") != std::string::npos);

    // max_entries=0 + enabled=true: no count cap either (the old code kept
    // max_entries_=0 entries, i.e. none).
    const std::string count_path = TempPath("count_zero");
    std::filesystem::remove(count_path);
    SeedHistory(count_path, {Entry(NowSeconds() - 30, "one"), Entry(NowSeconds() - 20, "two"),
                             Entry(NowSeconds() - 10, "three")});
    {
        HistoryStore history(count_path, /*enabled=*/true, /*keep_raw=*/false,
                             /*max_entries=*/0, /*max_age_days=*/0);
        CHECK(history.Size() == 3);
    }
    CHECK(ReadAll(count_path).find("three") != std::string::npos);
}

TEST_CASE("a positive count cap still compacts to the newest entries") {
    const std::string path = TempPath("cap_one");
    std::filesystem::remove(path);
    SeedHistory(path, {Entry(NowSeconds() - 30, "older"), Entry(NowSeconds() - 20, "middle"),
                       Entry(NowSeconds() - 10, "newest")});
    HistoryStore history(path, /*enabled=*/true, /*keep_raw=*/false,
                         /*max_entries=*/1, /*max_age_days=*/0);
    CHECK(history.Size() == 1);
    const auto entries = history.Search("", 10);
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].text == "newest");  // the newest survives, not the oldest
    CHECK(ReadAll(path).find("newest") != std::string::npos);
    CHECK(ReadAll(path).find("older") == std::string::npos);
}

// ---------------------------------------------------------------------------
// (b) FR-14: the phrases flow from a real (read-only) store into the report.
// ---------------------------------------------------------------------------

TEST_CASE("RedactionPhrasesFromHistory collects text and raw from the last entries") {
    const std::string path = TempPath("phrases");
    std::filesystem::remove(path);
    SeedHistory(path, {Entry(NowSeconds() - 40, "first clean text", "first raw audio"),
                       Entry(NowSeconds() - 20, "second clean text", "second raw audio")});
    HistoryStore history(path, /*enabled=*/false, /*keep_raw=*/false,
                         /*max_entries=*/0, /*max_age_days=*/0);

    const std::vector<std::string> phrases = lwf::cli::RedactionPhrasesFromHistory(history);
    REQUIRE(phrases.size() == 4);  // text + raw per entry
    CHECK(phrases[0] == "second clean text");  // newest first
    CHECK(phrases[1] == "second raw audio");
    CHECK(phrases[2] == "first clean text");
    CHECK(phrases[3] == "first raw audio");
    // Gathering is read-only: the seeded file is untouched.
    CHECK(ReadAll(path).find("first clean text") != std::string::npos);
    CHECK(ReadAll(path).find("second raw audio") != std::string::npos);
}

TEST_CASE("report renders [redacted] for transcripts planted in the log tail (FR-14)") {
    const std::string path = TempPath("e2e");
    std::filesystem::remove(path);
    SeedHistory(path, {Entry(NowSeconds() - 40, "Hello, world! This is a secret transcript."),
                       Entry(NowSeconds() - 20, "Second utterance alpha.")});

    // The exact ReportMain shape: read-only store -> phrases -> report.
    HistoryStore history(path, /*enabled=*/false, /*keep_raw=*/false,
                         /*max_entries=*/0, /*max_age_days=*/0);
    lwf::cli::ReportModel model;
    model.version = "0.1.0";
    model.generated_utc = "2026-12-21T10:00:00Z";
    model.session = "headless";
    model.log_lines = {
        "2026-12-21T10:00:05Z DEBUG transcript: Hello, world! This is a secret transcript.",
        "2026-12-21T10:00:06Z INFO engine: injected text",
        "2026-12-21T10:00:09Z DEBUG transcript: Second utterance alpha.",
    };
    model.redaction_phrases = lwf::cli::RedactionPhrasesFromHistory(history);
    REQUIRE(model.redaction_phrases.size() == 2);

    const std::string body = lwf::cli::RenderReport(model);
    CHECK(body.find("[redacted]") != std::string::npos);
    CHECK(body.find("secret transcript") == std::string::npos);
    CHECK(body.find("Second utterance alpha") == std::string::npos);
    // clean lines survive
    CHECK(body.find("injected text") != std::string::npos);
    // and the source of the phrases is still on disk, untouched
    CHECK(ReadAll(path).find("secret transcript") != std::string::npos);
}

// ---------------------------------------------------------------------------
// (c) The CLI fixes.
// ---------------------------------------------------------------------------

TEST_CASE("U2: real permission modes render an ok data-dir row, no <missing>") {
    lwf::cli::DoctorInputs in;
    in.session = lwf::linuxplatform::Session::X11;
    in.caps.x11_hotkey = true;
    in.build_has_engine = true;
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = true;
    in.model_expected_sha = std::string(64, 'a');
    in.model_actual_sha = std::string(64, 'a');
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.config_exists = true;
    in.data_dir_mode = "0700";
    in.config_mode = "0600";
    in.term = "xterm-256color";

    const auto rows = lwf::cli::Diagnose(in);
    const auto* perms = Find(rows, "data dir permissions");
    REQUIRE(perms != nullptr);
    CHECK(perms->required);
    CHECK(perms->ok);  // the report's old inputs (empty modes) failed here
    CHECK(perms->fix.empty());
    for (const std::string& line : lwf::cli::FormatChecks(rows)) {
        CHECK(line.find("<missing>") == std::string::npos);
    }
}

TEST_CASE("U3: a corrupt config row names the quarantine and the rename-back") {
    lwf::cli::DoctorInputs in;
    in.build_has_engine = false;
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = false;  // the load quarantined the file
    in.data_dir_mode = "0700";
    // config.json no longer exists post-quarantine: no dangling chmod ghost
    in.config_exists = false;
    in.config_mode = "";

    const auto rows = lwf::cli::Diagnose(in);
    const auto* config = Find(rows, "config");
    REQUIRE(config != nullptr);
    CHECK_FALSE(config->ok);
    CHECK(config->detail.find("config.json.bad") != std::string::npos);
    CHECK(config->fix.find("mv '/data/config.json.bad' '/data/config.json'") !=
          std::string::npos);
    // The perms row must not recommend chmod on the vanished file.
    const auto* perms = Find(rows, "data dir permissions");
    REQUIRE(perms != nullptr);
    CHECK(perms->ok);
    CHECK(perms->fix.empty());
}

TEST_CASE("U3: status says the config was quarantined instead of looking healthy") {
    lwf::cli::StatusSnapshot s;
    s.version = "0.1.0";
    s.daemon_pid = 4242;
    s.session = "x11";
    s.caps.x11_hotkey = true;
    s.build_has_engine = true;
    s.model_name = "ggml-base.en.bin";
    s.model_state = "present, sha256 verified";
    s.config_path = "/home/u/.local/share/LocalWisperFlow/config.json";
    s.data_dir = "/home/u/.local/share/LocalWisperFlow";
    s.config_quarantined = true;

    const auto lines = lwf::cli::FormatStatus(s);
    bool saw_quarantine = false;
    for (const std::string& line : lines) {
        if (line.find("config:   ") == 0 &&
            line.find("quarantined to config.json.bad") != std::string::npos) {
            saw_quarantine = true;
        }
    }
    CHECK(saw_quarantine);
}

TEST_CASE("U3: doctor keeps telling the truth while the quarantined .bad lingers") {
    lwf::cli::DoctorInputs in;
    in.build_has_engine = false;
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;          // this run loaded defaults without complaint
    in.config_exists = false;     // no config.json ...
    in.config_bad_exists = true;  // ... but the .bad from the earlier quarantine
    in.data_dir_mode = "0700";

    const auto rows = lwf::cli::Diagnose(in);
    const auto* config = Find(rows, "config");
    REQUIRE(config != nullptr);
    // Not ok: the user's settings were silently discarded - the fix line
    // (which only prints on a failing row) names the rename-back.
    CHECK_FALSE(config->ok);
    CHECK(config->detail.find("quarantined to /data/config.json.bad") != std::string::npos);
    CHECK(config->fix.find("mv '/data/config.json.bad' '/data/config.json'") !=
          std::string::npos);
    CHECK(config->catalog_id == "E-14");
}

TEST_CASE("U3: status flags a lingering config.json.bad and points to next steps") {
    lwf::cli::StatusSnapshot s;
    s.version = "0.1.0";
    s.daemon_pid = 4242;
    s.session = "x11";
    s.caps.x11_hotkey = true;
    s.build_has_engine = true;
    s.model_name = "ggml-base.en.bin";
    s.model_state = "present, sha256 verified";
    s.config_path = "/home/u/.local/share/LocalWisperFlow/config.json";
    s.data_dir = "/home/u/.local/share/LocalWisperFlow";
    s.config_bad_lingers = true;

    const auto lines = lwf::cli::FormatStatus(s);
    bool saw_lingering = false;
    bool saw_next = false;
    for (const std::string& line : lines) {
        if (line.find("no config - the corrupt one was quarantined to "
                      "config.json.bad") != std::string::npos) {
            saw_lingering = true;
        }
        if (line.find("next:     local-wisper-flow setup") != std::string::npos) {
            saw_next = true;
        }
    }
    CHECK(saw_lingering);
    CHECK(saw_next);  // counts as a problem for the footer too
}

TEST_CASE("U4: cold-start status gets a next-step footer; healthy does not") {
    lwf::cli::StatusSnapshot cold;
    cold.version = "0.1.0";
    cold.daemon_pid = 0;
    cold.session = "headless";
    cold.build_has_engine = false;
    cold.model_name = "ggml-base.en.bin";
    cold.model_state = "missing (E-02)";
    cold.config_path = "/home/u/.local/share/LocalWisperFlow/config.json";
    cold.data_dir = "/home/u/.local/share/LocalWisperFlow";

    const auto cold_lines = lwf::cli::FormatStatus(cold);
    bool saw_next = false;
    for (const std::string& line : cold_lines) {
        if (line.find("next:     local-wisper-flow setup") != std::string::npos) {
            saw_next = true;
        }
    }
    CHECK(saw_next);

    lwf::cli::StatusSnapshot healthy = cold;
    healthy.daemon_pid = 4242;
    healthy.build_has_engine = true;
    healthy.model_state = "present, sha256 verified";
    for (const std::string& line : lwf::cli::FormatStatus(healthy)) {
        CHECK(line.find("next:") == std::string::npos);
    }
}

TEST_CASE("U7: status decodes the E-codes it prints, once per code") {
    lwf::cli::StatusSnapshot s;
    s.version = "0.1.0";
    s.daemon_pid = 0;
    s.session = "headless";
    s.build_has_engine = false;                              // -> E-01 line
    s.model_name = "ggml-base.en.bin";
    s.model_state = "missing (E-02)";                        // -> E-02 line
    s.config_path = "/home/u/.local/share/LocalWisperFlow/config.json";
    s.data_dir = "/home/u/.local/share/LocalWisperFlow";

    const auto lines = lwf::cli::FormatStatus(s);
    bool saw_engine_code = false;
    bool saw_engine_decode = false;
    bool saw_model_decode = false;
    for (const std::string& line : lines) {
        if (line.find("core build (no STT - E-01)") != std::string::npos) {
            saw_engine_code = true;
        }
        if (line.find("E-01: No speech engine in this build") != std::string::npos) {
            saw_engine_decode = true;
        }
        if (line.find("E-02: No speech model yet") != std::string::npos) {
            saw_model_decode = true;
        }
    }
    CHECK(saw_engine_code);
    CHECK(saw_engine_decode);
    CHECK(saw_model_decode);
    // One screen: the footer plus decodes stay a handful of lines.
    CHECK(lines.size() <= 16);
}

TEST_CASE("U6: failing advisory rows are [warn], required rows are [FAIL], state rows [info]") {
    lwf::cli::DoctorInputs in;
    in.session = lwf::linuxplatform::Session::Headless;
    in.build_has_engine = true;      // required model row fails below
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = false;         // [FAIL] speech model (required)
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.config_exists = true;
    in.data_dir_mode = "0700";
    in.config_mode = "0600";
    in.clipboard_tool = "";          // [warn] clipboard tool (advisory)
    in.daemon_pid = 0;               // [info] daemon
    in.term = "";                    // [warn] terminal (advisory)

    const auto rows = lwf::cli::Diagnose(in);
    const auto lines = lwf::cli::FormatChecks(rows);
    for (const std::string& line : lines) {
        // The contradiction U6 called out: no FAIL row may be optional.
        if (line.find("[FAIL]") != std::string::npos) {
            CHECK(line.find("(optional)") == std::string::npos);
        }
        if (line.find("[warn]") != std::string::npos) {
            CHECK(line.find("(optional)") != std::string::npos);
        }
    }
    bool saw_fail_model = false;
    bool saw_warn_clipboard = false;
    bool saw_warn_term = false;
    bool saw_info_daemon = false;
    bool saw_ok_green = false;
    bool daemon_names_start = false;
    for (const std::string& line : lines) {
        // Every rendered line starts with a space + label (" [warn] ...").
        if (line.find("[FAIL] speech model:") != std::string::npos) saw_fail_model = true;
        if (line.find("[warn] clipboard tool:") != std::string::npos) saw_warn_clipboard = true;
        if (line.find("[warn] terminal (TERM):") != std::string::npos) saw_warn_term = true;
        if (line.find("[info] daemon: not running") != std::string::npos) {
            saw_info_daemon = true;
            // The daemon row names the start command.
            daemon_names_start =
                line.find("local-wisper-flow --daemon") != std::string::npos;
        }
        if (line.find("[ok]   data dir permissions:") != std::string::npos)
            saw_ok_green = true;
    }
    CHECK(saw_fail_model);
    CHECK(saw_warn_clipboard);
    CHECK(saw_warn_term);
    CHECK(saw_info_daemon);  // a dead daemon is no longer a green [ok]
    CHECK(daemon_names_start);
    CHECK(saw_ok_green);
}

TEST_CASE("U7: doctor fix lines carry the decoded catalog message") {
    lwf::cli::DoctorInputs in;
    in.build_has_engine = true;
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = false;
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.config_exists = true;
    in.data_dir_mode = "0700";
    in.config_mode = "0600";
    in.term = "xterm-256color";

    const auto lines = lwf::cli::FormatChecks(lwf::cli::Diagnose(in));
    bool saw_decoded_fix = false;
    for (const std::string& line : lines) {
        if (line.find("fix: local-wisper-flow model install") != std::string::npos &&
            line.find("[E-02: No speech model yet") != std::string::npos) {
            saw_decoded_fix = true;
        }
    }
    CHECK(saw_decoded_fix);
}

TEST_CASE("U10: TERM row - unset, dumb and a real terminal") {
    lwf::cli::DoctorInputs in;
    in.build_has_engine = true;
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = true;
    in.model_expected_sha = std::string(64, 'a');
    in.model_actual_sha = std::string(64, 'a');
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.config_exists = true;
    in.data_dir_mode = "0700";
    in.config_mode = "0600";

    in.term = "";
    auto rows = lwf::cli::Diagnose(in);
    const auto* term = Find(rows, "terminal (TERM)");
    REQUIRE(term != nullptr);
    CHECK_FALSE(term->ok);
    CHECK_FALSE(term->required);
    CHECK(term->fix.find("real terminal") != std::string::npos);

    in.term = "dumb";
    rows = lwf::cli::Diagnose(in);
    term = Find(rows, "terminal (TERM)");
    REQUIRE(term != nullptr);
    CHECK_FALSE(term->ok);

    in.term = "xterm-256color";
    rows = lwf::cli::Diagnose(in);
    term = Find(rows, "terminal (TERM)");
    REQUIRE(term != nullptr);
    CHECK(term->ok);
    CHECK(term->detail.find("xterm-256color") != std::string::npos);
}

TEST_CASE("U10: autostart drift shows in the systemd and daemon rows") {
    lwf::cli::DoctorInputs in;
    in.build_has_engine = true;
    in.model_path = "/data/models/ggml-base.en.bin";
    in.model_exists = true;
    in.model_expected_sha = std::string(64, 'a');
    in.model_actual_sha = std::string(64, 'a');
    in.data_dir = "/data";
    in.config_path = "/data/config.json";
    in.config_ok = true;
    in.config_exists = true;
    in.data_dir_mode = "0700";
    in.config_mode = "0600";
    in.systemd_user = true;
    in.autostart_unit_exists = true;
    in.daemon_pid = 0;
    in.term = "xterm-256color";

    // Unit present but disabled: the drift the old row called fine.
    in.autostart_state = "disabled";
    auto rows = lwf::cli::Diagnose(in);
    const auto* systemd = Find(rows, "systemd user manager");
    REQUIRE(systemd != nullptr);
    CHECK(systemd->detail.find("not enabled") != std::string::npos);
    CHECK(systemd->detail.find("local-wisper-flow autostart enable") != std::string::npos);
    const auto* daemon = Find(rows, "daemon");
    REQUIRE(daemon != nullptr);
    CHECK(daemon->detail.find("not enabled") != std::string::npos);

    // Enabled but daemon dead: the row says it will start with the session.
    in.autostart_state = "enabled";
    rows = lwf::cli::Diagnose(in);
    daemon = Find(rows, "daemon");
    REQUIRE(daemon != nullptr);
    CHECK(daemon->detail.find("next graphical session") != std::string::npos);
}

TEST_CASE("W08-3: ParseReportArgs accepts --out FILE and --out=FILE, rejects the rest") {
    using lwf::cli::ParseReportArgs;
    const auto plain = ParseReportArgs({"--out", "/tmp/r.txt"});
    CHECK(plain.error.empty());
    CHECK(plain.out_path == "/tmp/r.txt");

    const auto equals = ParseReportArgs({"--out=/tmp/r2.txt"});
    CHECK(equals.error.empty());
    CHECK(equals.out_path == "/tmp/r2.txt");

    const auto both = ParseReportArgs({"--out", "/tmp/a.txt", "--out=/tmp/b.txt"});
    CHECK(both.error.empty());
    CHECK(both.out_path == "/tmp/b.txt");  // last one wins, as before

    const auto none = ParseReportArgs({});
    CHECK(none.error.empty());
    CHECK(none.out_path.empty());  // default: data dir report.txt

    CHECK_FALSE(ParseReportArgs({"--out"}).error.empty());            // trailing --out
    CHECK_FALSE(ParseReportArgs({"--out="}).error.empty());           // empty value
    CHECK_FALSE(ParseReportArgs({"garbage"}).error.empty());          // stray positional
    CHECK_FALSE(ParseReportArgs({"--out", "a", "b"}).error.empty());  // extra positional
    CHECK(ParseReportArgs({"garbage"}).error.find("usage:") != std::string::npos);
}

TEST_CASE("W08-4: ParseInstallArgs accepts --yes in any position around the name") {
    using lwf::cli::model::ParseInstallArgs;
    const auto name_first = ParseInstallArgs({"ggml-base.en.bin", "--yes"});
    CHECK(name_first.error.empty());
    CHECK(name_first.name == "ggml-base.en.bin");
    CHECK(name_first.assume_yes);

    const auto flag_first = ParseInstallArgs({"--yes", "ggml-base.en.bin"});
    CHECK(flag_first.error.empty());
    CHECK(flag_first.name == "ggml-base.en.bin");
    CHECK(flag_first.assume_yes);

    const auto no_flag = ParseInstallArgs({"ggml-base.en.bin"});
    CHECK(no_flag.error.empty());
    CHECK_FALSE(no_flag.assume_yes);
}

TEST_CASE("W08-4: ParseInstallArgs refuses flag-only, unknown flags, extra names") {
    using lwf::cli::model::ParseInstallArgs;
    const auto flag_only = ParseInstallArgs({"--yes"});
    CHECK_FALSE(flag_only.error.empty());
    CHECK(flag_only.name.empty());

    const auto unknown_flag = ParseInstallArgs({"--yep", "model.bin"});
    CHECK_FALSE(unknown_flag.error.empty());

    const auto two_names = ParseInstallArgs({"a.bin", "b.bin"});
    CHECK_FALSE(two_names.error.empty());

    const auto nothing = ParseInstallArgs({});
    CHECK_FALSE(nothing.error.empty());
    CHECK(nothing.error.find("usage:") != std::string::npos);
}

TEST_CASE("U7: catalog DecodeLine carries id, message and next step") {
    const std::string decoded = lwf::catalog::DecodeLine("E-02");
    CHECK(decoded.find("E-02: ") == 0);
    CHECK(decoded.find("No speech model yet") != std::string::npos);
    CHECK(decoded.find("Next: local-wisper-flow setup or model install") != std::string::npos);
    CHECK(lwf::catalog::DecodeLine("E-99").empty());
    CHECK(lwf::catalog::DecodeLine("").empty());
}

TEST_CASE("U5: enable reports success when only the --now start failed") {
    // A temp XDG_CONFIG_HOME so UnitDir() points at the sandbox and the
    // user-unit path runs (the packaged /usr/lib/systemd/user unit is not
    // installed in the test environment, same assumption as the pinned
    // enable test in test_cli_autostart.cpp).
    const std::string home = (std::filesystem::temp_directory_path() /
                             ("lwf_fa_u5a_" + std::to_string(::getpid())))
                                .string();
    std::filesystem::create_directories(home + "/bin");
    // The fake: `enable` fails (the way `enable --now` does when the user
    // manager is offline), `is-enabled` succeeds - the enable half worked.
    WriteFakeSystemctl(home, /*enable_exit=*/1);
    {
        EnvScope env(home + "/.config", home + "/bin");
        const lwf::cli::autostart::Result result =
            lwf::cli::autostart::Enable("/usr/bin/local-wisper-flow");

        REQUIRE(result.kind == lwf::cli::autostart::Kind::Ok);
        CHECK(result.detail.find("autostart enabled") == 0);
        CHECK(result.detail.find("could not start now") != std::string::npos);
        CHECK(result.detail.find("next graphical session") != std::string::npos);
    }
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
}

TEST_CASE("U5: enable fails honestly when enabling itself failed") {
    const std::string home = (std::filesystem::temp_directory_path() /
                             ("lwf_fa_u5b_" + std::to_string(::getpid())))
                                .string();
    std::filesystem::create_directories(home + "/bin");
    // Everything fails, including is-enabled: the enable truly failed.
    {
        std::ofstream out(home + "/bin/systemctl", std::ios::trunc);
        out << "#!/bin/sh\nexit 1\n";
        out.close();
        ::chmod((home + "/bin/systemctl").c_str(), 0755);
    }
    {
        EnvScope env(home + "/.config", home + "/bin");
        const lwf::cli::autostart::Result result =
            lwf::cli::autostart::Enable("/usr/bin/local-wisper-flow");

        CHECK(result.kind == lwf::cli::autostart::Kind::Error);
        CHECK(result.detail.find("enabling failed") != std::string::npos);
        CHECK(result.detail.find("systemctl --user enable --now") != std::string::npos);
    }
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
}

TEST_CASE("U10: ProbeEnabled tri-state from systemctl is-enabled") {
    const std::string home = (std::filesystem::temp_directory_path() /
                             ("lwf_fa_probe_" + std::to_string(::getpid())))
                                .string();
    std::filesystem::create_directories(home + "/bin");
    EnvScope env(home + "/.config", home + "/bin");
    // A unit file exists -> ProbeEnabled actually probes.
    std::filesystem::create_directories(lwf::cli::autostart::UnitDir());
    { std::ofstream(lwf::cli::autostart::UnitPath()) << "[Unit]\n"; }

    {
        // is-enabled answers 0 -> Enabled.
        std::ofstream out(home + "/bin/systemctl", std::ios::trunc);
        out << "#!/bin/sh\nif [ \"$2\" = \"is-enabled\" ]; then exit 0; fi\nexit 1\n";
        out.close();
        ::chmod((home + "/bin/systemctl").c_str(), 0755);
        CHECK(lwf::cli::autostart::ProbeEnabled() == lwf::cli::autostart::EnabledState::Enabled);

        // is-enabled answers 1 -> Disabled.
        std::ofstream out2(home + "/bin/systemctl", std::ios::trunc);
        out2 << "#!/bin/sh\nexit 1\n";
        out2.close();
        ::chmod((home + "/bin/systemctl").c_str(), 0755);
        CHECK(lwf::cli::autostart::ProbeEnabled() ==
              lwf::cli::autostart::EnabledState::Disabled);

        // No systemctl at all -> Unknown.
        lwf_test::SetEnv("PATH", (home + "/bin-missing").c_str());
        CHECK(lwf::cli::autostart::ProbeEnabled() ==
              lwf::cli::autostart::EnabledState::Unknown);
    }
    // No unit file anywhere -> Unknown (the caller reports "not configured").
    std::error_code ec;
    std::filesystem::remove(lwf::cli::autostart::UnitPath(), ec);
    CHECK(lwf::cli::autostart::ProbeEnabled() == lwf::cli::autostart::EnabledState::Unknown);

    std::filesystem::remove_all(home, ec);
}
