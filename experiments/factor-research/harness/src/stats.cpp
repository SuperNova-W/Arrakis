#include "stats.hpp"

#include "common.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>

namespace factor {
namespace {

constexpr double kMinProbability = 1e-7;

double nan_value() { return std::numeric_limits<double>::quiet_NaN(); }

// Average ranks, then the Mann-Whitney statistic. Returns 0.5 when one class is missing.
double auc_from_sorted_ranks(const std::vector<double>& y, const std::vector<double>& p) {
  const std::size_t n = y.size();
  std::vector<std::size_t> order(n);
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return p[a] < p[b]; });
  double positives = 0;
  double rank_sum = 0;
  for (std::size_t i = 0; i < n;) {
    std::size_t j = i;
    while (j < n && p[order[j]] == p[order[i]]) ++j;
    const double average_rank = (static_cast<double>(i + 1) + static_cast<double>(j)) / 2.0;
    for (std::size_t k = i; k < j; ++k) {
      if (y[order[k]] > 0.5) {
        rank_sum += average_rank;
        positives += 1;
      }
    }
    i = j;
  }
  const double negatives = static_cast<double>(n) - positives;
  if (positives == 0 || negatives == 0) return 0.5;
  return (rank_sum - positives * (positives + 1) / 2) / (positives * negatives);
}

double binary_row_loss(double y, double p) {
  const double q = clamp_probability(p);
  return y > 0.5 ? -std::log(q) : -std::log(1 - q);
}

Interval summarize_draws(double estimate, std::vector<double> draws) {
  Interval out;
  out.estimate = estimate;
  if (draws.empty()) return out;
  std::sort(draws.begin(), draws.end());
  const auto at = [&](double q) {
    return draws[static_cast<std::size_t>(std::floor(q * static_cast<double>(draws.size() - 1)))];
  };
  out.low = at(0.025);
  out.high = at(0.975);
  const auto not_above_zero = std::count_if(draws.begin(), draws.end(), [](double d) { return d <= 0; });
  out.p_one_sided = (1.0 + static_cast<double>(not_above_zero)) / (static_cast<double>(draws.size()) + 1.0);
  return out;
}

}  // namespace

double clamp_probability(double p) { return std::clamp(p, kMinProbability, 1 - kMinProbability); }

double log_loss(const std::vector<double>& y, const std::vector<double>& p) {
  require(y.size() == p.size() && !y.empty(), "log loss needs equal, non-empty inputs");
  double total = 0;
  for (std::size_t i = 0; i < y.size(); ++i) total += binary_row_loss(y[i], p[i]);
  return total / static_cast<double>(y.size());
}

double auc(const std::vector<double>& y, const std::vector<double>& p) {
  require(y.size() == p.size(), "AUC needs equal-length inputs");
  return auc_from_sorted_ranks(y, p);
}

Metrics classification_metrics(const std::vector<double>& y, const std::vector<double>& p) {
  require(y.size() == p.size(), "metrics need equal-length inputs");
  Metrics m;
  m.n = y.size();
  if (y.empty()) return m;
  double tp = 0, fn = 0, tn = 0, fp = 0, brier = 0;
  for (std::size_t i = 0; i < y.size(); ++i) {
    const bool positive = y[i] > 0.5;
    const bool predicted = p[i] >= 0.5;
    if (positive && predicted) tp += 1;
    if (positive && !predicted) fn += 1;
    if (!positive && !predicted) tn += 1;
    if (!positive && predicted) fp += 1;
    const double d = clamp_probability(p[i]) - y[i];
    brier += d * d;
  }
  m.auc = auc_from_sorted_ranks(y, p);
  const double sensitivity = tp + fn > 0 ? tp / (tp + fn) : 0;
  const double specificity = tn + fp > 0 ? tn / (tn + fp) : 0;
  m.balanced_accuracy = 0.5 * (sensitivity + specificity);
  m.log_loss = log_loss(y, p);
  m.brier = brier / static_cast<double>(y.size());
  return m;
}

