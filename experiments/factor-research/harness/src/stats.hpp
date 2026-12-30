#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace factor {

// One scored row. For binary targets y is 0 or 1; for variance targets y is the realized variance.
struct Obs {
  std::size_t month{};
  double y{};
  double p{};
};

struct Metrics {
  std::size_t n{};
  double auc{0.5};
  double balanced_accuracy{};
  double log_loss{};
  double brier{};
};

struct CalibrationBin {
  std::size_t n{};
  double mean_p{};
  double rate{};
};
using CalibrationBins = std::array<CalibrationBin, 10>;

struct MonthlyAuc {
  double mean{};
  std::size_t months{};
};

// Interval holds a point estimate, a 95% percentile interval and a one-sided p-value.
struct Interval {
  double estimate{};
  double low{};
  double high{};
  double p_one_sided{1.0};
};

// Per-month aggregates for one forecast series, so pooled statistics on resampled months are cheap.
struct MonthlySeries {
  std::size_t months{};
  bool binary{};
  std::vector<double> loss_sum;
  std::vector<double> count;
  std::vector<double> positives;
  std::vector<double> negatives;
  // concordant[m * months + k]: positive rows of month m against negative rows of month k,
  // counting ties as one half. Pooled AUC for month weights w is sum(w_m w_k c_mk) / (P N).
  std::vector<double> concordant;
};

// Loss improvements are reference minus candidate (positive means the candidate is better).
// AUC difference is candidate minus reference.
struct PairedDifference {
  Interval loss_improvement;
  Interval auc_difference;
};

double clamp_probability(double p);
double log_loss(const std::vector<double>& y, const std::vector<double>& p);
double auc(const std::vector<double>& y, const std::vector<double>& p);
Metrics classification_metrics(const std::vector<double>& y, const std::vector<double>& p);
CalibrationBins calibration_bins(const std::vector<double>& y, const std::vector<double>& p);
MonthlyAuc mean_monthly_auc(const std::vector<Obs>& obs, std::size_t months);
double qlike(double realized, double forecast);

std::vector<double> holm_adjust(const std::vector<double>& p_values);

// Ordinary least squares via the normal equations. Each row of x is one observation.
std::vector<double> least_squares(const std::vector<std::vector<double>>& x,
                                  const std::vector<double>& y);

MonthlySeries summarize(const std::vector<Obs>& obs, std::size_t months, bool binary);
double pooled_loss(const MonthlySeries& s, const std::vector<double>& weights);
double pooled_auc(const MonthlySeries& s, const std::vector<double>& weights);

// Resamples whole months with replacement, recomputing pooled statistics for both series on the
// same drawn months. The point estimate uses every month once.
PairedDifference paired_bootstrap(const MonthlySeries& ref, const MonthlySeries& cand, int draws,
                                  std::uint64_t seed);

}  // namespace factor
