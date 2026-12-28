// Model command tests (P2-2, FR-03): the catalog-state merge (installed /
// verified / mismatch / unpinned) and the list rendering. The download path
// is integration-level (strace evidence per FR-03) - here the contract is
// that every install decision derives from the catalog pin.

#include "cli/ModelCommand.h"
#include "core/ConfigManager.h"
#include "core/Onboarding.h"
#include "core/Sha256.h"
#include "test_env.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace {

struct TempModels {
    std::string dir;
    // W09-3: the counter alone is process-local, so two concurrent lwf_tests
    // runs shared /tmp/lwf_models_1... - pid-scope like test_cli_autostart's
    // TempHome so concurrent runs stay isolated.
    TempModels() : dir((std::filesystem::temp_directory_path() /
                        ("lwf_models_" + lwf_test::PidToken() + "_" +
                         std::to_string(++counter)))
                           .string()) {
        std::filesystem::create_directories(dir);
    }
    ~TempModels() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    std::string Write(const std::string& name, const std::string& content) {
        const std::string path = dir + "/" + name;
        std::ofstream(path, std::ios::trunc) << content;
        return path;
    }
    static int counter;
};
int TempModels::counter = 0;

Onboarding::ModelCatalog OneModel(const std::string& sha) {
    Onboarding::ModelCatalog catalog;
    Onboarding::ModelDownload entry;
    entry.name = "ggml-base.en.bin";
    entry.url = "https://huggingface.co/ggerganov/whisper.cpp/resolve/PIN/ggml-base.en.bin";
    entry.sha256 = sha;
    entry.size_bytes = 147964211ull;
    catalog.whisper.push_back(entry);
    return catalog;
}

}  // namespace

TEST_CASE("catalog state: not installed vs installed-verified vs mismatch") {
    TempModels tmp;
    const auto catalog = OneModel("a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002");

    auto rows = lwf::cli::model::CatalogState(catalog, tmp.dir);
    REQUIRE(rows.size() == 1);
    CHECK_FALSE(rows[0].installed);
    CHECK(rows[0].installed_state.empty());
    CHECK(rows[0].url.find("https://") == 0);
    CHECK(rows[0].size_bytes == 147964211ull);

    // A file whose content matches the pin -> "installed, verified".
    // (The real base.en pin is not the hash of "x"; plant the right hash by
    // computing it from the body we write.)
    const std::string body = "model-bytes";
    std::ofstream(tmp.dir + "/ggml-base.en.bin", std::ios::trunc) << body;
    bool ok = false;
    const std::string digest = lwf_sha256::HexDigestOfFile(tmp.dir + "/ggml-base.en.bin", ok);
    REQUIRE(ok);
    rows = lwf::cli::model::CatalogState(OneModel(digest), tmp.dir);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].installed);
    CHECK(rows[0].installed_state == "installed, verified");

    rows = lwf::cli::model::CatalogState(
        OneModel("0000000000000000000000000000000000000000000000000000000000000000"), tmp.dir);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].installed);
    CHECK(rows[0].installed_state == "installed (sha mismatch)");
}

TEST_CASE("catalog state: unpinned entry reports unverified, never verified") {
    TempModels tmp;
    std::ofstream(tmp.dir + "/ggml-base.en.bin", std::ios::trunc) << "bytes";
    const auto rows = lwf::cli::model::CatalogState(OneModel(""), tmp.dir);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].installed);
    CHECK(rows[0].installed_state == "installed (unverified)");
    CHECK(rows[0].sha256.empty());
}

TEST_CASE("format list marks unpinned entries as install-refusing") {
    TempModels tmp;
    auto catalog = OneModel("a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002");
    Onboarding::ModelDownload unpinned;
    unpinned.name = "mystery.bin";
    unpinned.url = "https://example.com/mystery.bin";
    unpinned.sha256 = "";
    catalog.whisper.push_back(unpinned);

    const auto rows = lwf::cli::model::CatalogState(catalog, tmp.dir);
    const auto lines = lwf::cli::model::FormatList(rows);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].find("ggml-base.en.bin") != std::string::npos);
    CHECK(lines[0].find("not installed") != std::string::npos);
    CHECK(lines[1].find("mystery.bin") != std::string::npos);
    CHECK(lines[1].find("unpinned - install refuses") != std::string::npos);
}

TEST_CASE("format list handles an empty catalog honestly") {
    Onboarding::ModelCatalog empty;
    const auto lines = lwf::cli::model::FormatList(
        lwf::cli::model::CatalogState(empty, "/nonexistent-dir"));
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].find("no models in the catalog") != std::string::npos);
}

TEST_CASE("host for a model names the download host for the consent prompt") {
    // The shipped repo models.json pins huggingface.co URLs, so the consent
    // prompt must name exactly that host.
    const std::string catalog = std::string(LWF_SOURCE_DIR) + "/models.json";
    CHECK(lwf::cli::model::HostFor(catalog, "ggml-base.en.bin") == "huggingface.co");
    CHECK(lwf::cli::model::HostFor(catalog, "ggml-small.bin") == "huggingface.co");
    CHECK(lwf::cli::model::HostFor(catalog, "definitely-not-a-model.bin").empty());
}

