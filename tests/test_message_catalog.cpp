// Message catalog tests (P2-10): pin the stable E-01..E-15 set, the ErrorCode
// mapping's totality for the delivery/setup codes, and the notification
// format. Doctor and report print these IDs; a drifted row must fail here
// first, not in a user's terminal.

#include "core/ErrorCode.h"
#include "core/MessageCatalog.h"

#include <doctest/doctest.h>

#include <string>

TEST_CASE("catalog exposes exactly the spec 3.4 rows in ID order") {
    REQUIRE(lwf::catalog::Count() == 15);
    const lwf::catalog::Entry* entries = lwf::catalog::All();
    for (std::size_t i = 0; i < lwf::catalog::Count(); ++i) {
        const std::string expected_id =
            "E-" + std::string(i + 1 < 10 ? "0" : "") + std::to_string(i + 1);
        CHECK(entries[i].id == expected_id);
        CHECK(std::string(entries[i].condition).size() > 0);
        CHECK(std::string(entries[i].message).size() > 0);
        CHECK(std::string(entries[i].next_step).size() > 0);
    }
}

TEST_CASE("catalog lookup by id") {
    CHECK(lwf::catalog::Find("E-01").has_value());
    CHECK(lwf::catalog::Find("E-01")->message ==
          std::string("No speech engine in this build. Install the full package or rebuild "
                      "with LWF_BUILD_FULL=ON."));
    CHECK_FALSE(lwf::catalog::Find("E-00").has_value());
    CHECK_FALSE(lwf::catalog::Find("E-16").has_value());
    CHECK_FALSE(lwf::catalog::Find("").has_value());
    CHECK_FALSE(lwf::catalog::Find("e-01").has_value());  // stable IDs are case-sensitive
}

TEST_CASE("engine error codes map to catalog rows") {
    using EC = ErrorCode;
    struct Row {
        EC code;
        const char* id;
    };
    const Row rows[] = {
        {EC::EngineUnavailable, "E-01"}, {EC::ModelMissing, "E-02"},
        {EC::ChecksumMismatch, "E-03"}, {EC::HookInstallFailed, "E-04"},
        {EC::InjectFailed, "E-07"},     {EC::InjectBlockedElevated, "E-08"},
        {EC::ClipboardBusy, "E-09"},    {EC::MicUnavailable, "E-10"},
        {EC::MicLost, "E-10"},          {EC::ConfigCorrupt, "E-14"},
    };
    for (const Row& row : rows) {
        const auto entry = lwf::catalog::For(row.code);
        REQUIRE(entry.has_value());
        CHECK(entry->id == std::string(row.id));
    }
}

TEST_CASE("operational codes without a setup row return nullopt, not a guess") {
    CHECK_FALSE(lwf::catalog::For(ErrorCode::SttFailed).has_value());
    CHECK_FALSE(lwf::catalog::For(ErrorCode::LlmFailed).has_value());
    CHECK_FALSE(lwf::catalog::For(ErrorCode::LlmTimeout).has_value());
    CHECK_FALSE(lwf::catalog::For(ErrorCode::DownloadFailed).has_value());
    CHECK_FALSE(lwf::catalog::For(ErrorCode::ModelLoadFailed).has_value());
    CHECK_FALSE(lwf::catalog::For(ErrorCode::Unknown).has_value());
}

TEST_CASE("notification format carries the next step for catalogued codes") {
    const std::string body = lwf::catalog::FormatForNotification(ErrorCode::EngineUnavailable);
    CHECK(body.find("No speech engine in this build") != std::string::npos);
    CHECK(body.find("Next: doctor shows the build flag") != std::string::npos);
}

TEST_CASE("notification format falls back to the plain user message") {
    const std::string body = lwf::catalog::FormatForNotification(ErrorCode::SttFailed);
    CHECK(body == std::string("Transcription failed"));
}
