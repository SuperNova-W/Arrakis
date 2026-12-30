#include "model.hpp"

#include <xgboost/c_api.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

#include "common.hpp"

namespace round2 {
namespace {

using Rows = std::vector<std::size_t>;

void check(int status) {
  if (status != 0) throw std::runtime_error(XGBGetLastError());
}

class Matrix {
 public:
  Matrix(const Dataset& data, const Rows& rows, const std::vector<std::size_t>& columns) : count_(rows.size()) {
    std::vector<float> x, y;
    x.reserve(rows.size() * columns.size());
    y.reserve(rows.size());
    for (const std::size_t i : rows) {
      for (const std::size_t j : columns) {
        const double value = data.rows[i].x[j];
        x.push_back(std::isfinite(value) ? static_cast<float>(value) : std::numeric_limits<float>::quiet_NaN());
      }
      y.push_back(static_cast<float>(data.rows[i].target));
    }
    check(XGDMatrixCreateFromMat(x.data(), rows.size(), columns.size(), std::numeric_limits<float>::quiet_NaN(), &handle_));
    check(XGDMatrixSetFloatInfo(handle_, "label", y.data(), y.size()));
  }
  ~Matrix() { XGDMatrixFree(handle_); }
  Matrix(const Matrix&) = delete;
  Matrix& operator=(const Matrix&) = delete;
  DMatrixHandle get() const { return handle_; }
  std::size_t count() const { return count_; }

 private:
  DMatrixHandle handle_{nullptr};
  std::size_t count_;
};

class Booster {
 public:
  Booster(const Matrix& train, const Dataset& data, const std::vector<std::size_t>& columns, double mean, int seed,
          int threads) {
    DMatrixHandle handles[] = {train.get()};
    check(XGBoosterCreate(handles, 1, &handle_));
    std::string constraints = "(";
    for (std::size_t j = 0; j < columns.size(); ++j) {
      constraints += (j ? "," : "") + std::to_string(data.features[columns[j]].sign);
    }
    constraints += ")";
    char mean_text[32];
    std::snprintf(mean_text, sizeof mean_text, "%.9g", mean);
    const std::pair<const char*, std::string> parameters[] = {
        {"objective", "reg:squarederror"}, {"tree_method", "hist"},   {"max_depth", "3"},
        {"eta", "0.03"},                   {"subsample", "0.5"},      {"colsample_bytree", "0.5"},
        {"lambda", "10"},                  {"min_child_weight", "500"}, {"base_score", mean_text},
        {"monotone_constraints", constraints}, {"seed", std::to_string(seed)}, {"nthread", std::to_string(threads)}};
    for (const auto& [name, value] : parameters) check(XGBoosterSetParam(handle_, name, value.c_str()));
  }
  ~Booster() { XGBoosterFree(handle_); }
  Booster(const Booster&) = delete;
  Booster& operator=(const Booster&) = delete;

  void train(const Matrix& data, int rounds) {
    for (int i = 0; i < rounds; ++i) check(XGBoosterUpdateOneIter(handle_, done_++, data.get()));
  }
  std::vector<double> predict(const Matrix& data) const {
    const char* config = R"({"type":0,"training":false,"iteration_begin":0,"iteration_end":0,"strict_shape":true})";
    const bst_ulong* shape = nullptr;
    bst_ulong dimensions = 0;
    const float* values = nullptr;
    check(XGBoosterPredictFromDMatrix(handle_, data.get(), config, &shape, &dimensions, &values));
    return {values, values + data.count()};
  }

 private:
  BoosterHandle handle_{nullptr};
  int done_{0};
};

double mean_target(const Dataset& data, const Rows& rows) {
  double total = 0;
  for (const std::size_t i : rows) total += data.rows[i].target;
  return total / static_cast<double>(rows.size());
}

double squared_error(const Dataset& data, const Rows& rows, const std::vector<double>& forecast) {
  double total = 0;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const double d = data.rows[rows[i]].target - forecast[i];
    total += d * d;
  }
  return total;
}

struct Split {
  Rows train, test;
};

// Training labels must resolve before the first session of the test year.
Split split_year(const Dataset& data, int year) {
  Split out;
  const Day start = factor_events::make_day(year, 1, 1);
  const Day end = factor_events::make_day(year + 1, 1, 1);
  Day first_test = end;
  for (std::size_t i = 0; i < data.rows.size(); ++i) {
    const Row& row = data.rows[i];
    if (row.date >= start && row.date < end) {
      out.test.push_back(i);
      first_test = std::min(first_test, row.date);
    }
  }
  for (std::size_t i = 0; i < data.rows.size(); ++i) {
    if (data.rows[i].next < first_test && data.rows[i].date < start) out.train.push_back(i);
  }
  return out;
}

int choose_rounds(const Dataset& data, const std::vector<std::size_t>& columns, int year, const ModelOptions& options) {
  std::vector<double> error(static_cast<std::size_t>(options.max_rounds / options.round_step) + 1, 0.0);
  for (int fold = options.inner_folds; fold >= 1; --fold) {
    const Split split = split_year(data, year - fold);
    factor::require(split.train.size() > 5000 && !split.test.empty(), "inner fold has too few rows");
    const double mean = mean_target(data, split.train);
    const Matrix train(data, split.train, columns), test(data, split.test, columns);
    Booster booster(train, data, columns, mean, 1000 + fold, options.threads);
    error[0] += squared_error(data, split.test, std::vector<double>(split.test.size(), mean));
    for (std::size_t step = 1; step < error.size(); ++step) {
      booster.train(train, options.round_step);
      error[step] += squared_error(data, split.test, booster.predict(test));
    }
  }
  return static_cast<int>(std::min_element(error.begin(), error.end()) - error.begin()) * options.round_step;
}

}  // namespace

