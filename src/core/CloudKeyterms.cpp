#include "core/CloudKeyterms.h"

#include <cstddef>

std::vector<std::string> CloudDictionaryKeyterms(const std::vector<std::string>& words,
                                                bool opt_out) {
    if (opt_out) {
        // Issue #40: opted out - no dictionary term is attached to any cloud
        // request. The local dictionary (pipeline enforcement, page editing)
        // is untouched; only the cloud payload is emptied.
        return {};
    }
    const std::size_t count =
        words.size() < kCloudKeytermsCap ? words.size() : kCloudKeytermsCap;
    return std::vector<std::string>(words.begin(),
                                    words.begin() + static_cast<std::ptrdiff_t>(count));
}
