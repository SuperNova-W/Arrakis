#include "folds.hpp"

#include "common.hpp"

#include <cstdio>

namespace factor {

std::vector<std::size_t> Fold::training() const {
  std::vector<std::size_t> rows = fit;
  rows.insert(rows.end(), valid.begin(), valid.end());
  return rows;
}

std::vector<std::string> test_months() {
  std::vector<std::string> months;
  for (int year = 2019; year <= 2022; ++year) {
    for (int month = 1; month <= 12; ++month) {
      char text[8];
      std::snprintf(text, sizeof(text), "%04d-%02d", year, month);
      months.emplace_back(text);
    }
  }
  return months;
}

std::string add_months(const std::string& month, int delta) {
  const int year = std::stoi(month.substr(0, 4));
  const int index = year * 12 + (std::stoi(month.substr(5, 2)) - 1) + delta;
  char text[8];
  std::snprintf(text, sizeof(text), "%04d-%02d", index / 12, index % 12 + 1);
  return text;
}

bool is_candidate(const Sample& sample, const std::string& first_date) {
  return sample.date < first_date && sample.resolve < first_date;
}

std::optional<Fold> make_fold(const std::vector<Sample>& samples, const std::string& month) {
  Fold fold;
  fold.month = month;
  for (std::size_t i = 0; i < samples.size(); ++i) {
    if (samples[i].date.substr(0, 7) == month) fold.test.push_back(i);
  }
  if (fold.test.empty()) return std::nullopt;
  fold.first_date = samples[fold.test.front()].date;
  fold.valid_start = add_months(month, -kValidationMonths) + "-01";

  std::size_t candidates = 0;
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const Sample& sample = samples[i];
    if (!is_candidate(sample, fold.first_date)) continue;
    ++candidates;
    if (sample.date >= fold.valid_start) {
      fold.valid.push_back(i);
    } else if (sample.resolve < fold.valid_start) {
      fold.fit.push_back(i);
    }
  }
  if (candidates < kMinTraining || fold.fit.size() < kMinTraining || fold.valid.empty()) {
    return std::nullopt;
  }
  return fold;
}

}  // namespace factor