CalibrationBins calibration_bins(const std::vector<double>& y, const std::vector<double>& p) {
  CalibrationBins bins{};
  std::array<double, 10> sum_p{};
  std::array<double, 10> sum_y{};
  for (std::size_t i = 0; i < y.size(); ++i) {
    const auto bin = static_cast<std::size_t>(std::min(9.0, std::floor(p[i] * 10)));
    bins[bin].n += 1;
    sum_p[bin] += p[i];
    sum_y[bin] += y[i];
  }
  for (std::size_t b = 0; b < bins.size(); ++b) {
    if (bins[b].n == 0) continue;
    const auto n = static_cast<double>(bins[b].n);
    bins[b].mean_p = sum_p[b] / n;
    bins[b].rate = sum_y[b] / n;
  }
  return bins;
}

MonthlyAuc mean_monthly_auc(const std::vector<Obs>& obs, std::size_t months) {
  std::vector<std::vector<double>> y(months), p(months);
  for (const auto& o : obs) {
    y[o.month].push_back(o.y);
    p[o.month].push_back(o.p);
  }
  MonthlyAuc out{nan_value(), 0};
  double total = 0;
  for (std::size_t m = 0; m < months; ++m) {
    const double positives = std::accumulate(y[m].begin(), y[m].end(), 0.0);
    const auto count = static_cast<double>(y[m].size());
    if (positives == 0 || positives == count) continue;
    total += auc(y[m], p[m]);
    out.months += 1;
  }
  if (out.months > 0) out.mean = total / static_cast<double>(out.months);
  return out;
}

double qlike(double realized, double forecast) {
  const double ratio = realized / forecast;
  return ratio - std::log(ratio) - 1;
}

std::vector<double> holm_adjust(const std::vector<double>& p_values) {
  const std::size_t m = p_values.size();
  std::vector<std::size_t> order(m);
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    return p_values[a] < p_values[b];
  });
  std::vector<double> adjusted(m);
  double running = 0;
  for (std::size_t rank = 0; rank < m; ++rank) {
    const auto scale = static_cast<double>(m - rank);
    running = std::max(running, std::min(1.0, scale * p_values[order[rank]]));
    adjusted[order[rank]] = running;
  }
  return adjusted;
}

std::vector<double> least_squares(const std::vector<std::vector<double>>& x,
                                  const std::vector<double>& y) {
  require(!x.empty() && x.size() == y.size(), "least squares needs matching rows");
  const std::size_t k = x.front().size();
  require(k > 0 && x.size() >= k, "least squares needs more rows than columns");
  // Augmented normal equations [X'X | X'y].
  std::vector<std::vector<double>> a(k, std::vector<double>(k + 1, 0.0));
  for (std::size_t r = 0; r < x.size(); ++r) {
    for (std::size_t i = 0; i < k; ++i) {
      for (std::size_t j = 0; j < k; ++j) a[i][j] += x[r][i] * x[r][j];
      a[i][k] += x[r][i] * y[r];
    }
  }
  for (std::size_t col = 0; col < k; ++col) {
    std::size_t pivot = col;
    for (std::size_t row = col + 1; row < k; ++row) {
      if (std::abs(a[row][col]) > std::abs(a[pivot][col])) pivot = row;
    }
    require(std::abs(a[pivot][col]) > 1e-12, "least squares system is singular");
    std::swap(a[col], a[pivot]);
    for (std::size_t row = 0; row < k; ++row) {
      if (row == col) continue;
      const double factor_value = a[row][col] / a[col][col];
      for (std::size_t j = col; j <= k; ++j) a[row][j] -= factor_value * a[col][j];
    }
  }
  std::vector<double> beta(k);
  for (std::size_t i = 0; i < k; ++i) beta[i] = a[i][k] / a[i][i];
  return beta;
}

