// Pooled XGBoost direction model on the long history (market, NASDAQ, 49 industries).
// Expanding yearly folds, 1990-2022. For test year Y: train on labels ending before Y-1, validate on Y-1 (labels
// ending before Y), then test on Y. A purge keeps every training label window strictly before the test start.
// Usage: long_history_model MODEL_INPUT_TSV OUTPUT_TSV   (writes OUTPUT_TSV and OUTPUT_TSV.predictions.tsv)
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
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(int rc, const char* what) {
  if (rc != 0) throw std::runtime_error(std::string(what) + ": " + XGBGetLastError());
}

class Matrix {
 public:
  Matrix(const std::vector<float>& x, std::size_t rows, const std::vector<float>* labels) {
    check(XGDMatrixCreateFromMat(x.data(), static_cast<bst_ulong>(rows), static_cast<bst_ulong>(lh::kFeatureCount),
                                 std::numeric_limits<float>::quiet_NaN(), &handle_),
          "matrix");
    if (labels != nullptr) {
      check(XGDMatrixSetFloatInfo(handle_, "label", labels->data(), static_cast<bst_ulong>(labels->size())), "labels");
    }
  }
  ~Matrix() {
    if (handle_ != nullptr) XGDMatrixFree(handle_);
  }
  Matrix(const Matrix&) = delete;
  Matrix& operator=(const Matrix&) = delete;
  DMatrixHandle get() const { return handle_; }

 private:
  DMatrixHandle handle_{};
};

class Booster {
 public:
  explicit Booster(DMatrixHandle train) {
    check(XGBoosterCreate(&train, 1, &handle_), "booster");
    set("objective", "binary:logistic");
    set("eval_metric", "logloss");
    set("tree_method", "hist");
    set("max_depth", "3");
    set("eta", "0.05");
    set("subsample", "0.8");
    set("colsample_bytree", "0.8");
    set("lambda", "1");
    set("seed", "42");
    set("nthread", "3");
  }
  ~Booster() {
    if (handle_ != nullptr) XGBoosterFree(handle_);
  }
  Booster(const Booster&) = delete;
  Booster& operator=(const Booster&) = delete;

  void set(const char* key, const char* value) { check(XGBoosterSetParam(handle_, key, value), key); }
  void update(int iteration, DMatrixHandle train) {
    check(XGBoosterUpdateOneIter(handle_, iteration, train), "update");
  }
  // iteration_end = 0 uses every tree built so far.
  std::vector<double> predict(DMatrixHandle data, int iteration_end) {
    const std::string config = "{\"type\":0,\"training\":false,\"iteration_begin\":0,\"iteration_end\":" +
                               std::to_string(iteration_end) + ",\"strict_shape\":true}";
    const bst_ulong* shape = nullptr;
    bst_ulong dim = 0;
    const float* result = nullptr;
    check(XGBoosterPredictFromDMatrix(handle_, data, config.c_str(), &shape, &dim, &result), "predict");
    std::vector<double> out(shape[0]);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = result[i];
    return out;
  }

 private:
  BoosterHandle handle_{};
};

struct Pred {
  int year{};
  int date{};
  int end{};
  std::string series;
  std::string group;
  int y{};
  double p{};
  double base{};
};

// Stats over a set of predictions: AUC, balanced accuracy at 0.5, log loss, Brier, and the same for the base rate.
struct Stats {
  double auc{}, ba{}, ll{}, brier{}, base_ll{}, base_brier{}, gain_ll{}, gain_brier{};
};

double auc_of(const std::vector<std::pair<double, int>>& scored) {
  std::vector<std::pair<double, int>> s = scored;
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
    rank_sum += positives * (static_cast<double>(i + 1 + j) / 2.0);  // average rank of the tie group
    i = j;
  }
  return (rank_sum - pos * (pos + 1.0) / 2.0) / (pos * neg);
}

Stats stats_of(const std::vector<const Pred*>& rows) {
  Stats st;
  if (rows.empty()) return st;
  double tp = 0, fn = 0, tn = 0, fp = 0;
  std::vector<std::pair<double, int>> scored;
  scored.reserve(rows.size());
  for (const Pred* r : rows) {
    const double q = std::clamp(r->p, 1e-12, 1.0 - 1e-12);
    const double b = std::clamp(r->base, 1e-12, 1.0 - 1e-12);
    const bool up = r->y == 1;
    st.ll += up ? -std::log(q) : -std::log(1.0 - q);
    st.brier += (q - r->y) * (q - r->y);
    st.base_ll += up ? -std::log(b) : -std::log(1.0 - b);
    st.base_brier += (b - r->y) * (b - r->y);
    if (up) {
      (r->p >= 0.5 ? tp : fn) += 1;
    } else {
      (r->p >= 0.5 ? fp : tn) += 1;
    }
    scored.emplace_back(r->p, r->y);
  }
  const auto n = static_cast<double>(rows.size());
  st.ll /= n;
  st.brier /= n;
  st.base_ll /= n;
  st.base_brier /= n;
  st.ba = 0.5 * ((tp + fn > 0 ? tp / (tp + fn) : 0.0) + (tn + fp > 0 ? tn / (tn + fp) : 0.0));
  st.auc = auc_of(scored);
  st.gain_ll = st.base_ll - st.ll;
  st.gain_brier = st.base_brier - st.brier;
  return st;
}

