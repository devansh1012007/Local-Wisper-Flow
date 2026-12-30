#pragma once

// `local-wisper-flow stt list | set` (Workstream A): pure, headless-testable
// CLI helpers for inspecting and switching the configured STT provider.
// Never prints or logs API key values — only environment variable names and
// whether they are set.

#include "core/SettingsStore.h"

#include <functional>
#include <string>
#include <vector>

namespace lwf::cli::stt {

struct CommandResult {
    int exit_code = 0;
    std::vector<std::string> lines;
};

struct SttProviderInfo {
    std::string name;
    bool is_cloud = false;
    bool active = false;
    std::string env_var;
    bool env_var_set = false;
    bool consent_accepted = false;
    std::string host;
};

struct SttSetArgs {
    bool valid = false;
    std::string provider;
    bool accept_consent = false;
    std::string error;
};

using EnvLookupFn = std::function<bool(const std::string& env_name)>;
using ConfirmConsentFn =
    std::function<bool(const std::string& provider, const std::string& host)>;

// Builds structured provider rows plus formatted output lines for "local" and
// KnownCloudProviders() (gnani, elevenlabs, muse). Never prints key values.
std::vector<SttProviderInfo> BuildProviderRows(
    const std::string& active_provider,
    bool consent_accepted,
    const EnvLookupFn& env_lookup);

CommandResult ListProviders(
    const std::string& active_provider,
    bool consent_accepted,
    const EnvLookupFn& env_lookup);

// Parses `<provider>` and optional `--accept-consent` in any order.
// Rejects missing provider, unknown flags, or extra positional arguments.
SttSetArgs ParseSttSetArgs(const std::vector<std::string>& args);

// Validates `provider` against "local" and KnownCloudProviders(). When
// switching to a cloud provider without consent, requires either
// `accept_consent == true` or `confirm_consent(provider, host)` returning true;
// otherwise refuses with exit code 1 and an `--accept-consent` hint.
CommandResult ApplySttSet(
    SettingsStore& store,
    const std::string& provider,
    bool accept_consent,
    const ConfirmConsentFn& confirm_consent,
    const EnvLookupFn& env_lookup);

// CLI entry points (implemented in src/cli/Mains.cpp).
int SttListMain();
int SttSetMain(const std::vector<std::string>& args);

}  // namespace lwf::cli::stt
