#pragma once

#include "join.hpp"
#include "stats.hpp"

#include <cstdint>
#include <string>

namespace factor {

inline constexpr std::uint64_t kBootstrapSeed = 20261226;
inline constexpr std::uint32_t kFirstModelSeed = 42;

struct ScoreOptions {
  LoadOptions load;
  fs::path out;
  int seeds{5};
  int threads{4};
  int max_rounds{300};
  int patience{20};
  int draws{2000};
};

// Comparisons in the report. Classification fills family_vs_baseline and baseline_vs_base_rate.
// Variance fills family_vs_baseline (when families exist), model_vs_har and model_vs_ewma.
struct ScoreReport {
  bool has_family{false};
  PairedDifference family_vs_baseline;
  PairedDifference baseline_vs_base_rate;
  PairedDifference model_vs_har;
  PairedDifference model_vs_ewma;
  std::size_t rows{};
  std::size_t folds{};
};

// Scores one target, writes predictions.csv and metrics.json into options.out, and returns the report.
ScoreReport run_score(const ScoreOptions& options);

}  // namespace factor
