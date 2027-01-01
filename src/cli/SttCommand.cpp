#include "cli/SttCommand.h"

#include "core/ConsentGate.h"
#include "stt/cloud/LinuxCloudFactory.h"

namespace lwf::cli::stt {

std::vector<SttProviderInfo> BuildProviderRows(
    const std::string& active_provider,
    bool consent_accepted,
    const EnvLookupFn& env_lookup) {
    std::vector<SttProviderInfo> rows;

    SttProviderInfo local;
    local.name = "local";
    local.is_cloud = false;
    local.active = (active_provider == "local");
    rows.push_back(local);

    for (const std::string& name : KnownCloudProviders()) {
        SttProviderInfo row;
        row.name = name;
        row.is_cloud = true;
        row.active = (active_provider == name);
        const char* env_name = ApiKeyEnvFor(name);
        row.env_var = env_name != nullptr ? env_name : "";
        row.env_var_set = env_lookup && !row.env_var.empty() && env_lookup(row.env_var);
        row.consent_accepted = consent_accepted;
        row.host = lwf::cloud::CloudProviderHost(name);
        rows.push_back(row);
    }
    return rows;
}

CommandResult ListProviders(
    const std::string& active_provider,
    bool consent_accepted,
    const EnvLookupFn& env_lookup) {
    CommandResult result;
    result.exit_code = 0;
    const std::vector<SttProviderInfo> rows =
        BuildProviderRows(active_provider, consent_accepted, env_lookup);

    for (const SttProviderInfo& row : rows) {
        const std::string marker = row.active ? "* " : "  ";
        if (!row.is_cloud) {
            result.lines.push_back(marker + row.name + "  (on-device whisper)");
            continue;
        }
        const std::string key_state = row.env_var_set ? "set" : "unset";
        const std::string consent_state = row.consent_accepted ? "accepted" : "not accepted";
        result.lines.push_back(marker + row.name + "  env=" + row.env_var + " (" + key_state +
                               ")  consent=" + consent_state);
    }
    return result;
}

SttSetArgs ParseSttSetArgs(const std::vector<std::string>& args) {
    SttSetArgs parsed;
    for (const std::string& arg : args) {
        if (arg == "--accept-consent") {
            parsed.accept_consent = true;
        } else if (!arg.empty() && arg[0] == '-') {
            parsed.error = "unknown flag: " + arg;
            return parsed;
        } else if (parsed.provider.empty()) {
            parsed.provider = arg;
        } else {
            parsed.error = "unexpected extra argument: " + arg;
            return parsed;
        }
    }
    if (parsed.provider.empty()) {
        parsed.error = "usage: local-wisper-flow stt set <provider> [--accept-consent]";
        return parsed;
    }
    parsed.valid = true;
    return parsed;
}

CommandResult ApplySttSet(
    SettingsStore& store,
    const std::string& provider,
    bool accept_consent,
    const ConfirmConsentFn& confirm_consent,
    const EnvLookupFn& env_lookup) {
    CommandResult result;
    const bool is_local = (provider == "local");
    const bool is_cloud = IsKnownCloudProvider(provider);
    if (!is_local && !is_cloud) {
        result.exit_code = 1;
        result.lines.push_back("error: unknown stt provider '" + provider + "'");
        result.lines.push_back("valid providers: local, gnani, elevenlabs, muse");
        return result;
    }

    if (is_local) {
        store.SetString("stt_provider", "local");
        result.exit_code = 0;
        result.lines.push_back("stt_provider set to local");
        result.lines.push_back(
            "restart the daemon to apply this change (local-wisper-flow restart)");
        return result;
    }

    const std::string host = lwf::cloud::CloudProviderHost(provider);
    bool consent = store.GetBool("stt_consent_accepted");
    if (accept_consent) {
        consent = true;
    } else if (!consent) {
        if (confirm_consent && confirm_consent(provider, host)) {
            consent = true;
        } else {
            result.exit_code = 1;
            result.lines.push_back("error: cloud provider '" + provider +
                                   "' requires explicit audio-upload consent" +
                                   (host.empty() ? "" : " (" + host + ")"));
            result.lines.push_back("re-run with: local-wisper-flow stt set " + provider +
                                   " --accept-consent");
            return result;
        }
    }

    store.SetString("stt_provider", provider);
    if (consent) {
        store.SetBool("stt_consent_accepted", true);
    }

    result.exit_code = 0;
    result.lines.push_back("stt_provider set to " + provider +
                           " (stt_consent_accepted=true)");

    const char* env_name = ApiKeyEnvFor(provider);
    if (env_name != nullptr && env_name[0] != '\0') {
        const bool key_set = env_lookup && env_lookup(env_name);
        if (!key_set) {
            result.lines.push_back("warning: " + std::string(env_name) +
                                   " is not set; export " + std::string(env_name) +
                                   "=<your-key> before restarting");
        }
    }
    result.lines.push_back(
        "restart the daemon to apply this change (local-wisper-flow restart)");
    return result;
}

}  // namespace lwf::cli::stt
