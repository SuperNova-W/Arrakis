#pragma once

#include "join.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace factor {

inline constexpr std::size_t kMinTraining = 100;
inline constexpr int kValidationMonths = 6;

struct Fold {
  std::string month;        // test month, YYYY-MM
  std::string first_date;   // first test session D
  std::string valid_start;  // first day of the six-month validation window
  std::vector<std::size_t> fit;    // indices into the samples
  std::vector<std::size_t> valid;
  std::vector<std::size_t> test;

  std::vector<std::size_t> training() const;  // fit rows, then validation rows
};

// 2019-01 through 2022-12.
std::vector<std::string> test_months();

// "YYYY-MM" shifted by a number of months.
std::string add_months(const std::string& month, int delta);

// A training candidate must be dated before the test window and resolve before it (purge).
bool is_candidate(const Sample& sample, const std::string& first_date);

// Builds the expanding-window fold for one test month. Samples must be sorted by date.
std::optional<Fold> make_fold(const std::vector<Sample>& samples, const std::string& month);

}  // namespace factor
