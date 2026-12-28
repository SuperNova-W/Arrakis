#pragma once

#include <functional>
#include <vector>

#include "model.hpp"
#include "stats.hpp"

namespace round2 {

struct Evaluation {
  std::size_t rows{}, months{};
  double base_loss{}, model_loss{};
  factor::Interval gain;       // base log loss minus model log loss; months resampled
  double within_auc{0.5};      // AUC inside each asset and year, averaged by row count
  double base_hits{}, model_hits{};  // share of correct calls at 0.5
  double score_correlation{};  // forecast vs realized scaled return, inside each asset and year
};

using Keep = std::function<bool(const Row&)>;
Evaluation evaluate(const Dataset& data, const std::vector<YearResult>& years, const Keep& keep);

}  // namespace round2
