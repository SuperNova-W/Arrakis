#pragma once
#include <hdr_histogram.h>
#include <boost/json.hpp>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>

namespace arrakis::bench {
using Clock = std::chrono::steady_clock;
inline std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
// Absolute schedule: a delayed publisher never resets the origin or skips an arrival.
inline std::int64_t scheduled_ns(std::int64_t origin, std::uint64_t index, std::uint64_t rate) {
    if (rate == 0 || rate > 1'000'000'000 || index > 10'000'000 || origin < 0)
        throw std::invalid_argument("unsupported schedule");
    const auto offset = index * 1'000'000'000 / rate;
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() - origin))
        throw std::overflow_error("schedule overflow");
    return origin + static_cast<std::int64_t>(offset);
}
class Histogram {
public:
    Histogram() {
        hdr_histogram* result{};
        if (hdr_init(1, 3'600'000'000LL, 3, &result) != 0) throw std::runtime_error("HDR allocation");
        data_.reset(result);
    }
    void record_ns(std::int64_t duration) {
        if (duration < 0) { ++invalid_; return; }
        // Round up to microseconds; explicitly account for untrackable samples.
        const auto us = duration / 1000 + (duration % 1000 != 0 ? 1 : 0);
        if (!hdr_record_value(data_.get(), us)) ++overflow_;
    }
    double percentile_us(double p) const { return static_cast<double>(hdr_value_at_percentile(data_.get(), p)); }
    boost::json::object json() const {
        const auto value = [&](double p) -> boost::json::value {
            if (data_->total_count == 0) return nullptr;
            return percentile_us(p);
        };
        return {{"count", data_->total_count}, {"invalid", invalid_}, {"overflow", overflow_},
                {"p50_us", value(50)}, {"p95_us", value(95)}, {"p99_us", value(99)},
                {"p99_9_us", value(99.9)}, {"max_us", value(100)}};
    }
private:
    std::unique_ptr<hdr_histogram, decltype(&hdr_close)> data_{nullptr, &hdr_close};
    std::uint64_t invalid_{}, overflow_{};
};
struct Sample {
    std::int64_t scheduled{}, actual{}, serialized{}, enqueue_begin{}, enqueued{}, ack{}, consumed{}, completed{};
    bool seen{};
};
} // namespace arrakis::bench