TEST_CASE("host extraction is a pure URL operation (R15-5)") {
    // The consent prompt derives the host from the row URL it already
    // holds - no catalog re-read, no re-hash of installed models.
    CHECK(lwf::cli::model::HostOfUrl(
              "https://huggingface.co/ggerganov/whisper.cpp/resolve/PIN/ggml-base.en.bin") ==
          "huggingface.co");
    CHECK(lwf::cli::model::HostOfUrl("https://example.com/model.bin") == "example.com");
    CHECK(lwf::cli::model::HostOfUrl("https://no-path.example") == "no-path.example");
    // Not an https URL: shown verbatim, never guessed at.
    CHECK(lwf::cli::model::HostOfUrl("http://insecure.example/x") == "http://insecure.example/x");
    CHECK(lwf::cli::model::HostOfUrl("").empty());
}

TEST_CASE("install config step points the row's section key at the installed model") {
    // Bug fix (install config routing): an install of an "llm" row must set
    // llm_model_path, and an install of a "whisper" row must set
    // whisper_model_path - never both into whisper_model_path.
    TempModels tmp;
    Onboarding::ModelCatalog catalog;
    Onboarding::ModelDownload whisper;
    whisper.name = "ggml-base.en.bin";
    whisper.url =
        "https://huggingface.co/ggerganov/whisper.cpp/resolve/PIN/ggml-base.en.bin";
    whisper.sha256 =
        "a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002";
    whisper.size_bytes = 147964211ull;
    catalog.whisper.push_back(whisper);
    Onboarding::ModelDownload llm;
    llm.name = "qwen2.5-1.5b-instruct-q4_k_m.gguf";
    llm.url =
        "https://huggingface.co/Qwen/Qwen2.5-1.5B-Instruct-GGUF/resolve/PIN/"
        "qwen2.5-1.5b-instruct-q4_k_m.gguf";
    llm.sha256 =
        "6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e";
    llm.size_bytes = 1117320736ull;
    catalog.llm.push_back(llm);

    const auto rows = lwf::cli::model::CatalogState(catalog, tmp.dir);
    const lwf::cli::model::Row* llm_row = nullptr;
    const lwf::cli::model::Row* whisper_row = nullptr;
    for (const auto& row : rows) {
        if (row.name == "qwen2.5-1.5b-instruct-q4_k_m.gguf") {
            llm_row = &row;
        }
        if (row.name == "ggml-base.en.bin") {
            whisper_row = &row;
        }
    }
    REQUIRE(llm_row != nullptr);
    REQUIRE(whisper_row != nullptr);

    const std::string cfg = lwf_test::TempPath("modelcmd_point_config.json");
    ConfigManager config(cfg);
    // A fresh config carries schema defaults (whisper_model_path defaults to
    // "ggml-base.en.bin"); reset both keys so the row-routing assertions
    // start from an empty slate.
    config.SetWhisperModelPath("");
    config.SetLlmModelPath("");

    // llm row -> llm_model_path only.
    const std::string key = lwf::cli::model::PointConfigAtModel(config, *llm_row);
    CHECK(key == "llm_model_path");
    CHECK(config.LlmModelPath() == "models/qwen2.5-1.5b-instruct-q4_k_m.gguf");
    CHECK(config.WhisperModelPath().empty());

    // whisper row -> whisper_model_path only, the llm path stays.
    const std::string key2 = lwf::cli::model::PointConfigAtModel(config, *whisper_row);
    CHECK(key2 == "whisper_model_path");
    CHECK(config.WhisperModelPath() == "models/ggml-base.en.bin");
    CHECK(config.LlmModelPath() == "models/qwen2.5-1.5b-instruct-q4_k_m.gguf");
}

// Issue #80 (2026-12-28): `model remove ../config.json` deletes a file
// outside the models directory. RemoveMain (Mains.cpp, app-only by the
// D-4 convention - input gathering + printing) now refuses any NAME that
// fails this classifier BEFORE building the path, so the classifier IS
// the security boundary: pin it here. The guard line itself is one
// visible `if (!IsBareModelFilename(name))` in RemoveMain.
TEST_CASE("bare-model-filename guard: pure classification") {
    // Bare filenames the catalog and `model list` print.
    CHECK(lwf::cli::model::IsBareModelFilename("ggml-base.en.bin"));
    CHECK(lwf::cli::model::IsBareModelFilename("qwen2.5-1.5b-instruct-q4_k_m.gguf"));
    // Dots inside a name are fine - only "." / ".." themselves are the
    // path-traversal forms (no separator means no ".." component besides
    // the whole string).
    CHECK(lwf::cli::model::IsBareModelFilename("model..bin"));
    CHECK(lwf::cli::model::IsBareModelFilename(".hidden-model"));
    // Traversal / separators / empty.
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("../config.json"));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename(".."));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("."));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename(""));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("/etc/passwd"));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("sub/model.bin"));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("sub\\model.bin"));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("./model.bin"));
}

TEST_CASE("model remove refuses traversal names: the classifier view") {
    // The exact shapes the issue names plus the realistic command-line
    // variants - refused by the same classifier RemoveMain gates on.
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("../config.json"));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("models/../config.json"));
    CHECK_FALSE(lwf::cli::model::IsBareModelFilename("..\\config.json"));
    // And the bare names the legitimate flow needs keep passing.
    CHECK(lwf::cli::model::IsBareModelFilename("config.json"));
    CHECK(lwf::cli::model::IsBareModelFilename("ggml-base.en.bin"));
}
