// Does long history help ETF direction forecasts? Three training sets, one identical test set.
//   sector_long : 11 sector series built from the 49 industries (pre-2018 only)
//   etf_only    : the 18 ETFs (pre-2018 only; ETF closes start in 2016)
//   both        : the union of the two
// Test rows are the 2019-2022 ETF rows, identical for every set. Training labels end before 2018-01-01 and
// validation (2018) labels end before 2019-01-01, so no training row shares a session with the test period.
// Usage: long_history_transfer TRANSFER_INPUT_TSV OUTPUT_TSV   (writes OUTPUT_TSV and OUTPUT_TSV.predictions.tsv)
#include "history.hpp"

#include <xgboost/c_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(int rc, const char* what) {
  if (rc != 0) throw std::runtime_error(std::string(what) + ": " + XGBGetLastError());
}

// Fits on rows, early-stops on validation log loss, and returns the test probabilities.
std::vector<double> fit_predict(const std::vector<const lh::InputRow*>& fit, const std::vector<const lh::InputRow*>& valid,
                                const std::vector<const lh::InputRow*>& test, std::size_t hi) {
  auto pack = [&](const std::vector<const lh::InputRow*>& rows, std::vector<float>& x, std::vector<float>& y) {
    for (const auto* r : rows) {
      x.insert(x.end(), r->x.begin(), r->x.end());
      y.push_back(r->y[hi] > 0 ? 1.0F : 0.0F);
    }
  };
  std::vector<float> fx, fy, vx, vy, tx, ty;
  pack(fit, fx, fy);
  pack(valid, vx, vy);
  for (const auto* r : test) tx.insert(tx.end(), r->x.begin(), r->x.end());

  DMatrixHandle fm = nullptr;
  DMatrixHandle vm = nullptr;
  DMatrixHandle tm = nullptr;
  check(XGDMatrixCreateFromMat(fx.data(), fit.size(), lh::kFeatureCount, std::numeric_limits<float>::quiet_NaN(), &fm), "matrix");
  check(XGDMatrixSetFloatInfo(fm, "label", fy.data(), fy.size()), "label");
  check(XGDMatrixCreateFromMat(vx.data(), valid.size(), lh::kFeatureCount, std::numeric_limits<float>::quiet_NaN(), &vm), "matrix");
  check(XGDMatrixSetFloatInfo(vm, "label", vy.data(), vy.size()), "label");
  check(XGDMatrixCreateFromMat(tx.data(), test.size(), lh::kFeatureCount, std::numeric_limits<float>::quiet_NaN(), &tm), "matrix");

  BoosterHandle b = nullptr;
  check(XGBoosterCreate(&fm, 1, &b), "booster");
  const std::array<std::array<const char*, 2>, 10> params{{{"objective", "binary:logistic"}, {"eval_metric", "logloss"},
                                                           {"tree_method", "hist"}, {"max_depth", "3"}, {"eta", "0.05"},
                                                           {"subsample", "0.8"}, {"colsample_bytree", "0.8"},
                                                           {"lambda", "1"}, {"seed", "42"}, {"nthread", "3"}}};
  for (const auto& p : params) check(XGBoosterSetParam(b, p[0], p[1]), p[0]);

  auto predict = [&](DMatrixHandle d, int end) {
    const std::string config = "{\"type\":0,\"training\":false,\"iteration_begin\":0,\"iteration_end\":" +
                               std::to_string(end) + ",\"strict_shape\":true}";
    const bst_ulong* shape = nullptr;
    bst_ulong dim = 0;
    const float* result = nullptr;
    check(XGBoosterPredictFromDMatrix(b, d, config.c_str(), &shape, &dim, &result), "predict");
    std::vector<double> out(shape[0]);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = result[i];
    return out;
  };

  double best = std::numeric_limits<double>::infinity();
  int best_round = 0;
  int stale = 0;
  for (int it = 0; it < 120; ++it) {
    check(XGBoosterUpdateOneIter(b, it, fm), "update");
    const auto vp = predict(vm, 0);
    double ll = 0.0;
    for (std::size_t i = 0; i < vp.size(); ++i) {
      const double q = std::clamp(vp[i], 1e-7, 1.0 - 1e-7);
      ll -= vy[i] > 0.5F ? std::log(q) : std::log(1.0 - q);
    }
    ll /= static_cast<double>(vp.size());
    if (ll < best - 1e-8) {
      best = ll;
      best_round = it;
      stale = 0;
    } else if (++stale == 12) {
      break;
    }
  }
  const auto tp = predict(tm, best_round + 1);
  XGBoosterFree(b);
  XGDMatrixFree(fm);
  XGDMatrixFree(vm);
  XGDMatrixFree(tm);
  return tp;
}

