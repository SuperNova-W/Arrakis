#pragma once

#include <chrono>

namespace arrakis::market {

// Finds a connection that still answers but no longer delivers trades. Only time inside an open
// market counts, so nights, weekends and holidays never look like a fault.
class TradeSilence final {
public:
    using Clock = std::chrono::steady_clock;

    explicit TradeSilence(const Clock::time_point now) : quiet_since_(now), subscribed_at_(now) {}

    void trade_received(const Clock::time_point now) { quiet_since_ = now; }
    void subscribed(const Clock::time_point now) { subscribed_at_ = now; }

    // How long an open market has been silent. Reconnecting does not reset it.
    std::chrono::seconds observe(const Clock::time_point now, const bool market_open) {
        if (!market_open) quiet_since_ = now;
        return std::chrono::duration_cast<std::chrono::seconds>(now - quiet_since_);
    }

    // True once this connection has itself been silent for the whole limit.
    [[nodiscard]] bool connection_is_stale(const Clock::time_point now, const std::chrono::seconds limit) const {
        return now - quiet_since_ >= limit && now - subscribed_at_ >= limit;
    }

private:
    Clock::time_point quiet_since_;
    Clock::time_point subscribed_at_;
};

}  // namespace arrakis::market
