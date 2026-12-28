#pragma once

// `local-wisper-flow model install|list|remove` (P2-2, FR-03). The catalog
// (models.json next to the binary) is the single source for URLs, pins and
// sizes - nothing is invented here. Downloads run ONLY in this command (and
// setup), name the host first, and verify the sha256 pin before the file is
// accepted; unpinned entries are refused, not warned about.

#include "core/ConfigManager.h"
#include "core/Onboarding.h"

#include <cstdint>
#include <string>
#include <vector>

namespace lwf::cli::model {

struct Row {
    std::string name;
    std::string display_name;
    // "whisper" or "llm" (the catalog section the row came from);
    // CatalogState stamps it, and it selects the config key an
    // install points at.
    std::string language;
    std::string license;
    std::uint64_t size_bytes = 0;
    std::string url;
    std::string sha256;     // "" = unpinned -> install refuses
    bool installed = false;
    std::string installed_state;  // "installed, verified" / "installed (unverified)" / ""
};

// Merges the parsed catalog with on-disk state under models_dir (pure;
    // tests pin installed/unverified logic).
std::vector<Row> CatalogState(const Onboarding::ModelCatalog& catalog,
                              const std::string& models_dir);

// <data dir>/models
std::string ModelsDir();

// Points the config store at the row's installed model: "models/" +
// row.name under the key the row's section selects - an "llm" row sets
// llm_model_path; a "whisper" row sets whisper_model_path. Returns the
// key that was set, for the "config: <key>=models/<name>" message.
std::string PointConfigAtModel(ConfigManager& config, const Row& row);

// Human-readable list body (pure).
std::vector<std::string> FormatList(const std::vector<Row>& rows);

// The URL host that an install of `name` would contact (for the consent
// prompt), read from the catalog at `catalog_path`. "" when the model is
// not in the catalog. Reads the catalog only - it never hashes installed
// models (R15-5); the install path uses HostOfUrl on the row it already
// holds.
std::string HostFor(const std::string& catalog_path, const std::string& name);

// Issue #80 (2026-12-28): `model remove NAME` must accept a bare model
// filename only. A NAME with a path separator ("/" or "\\"), or "." / ".."
// itself, would otherwise be appended to the models directory unchecked and
// `model remove ../config.json` deletes a file OUTSIDE it. Pure - pinned by
// tests; RemoveMain refuses these before touching the filesystem.
inline bool IsBareModelFilename(const std::string& name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    return name.find('/') == std::string::npos && name.find('\\') == std::string::npos;
}

// The host part of a catalog URL ("https://host/path" -> "host") for the
// consent prompt; a non-https URL is shown verbatim. Pure - a URL operation,
// never a catalog read.
std::string HostOfUrl(const std::string& url);

// Parsed `model install` arguments (W08-4, 2026-12-21 review): the model
// NAME is positional, --yes is a flag, and both orders must work (the
// dispatcher used to take argv[3] as the name, so `model install --yes NAME`
// arrived as name="--yes" and died as "unknown model: --yes"). Pure -
// pinned by tests; the dispatcher passes argv[3..] here.
struct ParsedInstall {
    std::string name;        // "" = missing -> error
    bool assume_yes = false;
    std::string error;       // non-empty = print it and exit 2
};
inline ParsedInstall ParseInstallArgs(const std::vector<std::string>& args) {
    ParsedInstall parsed;
    const std::string usage = "usage: local-wisper-flow model install [--yes] NAME";
    for (const std::string& arg : args) {
        if (arg == "--yes") {
            parsed.assume_yes = true;
        } else if (arg.rfind("--", 0) == 0) {
            parsed.error = "unknown flag: " + arg + "\n" + usage;
            return parsed;
        } else if (parsed.name.empty()) {
            parsed.name = arg;
        } else {
            parsed.error = "unexpected argument: " + arg + "\n" + usage;
            return parsed;
        }
    }
    if (parsed.name.empty()) {
        parsed.error = usage;
    }
    return parsed;
}

// CLI entry points. InstallMain(name, assume_yes): consent prompt names the
// host and size, then downloads + verifies into <data>/models and points
// the config at it (llm rows -> llm_model_path, whisper rows ->
// whisper_model_path). InstallRow(row, ...) is the same flow for
// an already-resolved catalog row (setup passes its computed rows so the
// catalog is parsed - and installed models hashed - exactly once, R15-5).
int ListMain();
int InstallMain(const std::string& name, bool assume_yes);
int InstallRow(const Row& row, bool assume_yes);
int RemoveMain(const std::string& name);

}  // namespace lwf::cli::model