MonthlySeries summarize(const std::vector<Obs>& obs, std::size_t months, bool binary) {
  MonthlySeries s;
  s.months = months;
  s.binary = binary;
  s.loss_sum.assign(months, 0.0);
  s.count.assign(months, 0.0);
  s.positives.assign(months, 0.0);
  s.negatives.assign(months, 0.0);
  s.concordant.assign(months * months, 0.0);
  std::vector<std::vector<double>> negatives_sorted(months);
  for (const auto& o : obs) {
    require(o.month < months, "observation month out of range");
    s.loss_sum[o.month] += binary ? binary_row_loss(o.y, o.p) : qlike(o.y, o.p);
    s.count[o.month] += 1;
    if (!binary) continue;
    if (o.y > 0.5) {
      s.positives[o.month] += 1;
    } else {
      s.negatives[o.month] += 1;
      negatives_sorted[o.month].push_back(o.p);
    }
  }
  if (!binary) return s;
  for (auto& values : negatives_sorted) std::sort(values.begin(), values.end());
  for (const auto& o : obs) {
    if (o.y <= 0.5) continue;
    for (std::size_t k = 0; k < months; ++k) {
      const auto& neg = negatives_sorted[k];
      const auto lower = std::lower_bound(neg.begin(), neg.end(), o.p);
      const auto upper = std::upper_bound(neg.begin(), neg.end(), o.p);
      const auto below = static_cast<double>(lower - neg.begin());
      const auto tied = static_cast<double>(upper - lower);
      s.concordant[o.month * months + k] += below + 0.5 * tied;
    }
  }
  return s;
}

double pooled_loss(const MonthlySeries& s, const std::vector<double>& weights) {
  double total = 0, rows = 0;
  for (std::size_t m = 0; m < s.months; ++m) {
    total += weights[m] * s.loss_sum[m];
    rows += weights[m] * s.count[m];
  }
  return rows > 0 ? total / rows : nan_value();
}

double pooled_auc(const MonthlySeries& s, const std::vector<double>& weights) {
  double pairs = 0, positives = 0, negatives = 0;
  for (std::size_t m = 0; m < s.months; ++m) {
    positives += weights[m] * s.positives[m];
    negatives += weights[m] * s.negatives[m];
    for (std::size_t k = 0; k < s.months; ++k) {
      pairs += weights[m] * weights[k] * s.concordant[m * s.months + k];
    }
  }
  if (positives == 0 || negatives == 0) return 0.5;
  return pairs / (positives * negatives);
}

PairedDifference paired_bootstrap(const MonthlySeries& ref, const MonthlySeries& cand, int draws,
                                  std::uint64_t seed) {
  require(ref.months == cand.months && ref.months > 0, "paired bootstrap needs matching months");
  require(ref.binary == cand.binary, "paired bootstrap needs one loss type");
  require(draws > 0, "paired bootstrap needs at least one draw");
  const std::size_t months = ref.months;
  const std::vector<double> ones(months, 1.0);
  const double loss_estimate = pooled_loss(ref, ones) - pooled_loss(cand, ones);
  const double auc_estimate = ref.binary ? pooled_auc(cand, ones) - pooled_auc(ref, ones) : 0.0;

  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<std::size_t> pick(0, months - 1);
  std::vector<double> loss_draws, auc_draws, weights(months);
  loss_draws.reserve(static_cast<std::size_t>(draws));
  for (int d = 0; d < draws; ++d) {
    std::fill(weights.begin(), weights.end(), 0.0);
    for (std::size_t k = 0; k < months; ++k) weights[pick(rng)] += 1;
    loss_draws.push_back(pooled_loss(ref, weights) - pooled_loss(cand, weights));
    if (ref.binary) auc_draws.push_back(pooled_auc(cand, weights) - pooled_auc(ref, weights));
  }
  PairedDifference out;
  out.loss_improvement = summarize_draws(loss_estimate, std::move(loss_draws));
  if (ref.binary) out.auc_difference = summarize_draws(auc_estimate, std::move(auc_draws));
  return out;
}

}  // namespace factor
