#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace arrakis::model::screening {
struct FoldBoundary { std::string month; std::string embargo_date; };

// Removes the final observed session before a test month from training.
inline FoldBoundary boundary_for_month(const std::vector<std::string>& sorted_dates, const std::string& month) {
    const auto first_test = std::lower_bound(sorted_dates.begin(), sorted_dates.end(), month + "-01");
    if (first_test == sorted_dates.begin()) return {month, {}};
    return {month, *(first_test - 1)};
}

inline bool training_row_allowed(const std::string& date, const FoldBoundary& boundary) {
    return date.substr(0, 7) < boundary.month && date != boundary.embargo_date;
}
}  // namespace arrakis::model::screening
