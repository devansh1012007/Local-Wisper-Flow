#include "cli/ModelCommand.h"

#include "core/Sha256.h"
#include "os/DataDir.h"

#include <filesystem>

namespace lwf::cli::model {
namespace {

std::string HumanSize(std::uint64_t bytes) {
    char buffer[32];
    if (bytes >= 1024ull * 1024 * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%.1f GiB",
                      static_cast<double>(bytes) / (1024.0 * 1024 * 1024));
    } else if (bytes >= 1024ull * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%.1f MiB",
                      static_cast<double>(bytes) / (1024.0 * 1024));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu KiB",
                      static_cast<unsigned long long>(bytes / 1024));
    }
    return buffer;
}

}  // namespace

std::string ModelsDir() {
    return GetDataDir() + "/models";
}

std::vector<Row> CatalogState(const Onboarding::ModelCatalog& catalog,
                              const std::string& models_dir) {
    std::vector<Row> rows;
    const auto add_section = [&](const std::vector<Onboarding::ModelDownload>& entries,
                                 const char* kind) {
        for (const Onboarding::ModelDownload& entry : entries) {
            Row row;
            row.name = entry.name;
            row.size_bytes = entry.size_bytes;
            row.url = entry.url;
            row.sha256 = entry.sha256;
            row.language = kind;  // display fields land with the TUI catalog (P2-9)
            const std::string path = models_dir + "/" + entry.name;
            if (std::filesystem::is_regular_file(path)) {
                row.installed = true;
                if (entry.sha256.empty()) {
                    row.installed_state = "installed (unverified)";
                } else {
                    bool ok = false;
                    const std::string digest = lwf_sha256::HexDigestOfFile(path, ok);
                    row.installed_state =
                        (ok && digest == entry.sha256) ? "installed, verified"
                                                       : "installed (sha mismatch)";
                }
            }
            rows.push_back(std::move(row));
        }
    };
    add_section(catalog.whisper, "whisper");
    add_section(catalog.llm, "llm");
    return rows;
}

std::vector<std::string> FormatList(const std::vector<Row>& rows) {
    std::vector<std::string> lines;
    for (const Row& row : rows) {
        std::string state = row.installed_state;
        if (state.empty()) {
            state = row.sha256.empty() ? "not installed (unpinned - install refuses)"
                                       : "not installed";
        }
        std::string line =
            row.name + " (" + HumanSize(row.size_bytes) + ", " + row.language + ") - " + state;
        lines.push_back(line);
    }
    if (lines.empty()) {
        lines.push_back("(no models in the catalog - see models.json)");
    }
    return lines;
}

std::string PointConfigAtModel(ConfigManager& config, const Row& row) {
    // CatalogState stamps the row's catalog section into its language
    // field; that section picks the config key.
    if (row.language == "llm") {
        config.SetLlmModelPath("models/" + row.name);
        return "llm_model_path";
    }
    config.SetWhisperModelPath("models/" + row.name);
    return "whisper_model_path";
}

std::string HostOfUrl(const std::string& url) {
    const std::string scheme = "https://";
    if (url.rfind(scheme, 0) != 0) {
        // Not an https URL: show it verbatim rather than guessing a host.
        return url;
    }
    const std::size_t slash = url.find('/', scheme.size());
    return url.substr(scheme.size(),
                      slash == std::string::npos ? std::string::npos : slash - scheme.size());
}

std::string HostFor(const std::string& catalog_path, const std::string& name) {
    // Catalog read only (R15-5): this never touches the models dir, so it
    // cannot re-hash installed models the way a CatalogState round-trip did.
    const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(catalog_path);
    for (const Onboarding::ModelDownload& entry : catalog.whisper) {
        if (entry.name == name) {
            return HostOfUrl(entry.url);
        }
    }
    for (const Onboarding::ModelDownload& entry : catalog.llm) {
        if (entry.name == name) {
            return HostOfUrl(entry.url);
        }
    }
    return "";
}

}  // namespace lwf::cli::model