// Year-block bootstrap: resample whole test years with replacement and recompute pooled statistics.
std::array<std::array<double, 2>, 8> year_bootstrap(const std::map<int, std::vector<const Pred*>>& by_year, int reps,
                                                    std::mt19937_64& rng) {
  std::vector<const std::vector<const Pred*>*> years;
  for (const auto& entry : by_year) years.push_back(&entry.second);
  std::uniform_int_distribution<std::size_t> pick(0, years.size() - 1);
  std::array<std::vector<double>, 8> draws;
  for (auto& d : draws) d.reserve(static_cast<std::size_t>(reps));
  for (int b = 0; b < reps; ++b) {
    std::vector<const Pred*> sample;
    for (std::size_t k = 0; k < years.size(); ++k) {
      const auto& rows = *years[pick(rng)];
      sample.insert(sample.end(), rows.begin(), rows.end());
    }
    const Stats s = stats_of(sample);
    const std::array<double, 8> v{s.auc, s.ba, s.ll, s.brier, s.base_ll, s.base_brier, s.gain_ll, s.gain_brier};
    for (std::size_t k = 0; k < 8; ++k) draws[k].push_back(v[k]);
  }
  std::array<std::array<double, 2>, 8> ci{};
  for (std::size_t k = 0; k < 8; ++k) {
    auto& d = draws[k];
    std::sort(d.begin(), d.end());
    ci[k] = {d[d.size() * 25 / 1000], d[std::min(d.size() - 1, d.size() * 975 / 1000)]};
  }
  return ci;
}