struct Scored {
  int year{};
  double p{};
  int y{};
  double base{};
};

// Rank AUC with average ranks for ties.
double auc_of(std::vector<std::pair<double, int>> s) {
  std::sort(s.begin(), s.end());
  double pos = 0.0;
  for (const auto& [p, y] : s) pos += y;
  const double neg = static_cast<double>(s.size()) - pos;
  if (pos == 0.0 || neg == 0.0) return 0.5;
  double rank_sum = 0.0;
  for (std::size_t i = 0; i < s.size();) {
    std::size_t j = i;
    double positives = 0.0;
    while (j < s.size() && s[j].first == s[i].first) {
      positives += s[j].second;
      ++j;
    }
    rank_sum += positives * (static_cast<double>(i + 1 + j) / 2.0);
    i = j;
  }
  return (rank_sum - pos * (pos + 1.0) / 2.0) / (pos * neg);
}

// Metrics: accuracy, balanced accuracy at 0.5, AUC, log loss, Brier, and the training base-rate log loss and Brier.
std::array<double, 7> metrics(const std::vector<const Scored*>& rows) {
  double correct = 0, tp = 0, tn = 0, pos = 0, neg = 0, ll = 0, brier = 0, base_ll = 0, base_brier = 0;
  std::vector<std::pair<double, int>> scored;
  for (const Scored* r : rows) {
    const double q = std::clamp(r->p, 1e-7, 1.0 - 1e-7);
    const double b = std::clamp(r->base, 1e-7, 1.0 - 1e-7);
    const bool up = r->y == 1;
    if ((r->p >= 0.5) == up) correct += 1;
    if (up) {
      pos += 1;
      if (r->p >= 0.5) tp += 1;
      ll -= std::log(q);
      base_ll -= std::log(b);
    } else {
      neg += 1;
      if (r->p < 0.5) tn += 1;
      ll -= std::log(1.0 - q);
      base_ll -= std::log(1.0 - b);
    }
    brier += (q - r->y) * (q - r->y);
    base_brier += (b - r->y) * (b - r->y);
    scored.emplace_back(r->p, r->y);
  }
  const auto n = static_cast<double>(rows.size());
  return {correct / n, 0.5 * ((pos > 0 ? tp / pos : 0.0) + (neg > 0 ? tn / neg : 0.0)), auc_of(scored),
          ll / n, brier / n, base_ll / n, base_brier / n};
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 3) throw std::runtime_error("usage: long_history_transfer TRANSFER_INPUT_TSV OUTPUT_TSV");
    const auto rows = lh::read_input_table(argv[1]);
    const std::array<std::string, 3> sets{"sector_long", "etf_only", "both"};
    std::ofstream out(argv[2]);
    out << "horizon\ttraining_set\tn_fit\tn_test\tdirection_accuracy\taccuracy_lo\taccuracy_hi\tbalanced_accuracy\t"
           "auc\tauc_lo\tauc_hi\tlogloss\tlogloss_lo\tlogloss_hi\tbase_logloss\tbrier\tbrier_lo\tbrier_hi\tbase_brier\n"
        << std::setprecision(8);
    std::ofstream preds(std::string(argv[2]) + ".predictions.tsv");
    preds << "horizon\ttraining_set\tseries\tdate\tend\ty_up\tprobability\ttraining_base_rate\n" << std::setprecision(9);
    std::mt19937_64 rng(812);
    std::size_t leaks = 0;

    for (std::size_t hi = 0; hi < lh::kHorizons.size(); ++hi) {
      const int h = lh::kHorizons[hi];
      std::vector<const lh::InputRow*> test;
      for (const auto& r : rows) {
        if (r.group == "etf" && r.date >= 20190101 && r.date <= lh::kCutoff && r.end[hi] != 0 &&
            r.end[hi] <= lh::kCutoff && std::isfinite(r.y[hi])) {
          test.push_back(&r);
        }
      }
      if (test.empty()) throw std::runtime_error("no ETF test rows");
      int first_test = std::numeric_limits<int>::max();
      for (const auto* r : test) first_test = std::min(first_test, r->date);

      for (const std::string& set : sets) {
        std::vector<const lh::InputRow*> fit;
        std::vector<const lh::InputRow*> valid;
        for (const auto& r : rows) {
          const bool in_set = (set == "sector_long" && r.group == "sector") || (set == "etf_only" && r.group == "etf") ||
                              (set == "both" && (r.group == "sector" || r.group == "etf"));
          if (!in_set || !std::isfinite(r.y[hi]) || r.end[hi] == 0) continue;
          if (r.end[hi] < 20180101) {
            fit.push_back(&r);
          } else if (r.date >= 20180101 && r.date < 20190101 && r.end[hi] < 20190101) {
            valid.push_back(&r);
          }
        }
        if (fit.size() < 150 || valid.size() < 150) {
          std::cerr << "skip h=" << h << " " << set << " fit=" << fit.size() << " valid=" << valid.size() << '\n';
          continue;
        }
        int max_train_end = 0;
        for (const auto* r : fit) max_train_end = std::max(max_train_end, r->end[hi]);
        if (max_train_end >= first_test) ++leaks;

        double base = 0.0;
        for (const auto* r : fit) base += r->y[hi] > 0 ? 1.0 : 0.0;
        base /= static_cast<double>(fit.size());

        const auto probs = fit_predict(fit, valid, test, hi);
        std::vector<Scored> scored;
        for (std::size_t i = 0; i < test.size(); ++i) {
          Scored s;
          s.year = test[i]->date / 10000;
          s.p = probs[i];
          s.y = test[i]->y[hi] > 0 ? 1 : 0;
          s.base = base;
          scored.push_back(s);
          preds << h << '\t' << set << '\t' << test[i]->series << '\t' << test[i]->date << '\t' << test[i]->end[hi] << '\t'
                << s.y << '\t' << s.p << '\t' << s.base << '\n';
        }

        // Year-block bootstrap over the four test years (2019-2022).
        std::vector<std::vector<const Scored*>> by_year(4);
        for (const Scored& s : scored) by_year[static_cast<std::size_t>(s.year - 2019)].push_back(&s);
        std::vector<const Scored*> all;
        for (const Scored& s : scored) all.push_back(&s);
        const auto point = metrics(all);
        std::array<std::vector<double>, 4> draws;  // accuracy, auc, logloss, brier
        std::uniform_int_distribution<std::size_t> pick(0, by_year.size() - 1);
        for (int b = 0; b < 1000; ++b) {
          std::vector<const Scored*> sample;
          for (std::size_t k = 0; k < by_year.size(); ++k) {
            const auto& yr = by_year[pick(rng)];
            sample.insert(sample.end(), yr.begin(), yr.end());
          }
          if (sample.empty()) continue;
          const auto m = metrics(sample);
          draws[0].push_back(m[0]);
          draws[1].push_back(m[2]);
          draws[2].push_back(m[3]);
          draws[3].push_back(m[4]);
        }
        auto interval = [](std::vector<double>& v) {
          std::sort(v.begin(), v.end());
          return std::array<double, 2>{v[v.size() * 25 / 1000], v[std::min(v.size() - 1, v.size() * 975 / 1000)]};
        };
        const auto acc_ci = interval(draws[0]);
        const auto auc_ci = interval(draws[1]);
        const auto ll_ci = interval(draws[2]);
        const auto br_ci = interval(draws[3]);
        out << h << '\t' << set << '\t' << fit.size() << '\t' << test.size() << '\t' << point[0] << '\t' << acc_ci[0] << '\t'
            << acc_ci[1] << '\t' << point[1] << '\t' << point[2] << '\t' << auc_ci[0] << '\t' << auc_ci[1] << '\t'
            << point[3] << '\t' << ll_ci[0] << '\t' << ll_ci[1] << '\t' << point[5] << '\t' << point[4] << '\t' << br_ci[0]
            << '\t' << br_ci[1] << '\t' << point[6] << '\n';
        std::cerr << "h=" << h << " " << set << " fit=" << fit.size() << " valid=" << valid.size() << " test=" << test.size()
                  << " auc=" << point[2] << '\n';
      }
    }
    std::cerr << "leaks=" << leaks << " wrote " << argv[2] << '\n';
    return leaks == 0 ? 0 : 1;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
