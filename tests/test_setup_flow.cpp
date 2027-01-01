// Setup flow tests (P2-1, FR-02): the skippable-choice parsing contract and
// the hotkey/model menu mapping - Enter keeps the current value (resumable
// re-runs), invalid input asks again, sizes come from the catalog rows.

#include "cli/SetupFlow.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

TEST_CASE("parse choice: empty uses the default, bounds are enforced") {
    CHECK(lwf::cli::setup::ParseChoice("", 1, 3).value() == 1);
    CHECK(lwf::cli::setup::ParseChoice("", 2, 3).value() == 2);
    CHECK(lwf::cli::setup::ParseChoice("1", 1, 3).value() == 1);
    CHECK(lwf::cli::setup::ParseChoice("3", 1, 3).value() == 3);
    CHECK_FALSE(lwf::cli::setup::ParseChoice("4", 1, 3).has_value());
    CHECK_FALSE(lwf::cli::setup::ParseChoice("0", 1, 3).has_value());
    CHECK_FALSE(lwf::cli::setup::ParseChoice("x", 1, 3).has_value());
    CHECK_FALSE(lwf::cli::setup::ParseChoice("-1", 1, 3).has_value());
}

TEST_CASE("hotkey options map to X11 keysyms matching LinuxKeysym names") {
    // XK_Alt_R / XK_Caps_Lock; the display names come from the keysym tables
    // the daemon matches on.
    CHECK(lwf::cli::setup::HotkeyKeysymFor(1) == 0xffea);
    CHECK(lwf::cli::setup::HotkeyKeysymFor(2) == 0xffe5);
    CHECK(lwf::cli::setup::HotkeyKeysymFor(3) == 0);
    CHECK(lwf::cli::setup::HotkeyKeysymFor(99) == 0);
}

TEST_CASE("hotkey choice 3 without a current key is the default, never keysym 0 (R14-6)") {
    // "Keep the current key" is only meaningful with a current key; with none
    // it must fall back to the default option instead of writing 0.
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, 0) == 1);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, -1) == 1);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, 0xffea) == 3);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(1, 0) == 1);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(2, 0xffea) == 2);
    // The effective choice can never map an offered answer to keysym 0.
    CHECK(lwf::cli::setup::HotkeyKeysymFor(lwf::cli::setup::EffectiveHotkeyChoice(3, 0)) != 0);
    // "Keep the current key" with a real current key resolves in the CALLER
    // (Mains.cpp breaks without touching hotkey_keysym), so the pure chain
    // only has to keep the selection at 3 here.
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(3, 0xffe5) == 3);
    CHECK(lwf::cli::setup::EffectiveHotkeyChoice(2, 0) != 3);
}

namespace {

std::vector<lwf::cli::model::Row> TwoRows() {
    std::vector<lwf::cli::model::Row> rows;
    lwf::cli::model::Row a;
    a.name = "ggml-base.en.bin";
    a.size_bytes = 147964211ull;  // 141 MiB
    a.sha256 = "pin";
    rows.push_back(a);
    lwf::cli::model::Row b;
    b.name = "ggml-small.bin";
    b.size_bytes = 487601967ull;  // 465 MiB
    b.sha256 = "pin2";
    b.installed = true;
    rows.push_back(b);
    return rows;
}

}  // namespace

TEST_CASE("model menu lists catalog names with catalog sizes and a skip option") {
    const auto lines = lwf::cli::setup::ModelMenu(TwoRows());
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].find("1) ggml-base.en.bin (141 MiB)") == 0);
    CHECK(lines[1].find("2) ggml-small.bin (465 MiB)") == 0);
    CHECK(lines[1].find("(already installed)") != std::string::npos);
    CHECK(lines[2].find("3) Skip for now") != std::string::npos);
    // sizes come from the catalog rows, never hard-coded (FR-02 rule)
    CHECK(lines[0].find("147964211") == std::string::npos);
}

TEST_CASE("model choice: default 1, explicit skip, invalid asks again") {
    const auto rows = TwoRows();
    CHECK(lwf::cli::setup::ModelChoiceIndex("", rows) == 0);
    CHECK(lwf::cli::setup::ModelChoiceIndex("2", rows) == 1);
    CHECK(lwf::cli::setup::ModelChoiceIndex("3", rows) == -1);
    CHECK(lwf::cli::setup::ModelChoiceIndex("4", rows) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("banana", rows) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("0", rows) == -2);
}

TEST_CASE("model choice over an empty catalog is invalid - never a silent default (R14-3)") {
    // This is the old setup-spin condition: an empty answer defaults to
    // option 1, which is out of range when the catalog is empty, so the
    // choice loop would re-ask forever on a closed stdin. SetupMain now
    // short-circuits an empty catalog before prompting; this pins why.
    const std::vector<lwf::cli::model::Row> empty;
    CHECK(lwf::cli::setup::ModelChoiceIndex("", empty) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("1", empty) == -2);
    CHECK(lwf::cli::setup::ModelChoiceIndex("9", empty) == -1);
}

TEST_CASE("light-build mic test note is the canonical E-01 catalog one-liner") {
    // The setup's light-build branch of the microphone test step must show
    // the canonical E-01 message (spec 3.4), not an ad-hoc variant.
    CHECK(lwf::cli::setup::MicTestUnavailableNote() ==
          "No speech engine in this build. Install the full package or rebuild with LWF_BUILD_FULL=ON. Next: doctor shows the build flag");
}