std::string era_of(int date) {
  if (date < 19900101) return "1963-1989";
  if (date < 20050101) return "1990-2004";
  if (date < 20190101) return "2005-2018";
  return "2019-2022";
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 3) throw std::runtime_error("usage: long_history_model MODEL_INPUT_TSV OUTPUT_TSV");
    const auto all_rows = lh::read_input_table(argv[1]);
    std::vector<const lh::InputRow*> pool;
    for (const auto& r : all_rows) {
      if (r.group == "market" || r.group == "nasdaq" || r.group == "industries") pool.push_back(&r);
    }

    std::ofstream preds(std::string(argv[2]) + ".predictions.tsv");
    preds << "horizon\tyear\tseries\tgroup\tdate\tend\ty_up\tprobability\ttraining_base_rate\n" << std::setprecision(9);
    std::ofstream out(argv[2]);
    out << "horizon\tsubset\tn\tyears\tauc\tauc_lo\tauc_hi\tbalanced_accuracy\tba_lo\tba_hi\tlogloss\tll_lo\tll_hi\t"
           "base_logloss\tlogloss_gain_vs_base\tgain_ll_lo\tgain_ll_hi\tbrier\tbrier_lo\tbrier_hi\tbase_brier\t"
           "brier_gain_vs_base\tgain_brier_lo\tgain_brier_hi\n"
        << std::setprecision(8);
    std::mt19937_64 rng(741);
    std::size_t purge_violations = 0;

    for (std::size_t hi = 0; hi < lh::kHorizons.size(); ++hi) {
      const int h = lh::kHorizons[hi];
      std::vector<Pred> test_preds;
      for (int year = 1990; year <= 2022; ++year) {
        const int vstart = (year - 1) * 10000 + 101;
        const int tstart = year * 10000 + 101;
        const int tend = (year + 1) * 10000 + 101;
        std::vector<const lh::InputRow*> fit;
        std::vector<const lh::InputRow*> valid;
        std::vector<const lh::InputRow*> test;
        for (const lh::InputRow* r : pool) {
          if (!std::isfinite(r->y[hi]) || r->end[hi] == 0 || r->end[hi] > lh::kCutoff) continue;
          // Training labels end before the validation year starts. Validation labels end before the test year.
          // Rows whose label window straddles a boundary match no branch and are purged.
          if (r->end[hi] < vstart) {
            fit.push_back(r);
          } else if (r->date >= vstart && r->date < tstart && !lh::label_purged(r->end[hi], tstart)) {
            valid.push_back(r);
          } else if (r->date >= tstart && r->date < tend) {
            test.push_back(r);
          }
        }
        if (fit.size() < 200 || valid.size() < 50 || test.empty()) continue;

        // Leakage check: every training label ends before the first test session.
        int max_train_end = 0;
        for (const auto* r : fit) max_train_end = std::max(max_train_end, r->end[hi]);
        int first_test = std::numeric_limits<int>::max();
        for (const auto* r : test) first_test = std::min(first_test, r->date);
        if (lh::label_purged(max_train_end, first_test)) ++purge_violations;

        std::vector<float> fx;
        std::vector<float> fy;
        for (const auto* r : fit) {
          fx.insert(fx.end(), r->x.begin(), r->x.end());
          fy.push_back(r->y[hi] > 0 ? 1.0F : 0.0F);
        }
        std::vector<float> vx;
        std::vector<float> vy;
        for (const auto* r : valid) {
          vx.insert(vx.end(), r->x.begin(), r->x.end());
          vy.push_back(r->y[hi] > 0 ? 1.0F : 0.0F);
        }
        std::vector<float> tx;
        for (const auto* r : test) tx.insert(tx.end(), r->x.begin(), r->x.end());

        const Matrix fm(fx, fit.size(), &fy);
        const Matrix vm(vx, valid.size(), &vy);
        const Matrix tm(tx, test.size(), nullptr);
        Booster booster(fm.get());
        double best = std::numeric_limits<double>::infinity();
        int best_round = 0;
        int stale = 0;
        for (int it = 0; it < 120; ++it) {
          booster.update(it, fm.get());
          const auto vp = booster.predict(vm.get(), 0);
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
        const auto tp = booster.predict(tm.get(), best_round + 1);
        double base = 0.0;
        for (float v : fy) base += v;
        base /= static_cast<double>(fy.size());
        for (std::size_t i = 0; i < test.size(); ++i) {
          Pred p;
          p.year = year;
          p.date = test[i]->date;
          p.end = test[i]->end[hi];
          p.series = test[i]->series;
          p.group = test[i]->group;
          p.y = test[i]->y[hi] > 0 ? 1 : 0;
          p.p = tp[i];
          p.base = base;
          test_preds.push_back(p);
          preds << h << '\t' << year << '\t' << p.series << '\t' << p.group << '\t' << p.date << '\t' << p.end << '\t'
                << p.y << '\t' << p.p << '\t' << p.base << '\n';
        }
        std::cerr << "h=" << h << " year=" << year << " fit=" << fit.size() << " valid=" << valid.size()
                  << " test=" << test.size() << " rounds=" << best_round + 1 << '\n';
      }

      // Subsets and metrics.
      std::map<std::string, std::vector<const Pred*>> subsets;
      std::map<std::string, std::map<int, std::vector<const Pred*>>> by_year;
      for (const Pred& p : test_preds) {
        const std::string era = era_of(p.date);
        for (const std::string& key : {std::string("all"), p.group, era}) {
          subsets[key].push_back(&p);
          by_year[key][p.year].push_back(&p);
        }
      }
      std::vector<std::string> order{"all", "market", "nasdaq", "industries", "1990-2004", "2005-2018", "2019-2022"};
      for (const std::string& key : order) {
        if (!subsets.count(key)) continue;
        const Stats s = stats_of(subsets[key]);
        const bool with_ci = key == "all" || key == "2019-2022";
        std::array<std::array<double, 2>, 8> ci{};
        if (with_ci) ci = year_bootstrap(by_year[key], 500, rng);
        auto put = [&](std::size_t k) {
          out << '\t' << ci[k][0] << '\t' << ci[k][1];
        };
        std::size_t years = by_year[key].size();
        out << h << '\t' << key << '\t' << subsets[key].size() << '\t' << years << '\t' << s.auc;
        if (with_ci) put(0); else out << "\tNA\tNA";
        out << '\t' << s.ba;
        if (with_ci) put(1); else out << "\tNA\tNA";
        out << '\t' << s.ll;
        if (with_ci) put(2); else out << "\tNA\tNA";
        out << '\t' << s.base_ll << '\t' << s.gain_ll;
        if (with_ci) put(6); else out << "\tNA\tNA";
        out << '\t' << s.brier;
        if (with_ci) put(3); else out << "\tNA\tNA";
        out << '\t' << s.base_brier << '\t' << s.gain_brier;
        if (with_ci) put(7); else out << "\tNA\tNA";
        out << '\n';
      }
    }
    std::cerr << "purge_violations=" << purge_violations << " wrote " << argv[2] << '\n';
    return purge_violations == 0 ? 0 : 1;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
