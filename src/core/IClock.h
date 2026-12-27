#pragma once

#include <cstdint>

class IClock {
public:
    virtual ~IClock() = default;
    // Wall-clock Unix seconds for persisted dates; NowMs remains monotonic for durations.
    virtual std::int64_t NowEpochSeconds() const = 0;
    virtual std::int64_t NowMs() const = 0;
};

class RealClock : public IClock {
public:
    std::int64_t NowEpochSeconds() const override;
    std::int64_t NowMs() const override;
};