TEST_CASE("#30: mic_device missing lines name the configured device and the alternatives") {
    // Setup step 4 refuses to test the session default when the configured
    // mic_device matches no enumerated capture device - the FAIL output must
    // name the configured device and what IS available instead.
    const auto lines =
        lwf::cli::setup::MicDeviceMissingLines("Blue Yeti", {"Built-in Mic", "Webcam Mic"});
    REQUIRE(lines.size() == 5);
    CHECK(lines[0].find("FAIL") != std::string::npos);
    CHECK(lines[0].find("Blue Yeti") != std::string::npos);
    CHECK(lines[0].find("E-10") != std::string::npos);
    CHECK(lines[1].find("available") != std::string::npos);
    CHECK(lines[2] == "  Built-in Mic");
    CHECK(lines[3] == "  Webcam Mic");
    CHECK(lines[4].find("session default") != std::string::npos);

    // No enumerable devices at all: still a FAIL, without a bogus empty list.
    const auto none = lwf::cli::setup::MicDeviceMissingLines("Blue Yeti", {});
    REQUIRE(none.size() == 3);
    CHECK(none[0].find("Blue Yeti") != std::string::npos);
    CHECK(none[1].find("no capture devices") != std::string::npos);
    CHECK(none[2].find("session default") != std::string::npos);
}

TEST_CASE("#85: hotkey menu offers press-to-capture when available and headless fallback otherwise") {
    const auto avail = lwf::cli::setup::HotkeyMenuLines(0, "", true);
    REQUIRE(avail.size() == 4);
    CHECK(avail[0].find("1) Right Alt") == 0);
    CHECK(avail[1].find("2) Caps Lock") == 0);
    CHECK(avail[2].find("3) Press to capture") == 0);
    CHECK(avail[2].find("unavailable") == std::string::npos);
    CHECK(avail[3].find("4) Type a hotkey chord") == 0);

    const auto with_current_headless = lwf::cli::setup::HotkeyMenuLines(0, "Ctrl+Win", false);
    REQUIRE(with_current_headless.size() == 5);
    CHECK(with_current_headless[2].find("3) Keep the current key") == 0);
    CHECK(with_current_headless[3].find("4) Press to capture") == 0);
    CHECK(with_current_headless[3].find("unavailable headless") != std::string::npos);
    CHECK(with_current_headless[4].find("5) Type a hotkey chord") == 0);
}

TEST_CASE("#85: resolve typed chord trims, canonicalizes, and rejects invalid input") {
    const auto ok =
        lwf::cli::setup::ResolveTypedChord("  Shift+Ctrl+F9 \n", BindingRole::PushToTalk);
    CHECK(ok.first);
    CHECK(ok.second == "Ctrl+F9+Shift");

    const auto empty = lwf::cli::setup::ResolveTypedChord("   ", BindingRole::PushToTalk);
    CHECK_FALSE(empty.first);

    const auto bad =
        lwf::cli::setup::ResolveTypedChord("TotallyInvalid", BindingRole::PushToTalk);
    CHECK_FALSE(bad.first);
}

TEST_CASE("#85: format capture summary reports clean check or conflict warnings") {
    const auto clean = lwf::cli::setup::FormatCaptureSummary("Ctrl+F9+Shift", {});
    REQUIRE(clean.size() == 2);
    CHECK(clean[0] == "captured chord: Ctrl+F9+Shift");
    CHECK(clean[1].find("OK") != std::string::npos);

    std::vector<lwf::linuxhotkey::ConflictWarning> warnings;
    warnings.push_back(
        {lwf::linuxhotkey::ConflictKind::AltGr, "uses RightAlt (AltGr)"});
    const auto warned = lwf::cli::setup::FormatCaptureSummary("RightAlt", warnings);
    REQUIRE(warned.size() == 2);
    CHECK(warned[0] == "captured chord: RightAlt");
    CHECK(warned[1].find("WARNING: uses RightAlt (AltGr)") == 0);
}

TEST_CASE("setup stt provider menu lists local, cloud providers, and keep-current option") {
    const auto lines = lwf::cli::setup::SttProviderMenuLines("gnani");
    REQUIRE(lines.size() == 6);
    CHECK(lines[5].find("secrets.env") != std::string::npos);
    CHECK(lines[0].find("1) local") == 0);
    CHECK(lines[1].find("2) gnani") == 0);
    CHECK(lines[2].find("3) elevenlabs") == 0);
    CHECK(lines[3].find("4) muse") == 0);
    CHECK(lines[4].find("5) Keep current (gnani)") == 0);
}

TEST_CASE("setup stt provider choice parses valid options, default keep, and rejects bad input") {
    CHECK(lwf::cli::setup::ParseSttProviderChoice("", "local").value() == "");
    CHECK(lwf::cli::setup::ParseSttProviderChoice("1", "gnani").value() == "local");
    CHECK(lwf::cli::setup::ParseSttProviderChoice("2", "local").value() == "gnani");
    CHECK(lwf::cli::setup::ParseSttProviderChoice("3", "local").value() == "elevenlabs");
    CHECK(lwf::cli::setup::ParseSttProviderChoice("4", "local").value() == "muse");
    CHECK(lwf::cli::setup::ParseSttProviderChoice("5", "local").value() == "");
    CHECK_FALSE(lwf::cli::setup::ParseSttProviderChoice("6", "local").has_value());
    CHECK_FALSE(lwf::cli::setup::ParseSttProviderChoice("abc", "local").has_value());
}

TEST_CASE("setup cloud consent host resolves contract hosts and is empty for local") {
    CHECK_FALSE(lwf::cli::setup::CloudConsentHostFor("gnani").empty());
    CHECK_FALSE(lwf::cli::setup::CloudConsentHostFor("elevenlabs").empty());
    CHECK_FALSE(lwf::cli::setup::CloudConsentHostFor("muse").empty());
    CHECK(lwf::cli::setup::CloudConsentHostFor("local").empty());
    CHECK(lwf::cli::setup::CloudConsentHostFor("unknown").empty());
}