int year_of(Day day) { return int(std::chrono::year_month_day{day}.year()); }

std::vector<std::size_t> columns_for(const Dataset& data, const std::set<std::string>& groups) {
  std::vector<std::size_t> out;
  std::set<std::string> seen;
  for (std::size_t j = 0; j < data.features.size(); ++j) {
    const std::string& group = data.features[j].group;
    if (group != "common" && !groups.contains(group)) continue;
    seen.insert(group);
    out.push_back(j);
  }
  for (const auto& group : groups) factor::require(seen.contains(group), "unknown group " + group);
  return out;
}

ResidualProbability::ResidualProbability(const Dataset& data, const std::vector<std::size_t>& rows,
                                         const std::vector<double>& forecast)
    : by_asset_(kAssets) {
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const double residual = data.rows[rows[i]].target - forecast[i];
    pooled_.push_back(residual);
    by_asset_[data.rows[rows[i]].asset].push_back(residual);
  }
  std::sort(pooled_.begin(), pooled_.end());
  for (auto& values : by_asset_) std::sort(values.begin(), values.end());
}

double ResidualProbability::operator()(std::size_t asset, double forecast) const {
  const auto above = [&](const std::vector<double>& values) {  // residuals with forecast + residual > 0
    return static_cast<double>(values.end() - std::upper_bound(values.begin(), values.end(), -forecast));
  };
  const double pooled = above(pooled_) / static_cast<double>(pooled_.size());
  const auto& own = by_asset_[asset];
  return (above(own) + kShrink * pooled) / (static_cast<double>(own.size()) + kShrink);
}

YearResult forecast_year(const Dataset& data, const std::vector<std::size_t>& columns, int year,
                         const ModelOptions& options) {
  const Split split = split_year(data, year);
  factor::require(!split.test.empty() && !split.train.empty(), "empty test or training year");
  YearResult out;
  out.year = year;
  out.rounds = choose_rounds(data, columns, year, options);

  // The base rate counts up moves directly, so clipping and rounding of targets cannot change it.
  double ups = 0;
  std::vector<double> asset_ups(kAssets, 0.0), asset_count(kAssets, 0.0);
  for (const std::size_t i : split.train) {
    const Row& row = data.rows[i];
    ups += row.up;
    asset_ups[row.asset] += row.up;
    asset_count[row.asset] += 1;
  }
  const double pooled_rate = ups / static_cast<double>(split.train.size());

  std::vector<double> train_score(split.train.size(), 0.0), test_score(split.test.size(), 0.0);
  if (out.rounds > 0) {
    const Matrix train(data, split.train, columns), test(data, split.test, columns);
    for (int seed = 0; seed < options.seeds; ++seed) {
      Booster booster(train, data, columns, mean_target(data, split.train), seed, options.threads);
      booster.train(train, out.rounds);
      const auto a = booster.predict(train), b = booster.predict(test);
      for (std::size_t i = 0; i < a.size(); ++i) train_score[i] += a[i] / options.seeds;
      for (std::size_t i = 0; i < b.size(); ++i) test_score[i] += b[i] / options.seeds;
    }
  }
  const ResidualProbability probability(data, split.train, train_score);
  for (std::size_t i = 0; i < split.test.size(); ++i) {
    const std::size_t asset = data.rows[split.test[i]].asset;
    Forecast f;
    f.row = split.test[i];
    f.base = (asset_ups[asset] + 500 * pooled_rate) / (asset_count[asset] + 500);
    f.score = test_score[i];
    f.model = out.rounds > 0 ? probability(asset, test_score[i]) : f.base;
    out.forecasts.push_back(f);
  }
  return out;
}


YearResult dividend_correction(const Dataset& data, int year) {
  const Split split = split_year(data, year);
  const ResidualProbability share(data, split.train, std::vector<double>(split.train.size(), 0.0));
  YearResult out;
  out.year = year;
  for (const std::size_t i : split.test) {
    const Row& row = data.rows[i];
    out.forecasts.push_back({i, share(row.asset, 0), share(row.asset, -row.dividend_load), -row.dividend_load});
  }
  return out;
}

}  // namespace round2
