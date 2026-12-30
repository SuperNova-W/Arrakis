#include "xgb.hpp"

#include "common.hpp"
#include "stats.hpp"

#include <xgboost/c_api.h>

#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace factor {
namespace {

void check(int status) {
  if (status != 0) throw std::runtime_error(XGBGetLastError());
}

class DMatrix {
 public:
  DMatrix(const std::vector<float>& x, std::size_t rows, std::size_t cols,
          const std::vector<float>* labels) {
    check(XGDMatrixCreateFromMat(x.data(), rows, cols, std::numeric_limits<float>::quiet_NaN(), &handle_));
    if (labels != nullptr) {
      check(XGDMatrixSetFloatInfo(handle_, "label", labels->data(), labels->size()));
    }
  }
  ~DMatrix() {
    if (handle_ != nullptr) XGDMatrixFree(handle_);
  }
  DMatrix(const DMatrix&) = delete;
  DMatrix& operator=(const DMatrix&) = delete;

  DMatrixHandle get() const { return handle_; }

 private:
  DMatrixHandle handle_{nullptr};
};

class Booster {
 public:
  Booster(const DMatrix& train, Objective objective, const TrainOptions& options, int seed) {
    DMatrixHandle handles[] = {train.get()};
    check(XGBoosterCreate(handles, 1, &handle_));
    const char* objective_name = objective == Objective::Logistic ? "binary:logistic" : "reg:squarederror";
    const std::pair<const char*, std::string> params[] = {
        {"objective", objective_name},
        {"tree_method", "hist"},
        {"max_depth", "3"},
        {"eta", "0.05"},
        {"subsample", "0.8"},
        {"colsample_bytree", "0.8"},
        {"lambda", "2"},
        {"min_child_weight", "20"},
        {"seed", std::to_string(seed)},
        {"nthread", std::to_string(options.threads)},
    };
    for (const auto& [name, value] : params) check(XGBoosterSetParam(handle_, name, value.c_str()));
  }
  ~Booster() {
    if (handle_ != nullptr) XGBoosterFree(handle_);
  }
  Booster(const Booster&) = delete;
  Booster& operator=(const Booster&) = delete;

  void update(int iteration, const DMatrix& train) {
    check(XGBoosterUpdateOneIter(handle_, iteration, train.get()));
  }

  // Predictions using the first `trees` boosting rounds (0 means all rounds).
  std::vector<double> predict(const DMatrix& data, int trees) const {
    const std::string config = R"({"type":0,"training":false,"iteration_begin":0,"iteration_end":)" +
                               std::to_string(trees) + R"(,"strict_shape":true})";
    const bst_ulong* shape = nullptr;
    bst_ulong dims = 0;
    const float* result = nullptr;
    check(XGBoosterPredictFromDMatrix(handle_, data.get(), config.c_str(), &shape, &dims, &result));
    return {result, result + shape[0]};
  }

 private:
  BoosterHandle handle_{nullptr};
};

double validation_loss(Objective objective, const std::vector<double>& truth,
                       const std::vector<double>& predicted) {
  if (objective == Objective::Logistic) return log_loss(truth, predicted);
  double total = 0;
  for (std::size_t i = 0; i < truth.size(); ++i) total += (predicted[i] - truth[i]) * (predicted[i] - truth[i]);
  return std::sqrt(total / static_cast<double>(truth.size()));
}

}  // namespace

SeedFit train_seed(const Design& design, Objective objective, const TrainOptions& options, int seed,
                   bool want_train) {
  require(design.columns > 0 && !design.fit_y.empty() && !design.valid_y.empty(), "empty design");
  const DMatrix fit(design.fit_x, design.fit_y.size(), design.columns, &design.fit_y);
  const DMatrix valid(design.valid_x, design.valid_y.size(), design.columns, nullptr);
  const DMatrix test(design.test_x, design.test_x.size() / design.columns, design.columns, nullptr);
  const std::vector<double> truth(design.valid_y.begin(), design.valid_y.end());

  Booster booster(fit, objective, options, seed);
  double best = std::numeric_limits<double>::infinity();
  int best_iteration = 0;
  int stale = 0;
  for (int iteration = 0; iteration < options.max_rounds; ++iteration) {
    booster.update(iteration, fit);
    const double loss = validation_loss(objective, truth, booster.predict(valid, 0));
    if (loss < best) {
      best = loss;
      best_iteration = iteration;
      stale = 0;
    } else if (++stale >= options.patience) {
      break;
    }
  }

  SeedFit out;
  out.best_iteration = best_iteration;
  out.test = booster.predict(test, best_iteration + 1);
  if (want_train) {
    std::vector<float> all = design.fit_x;
    all.insert(all.end(), design.valid_x.begin(), design.valid_x.end());
    const DMatrix train(all, design.fit_y.size() + design.valid_y.size(), design.columns, nullptr);
    out.train = booster.predict(train, best_iteration + 1);
  }
  return out;
}

}  // namespace factor
