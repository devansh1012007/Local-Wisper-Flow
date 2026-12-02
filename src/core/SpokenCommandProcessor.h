#pragma once

#include <atomic>
#include <string>

class SpokenCommandProcessor {
public:
    SpokenCommandProcessor() = default;

    void SetAggressive(bool aggressive);
    bool Aggressive() const;

    std::string ToSentinels(const std::string& raw) const;
    std::string ExpandSentinels(const std::string& text) const;

    static std::size_t CountSentinels(const std::string& text);
    static std::string SentinelPreservationHint();

private:
    // P1-5 (audit M2): mutated by the SIGHUP reload on the main thread
    // while the engine thread's TextPipeline reads it (ToSentinels /
    // ExpandSentinels) - atomic so the reload never tears the read.
    std::atomic<bool> aggressive_{false};
};
