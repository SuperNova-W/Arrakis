// Yearly walk-forward forecasts from one XGBoost regression, and the matching base rate.
#pragma once

#include <set>
#include <string>
#include <vector>

#include "features.hpp"

namespace round2 {

struct ModelOptions {
  int max_rounds{400};
  int round_step{25};
  int inner_folds{5};
  int seeds{5};
  int threads{8};
};

struct Forecast {
  std::size_t row{};     // index into Dataset::rows
  double base{};         // base-rate probability of an up move
  double model{};        // model probability
  double score{};        // expected scaled return
};

struct YearResult {
  int year{};
  int rounds{};          // trees chosen by the inner folds; 0 = base rate only
  std::vector<Forecast> forecasts;
};

// Probability that forecast + residual > 0, from training residuals of the same asset shrunk to all assets.
class ResidualProbability {
 public:
  ResidualProbability(const Dataset& data, const std::vector<std::size_t>& rows, const std::vector<double>& forecast);
  double operator()(std::size_t asset, double forecast) const;

 private:
  static constexpr double kShrink = 500;
  std::vector<double> pooled_;
  std::vector<std::vector<double>> by_asset_;
};

int year_of(Day day);
// Column positions of the common inputs plus the named groups.
std::vector<std::size_t> columns_for(const Dataset& data, const std::set<std::string>& groups);
// Base rate, lowered on known ex-dividend dates to the share of past moves larger than the expected dividend.
YearResult dividend_correction(const Dataset& data, int year);
// Trains on rows whose label resolves before the year starts and forecasts that year's rows.
YearResult forecast_year(const Dataset& data, const std::vector<std::size_t>& columns, int year,
                         const ModelOptions& options);

}  // namespace round2
