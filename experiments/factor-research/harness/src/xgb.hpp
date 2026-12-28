#pragma once

#include <cstddef>
#include <vector>

namespace factor {

enum class Objective { Logistic, Squared };

// One fold's design matrices, row-major. Missing values are NaN.
struct Design {
  std::size_t columns{};
  std::vector<float> fit_x, valid_x, test_x;
  std::vector<float> fit_y, valid_y;
};

struct TrainOptions {
  int max_rounds{300};
  int patience{20};
  int threads{4};
};

struct SeedFit {
  std::vector<double> test;   // probabilities (logistic) or raw predictions (squared), test rows
  std::vector<double> train;  // same for fit rows followed by valid rows; filled only on request
  int best_iteration{};       // number of trees used for the predictions above
};

// Trains one XGBoost model with the fixed protocol settings. Early stopping uses validation log
// loss (logistic) or validation RMSE (squared), and the best round is kept.
SeedFit train_seed(const Design& design, Objective objective, const TrainOptions& options, int seed,
                   bool want_train);

}  // namespace factor
