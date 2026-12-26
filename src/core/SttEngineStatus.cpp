#include "core/SttEngineStatus.h"

#include <string>

namespace {

// "error=timeout" / "error=clip_budget_exceeded" - the redacted category
// vocabulary of SttErrorCategory (ISttProvider.h), never a vendor message.
std::string FallbackSuffix(const SttEngineStatus& status) {
    std::string line = "fell back: provider=" + status.provider +
                       " error=" + ToString(status.fallback_error);
    return line;
}

}  // namespace

std::string EngineStatusSummary(const SttEngineStatus& status) {
    if (!status.valid) {
        return {};
    }
    if (status.engine != "local") {
        return "cloud (" + status.engine + ")";
    }
    if (status.fell_back) {
        return "local (" + FallbackSuffix(status) + ")";
    }
    if (!status.gate_reason.empty()) {
        return "local (gate: " + status.gate_reason + ")";
    }
    return "local";
}

std::string FormatEngineStatus(const SttEngineStatus& status) {
    const std::string summary = EngineStatusSummary(status);
    if (summary.empty()) {
        return {};
    }
    return "engine: " + summary;
}

SttErrorCategory SttErrorCategoryFromString(const std::string& name) {
    if (name == "none") return SttErrorCategory::None;
    if (name == "cancelled") return SttErrorCategory::Cancelled;
    if (name == "timeout") return SttErrorCategory::Timeout;
    if (name == "network") return SttErrorCategory::Network;
    if (name == "auth") return SttErrorCategory::Auth;
    if (name == "rate_limited") return SttErrorCategory::RateLimited;
    if (name == "payload_too_large") return SttErrorCategory::PayloadTooLarge;
    if (name == "server") return SttErrorCategory::Server;
    if (name == "invalid_request") return SttErrorCategory::InvalidRequest;
    if (name == "clip_budget_exceeded") return SttErrorCategory::ClipBudgetExceeded;
    return SttErrorCategory::Unknown;
}
