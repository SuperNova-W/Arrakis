#pragma once

#include <cmath>
#include <stdexcept>

namespace arrakis::model {

// True when the target asset's close-to-close return exceeds the benchmark's
// return over the same point-in-time interval. Prices are future label inputs;
// callers must not add them to the feature vector.
[[nodiscard]] inline bool relative_return_direction(
    const double target_start,
    const double target_end,
    const double benchmark_start,
    const double benchmark_end) {
    if (!std::isfinite(target_start) || !std::isfinite(target_end) ||
        !std::isfinite(benchmark_start) || !std::isfinite(benchmark_end) ||
        target_start <= 0.0 || target_end <= 0.0 ||
        benchmark_start <= 0.0 || benchmark_end <= 0.0) {
        throw std::invalid_argument("relative-return prices must be finite and positive");
    }
    const auto target_return = target_end / target_start - 1.0;
    const auto benchmark_return = benchmark_end / benchmark_start - 1.0;
    return target_return - benchmark_return > 0.0;
}

}  // namespace arrakis::model
