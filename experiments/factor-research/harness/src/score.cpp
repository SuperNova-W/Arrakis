#include "score.hpp"

#include "common.hpp"
#include "folds.hpp"
#include "xgb.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>
#include <set>

namespace factor {
namespace {

constexpr double kMinVariance = 1e-12;
constexpr std::size_t kHarTerms = 3;

using Columns = std::map<std::string, std::vector<double>>;

// Rows scored in one fold, with one forecast column per model.
struct Predictions {
  std::vector<std::size_t> sample;
  std::vector<std::size_t> month;
  Columns columns;
};


void append_fold(Predictions& out, const Fold& fold, std::size_t fold_number, const Columns& fold_columns) {
  out.sample.insert(out.sample.end(), fold.test.begin(), fold.test.end());
  out.month.insert(out.month.end(), fold.test.size(), fold_number);
  for (const auto& [name, values] : fold_columns) {
    auto& column = out.columns[name];
    column.insert(column.end(), values.begin(), values.end());
  }
}

std::vector<double> targets_of(const std::vector<Sample>& samples, const std::vector<std::size_t>& rows,
                               bool log_target) {
  std::vector<double> out;
  out.reserve(rows.size());
  for (const std::size_t i : rows) {
    out.push_back(log_target ? std::log(std::max(samples[i].y, kMinVariance)) : samples[i].y);
  }
  return out;
}

Design make_design(const std::vector<Sample>& samples, const Fold& fold, std::size_t columns,
                   bool log_target) {
  Design design;
  design.columns = columns;
  const auto append_x = [&](const std::vector<std::size_t>& rows, std::vector<float>& out) {
    for (const std::size_t i : rows) {
      for (std::size_t j = 0; j < columns; ++j) out.push_back(static_cast<float>(samples[i].x[j]));
    }
  };
  const auto to_float = [](const std::vector<double>& values) {
    std::vector<float> out;
    out.reserve(values.size());
    for (const double v : values) out.push_back(static_cast<float>(v));
    return out;
  };
  append_x(fold.fit, design.fit_x);
  append_x(fold.valid, design.valid_x);
  append_x(fold.test, design.test_x);
  design.fit_y = to_float(targets_of(samples, fold.fit, log_target));
  design.valid_y = to_float(targets_of(samples, fold.valid, log_target));
  return design;
}

struct Averaged {
  std::vector<double> test;
  std::vector<double> train;  // fit rows then validation rows, when requested
};

// Average over seeds of the model's predictions, using identical rows and seeds for every model.
Averaged average_forecast(const std::vector<Sample>& samples, const Fold& fold, const ScoreOptions& options,
                          std::size_t columns, Objective objective, bool want_train) {
  const bool log_target = objective == Objective::Squared;
  const Design design = make_design(samples, fold, columns, log_target);
  const TrainOptions train{options.max_rounds, options.patience, options.threads};
  const auto seeds = static_cast<double>(options.seeds);
  Averaged out;
  out.test.assign(fold.test.size(), 0.0);
  if (want_train) out.train.assign(fold.fit.size() + fold.valid.size(), 0.0);
  for (int seed = 0; seed < options.seeds; ++seed) {
    const SeedFit fit = train_seed(design, objective, train, static_cast<int>(kFirstModelSeed) + seed,
                                   want_train);
    for (std::size_t j = 0; j < out.test.size(); ++j) out.test[j] += fit.test[j] / seeds;
    for (std::size_t j = 0; j < out.train.size(); ++j) out.train[j] += fit.train[j] / seeds;
  }
  return out;
}

// Keeps only test rows whose symbol also appears in the training window (needed by the HAR model).
void restrict_to_training_symbols(const std::vector<Sample>& samples, Fold& fold) {
  std::set<std::string> known;
  for (const std::size_t i : fold.training()) known.insert(samples[i].symbol);
  std::vector<std::size_t> kept;
  for (const std::size_t i : fold.test) {
    if (known.contains(samples[i].symbol)) kept.push_back(i);
  }
  fold.test = std::move(kept);
}

// HAR: OLS of log next variance on the three log trailing means, with one intercept per ETF,
// fitted on the training rows. The forecast is smeared with mean(exp(residual)) from the same rows.
std::vector<double> har_forecast(const std::vector<Sample>& samples, const Fold& fold) {
  std::set<std::string> symbol_set;
  for (const std::size_t i : fold.training()) symbol_set.insert(samples[i].symbol);
  const std::vector<std::string> symbol_list(symbol_set.begin(), symbol_set.end());
  const auto design_row = [&](const Sample& sample) {
    std::vector<double> row(symbol_list.size() + kHarTerms, 0.0);
    const auto position = std::find(symbol_list.begin(), symbol_list.end(), sample.symbol);
    row[static_cast<std::size_t>(position - symbol_list.begin())] = 1.0;
    for (std::size_t k = 0; k < kHarTerms; ++k) row[symbol_list.size() + k] = sample.x[sample.base_count - kHarTerms + k];
    return row;
  };
  std::vector<std::vector<double>> x;
  std::vector<double> y;
  for (const std::size_t i : fold.training()) {
    x.push_back(design_row(samples[i]));
    y.push_back(std::log(std::max(samples[i].y, kMinVariance)));
  }
  const std::vector<double> beta = least_squares(x, y);
  const auto linear = [&](const std::vector<double>& row) {
    return std::inner_product(row.begin(), row.end(), beta.begin(), 0.0);
  };
  double smear = 0;
  for (std::size_t r = 0; r < x.size(); ++r) smear += std::exp(y[r] - linear(x[r]));
  smear /= static_cast<double>(x.size());
  std::vector<double> out;
  out.reserve(fold.test.size());
  for (const std::size_t i : fold.test) out.push_back(std::exp(linear(design_row(samples[i]))) * smear);
  return out;
}

Columns classification_fold(const std::vector<Sample>& samples, const Fold& fold, const ScoreOptions& options,
                            bool has_family) {
  const std::size_t base_columns = samples[fold.test.front()].base_count;
  const std::size_t all_columns = samples[fold.test.front()].x.size();
  Columns out;
  out["baseline"] = average_forecast(samples, fold, options, base_columns, Objective::Logistic, false).test;
  if (has_family) {
    out["baseline_plus_family"] =
        average_forecast(samples, fold, options, all_columns, Objective::Logistic, false).test;
  }
  double sum = 0;
  for (const std::size_t i : fold.training()) sum += samples[i].y;
  out["base_rate"] = std::vector<double>(fold.test.size(), sum / static_cast<double>(fold.training().size()));
  return out;
}

Columns variance_fold(const std::vector<Sample>& samples, Fold fold, const ScoreOptions& options,
                      bool has_family) {
  restrict_to_training_symbols(samples, fold);
  const std::size_t base_columns = samples[fold.test.front()].base_count;
  const std::size_t all_columns = samples[fold.test.front()].x.size();
  const std::vector<double> training_log = targets_of(samples, fold.training(), true);

  // Converts log forecasts to variance with the smearing factor from the training rows.
  const auto smeared = [&](const Averaged& model) {
    double smear = 0;
    for (std::size_t r = 0; r < training_log.size(); ++r) smear += std::exp(training_log[r] - model.train[r]);
    smear /= static_cast<double>(training_log.size());
    std::vector<double> out;
    out.reserve(model.test.size());
    for (const double log_forecast : model.test) out.push_back(std::exp(log_forecast) * smear);
    return out;
  };

  Columns out;
  out["baseline"] = smeared(average_forecast(samples, fold, options, base_columns, Objective::Squared, true));
  if (has_family) {
    out["baseline_plus_family"] =
        smeared(average_forecast(samples, fold, options, all_columns, Objective::Squared, true));
  }
  out["har"] = har_forecast(samples, fold);
  std::vector<double> ewma;
  for (const std::size_t i : fold.test) ewma.push_back(std::max(samples[i].ewma, kMinVariance));
  out["ewma"] = ewma;
  return out;
}

// Paired forecasts for every evaluated row, in fold order, with the sample index and month number.
Predictions run_folds(const std::vector<Sample>& samples, const ScoreOptions& options, bool has_family,
                      bool variance, std::vector<std::string>& months_used) {
  Predictions predictions;
  std::size_t fold_number = 0;
  for (const auto& month : test_months()) {
    auto fold = make_fold(samples, month);
    if (!fold) continue;
    if (variance) {
      restrict_to_training_symbols(samples, *fold);
      if (fold->test.empty()) continue;
      append_fold(predictions, *fold, fold_number, variance_fold(samples, *fold, options, has_family));
    } else {
      append_fold(predictions, *fold, fold_number, classification_fold(samples, *fold, options, has_family));
    }
    months_used.push_back(month);
    ++fold_number;
  }
  return predictions;
}

std::vector<Obs> observations(const std::vector<Sample>& samples, const Predictions& predictions,
                              const std::vector<double>& forecast) {
  std::vector<Obs> out;
  out.reserve(forecast.size());
  for (std::size_t i = 0; i < forecast.size(); ++i) {
    out.push_back({predictions.month[i], samples[predictions.sample[i]].y, forecast[i]});
  }
  return out;
}

std::string json_number(double value) {
  if (!std::isfinite(value)) return "null";
  std::ostringstream out;
  out << std::setprecision(10) << value;
  return out.str();
}

void write_interval(std::ostream& out, const Interval& value) {
  out << "{\"estimate\": " << json_number(value.estimate) << ", \"ci95\": [" << json_number(value.low) << ", "
      << json_number(value.high) << "], \"p_one_sided\": " << json_number(value.p_one_sided) << "}";
}

void write_difference(std::ostream& out, const PairedDifference& pair, bool binary) {
  out << "{";
  if (binary) {
    out << "\"log_loss_improvement\": ";
    write_interval(out, pair.loss_improvement);
    out << ", \"auc_difference\": ";
    write_interval(out, pair.auc_difference);
  } else {
    out << "\"qlike_improvement\": ";
    write_interval(out, pair.loss_improvement);
  }
  out << "}";
}

void write_model(std::ostream& out, const std::vector<Obs>& obs, std::size_t months,
                 const std::vector<std::string>& symbols_of_rows) {
  std::vector<double> y, p;
  for (const auto& o : obs) {
    y.push_back(o.y);
    p.push_back(o.p);
  }
  const Metrics m = classification_metrics(y, p);
  const MonthlyAuc monthly = mean_monthly_auc(obs, months);
  const CalibrationBins bins = calibration_bins(y, p);
  out << "{\"n\": " << m.n << ", \"auc\": " << json_number(m.auc)
      << ", \"balanced_accuracy\": " << json_number(m.balanced_accuracy)
      << ", \"log_loss\": " << json_number(m.log_loss) << ", \"brier\": " << json_number(m.brier)
      << ", \"mean_monthly_auc\": " << json_number(monthly.mean)
      << ", \"months_with_auc\": " << monthly.months << ", \"calibration_bins\": [";
  for (std::size_t b = 0; b < bins.size(); ++b) {
    out << (b ? ", " : "") << "{\"n\": " << bins[b].n << ", \"mean_p\": " << json_number(bins[b].mean_p)
        << ", \"rate\": " << json_number(bins[b].rate) << "}";
  }
  out << "], \"per_etf\": {";
  const std::set<std::string> names(symbols_of_rows.begin(), symbols_of_rows.end());
  bool first = true;
  for (const auto& name : names) {
    std::vector<double> sy, sp;
    for (std::size_t i = 0; i < obs.size(); ++i) {
      if (symbols_of_rows[i] != name) continue;
      sy.push_back(obs[i].y);
      sp.push_back(obs[i].p);
    }
    const Metrics per = classification_metrics(sy, sp);
    out << (first ? "" : ", ") << "\"" << name << "\": {\"n\": " << per.n << ", \"auc\": " << json_number(per.auc)
        << ", \"log_loss\": " << json_number(per.log_loss) << "}";
    first = false;
  }
  out << "}}";
}

double mean_qlike(const std::vector<Obs>& obs) {
  double total = 0;
  for (const auto& o : obs) total += qlike(o.y, o.p);
  return total / static_cast<double>(obs.size());
}

void write_predictions(const fs::path& path, const std::vector<Sample>& samples, const Predictions& predictions) {
  std::ofstream out(path);
  require(bool(out), "cannot write " + path.string());
  out << "month,date,symbol,y";
  for (const auto& [name, values] : predictions.columns) out << ',' << name;
  out << '\n' << std::setprecision(10);
  for (std::size_t i = 0; i < predictions.sample.size(); ++i) {
    const Sample& s = samples[predictions.sample[i]];
    out << predictions.month[i] << ',' << s.date << ',' << s.symbol << ',' << s.y;
    for (const auto& [name, values] : predictions.columns) out << ',' << values[i];
    out << '\n';
  }
}

void write_metrics_header(std::ostream& out, const ScoreOptions& options, std::size_t months, std::size_t rows) {
  out << "{\n  \"target\": \"" << options.load.target << "\",\n  \"placebo_seed\": ";
  if (options.load.placebo_seed) {
    out << *options.load.placebo_seed;
  } else {
    out << "null";
  }
  out << ",\n  \"families\": [";
  for (std::size_t f = 0; f < options.load.families.size(); ++f) {
    out << (f ? ", " : "") << "\"" << options.load.families[f].name << "\"";
  }
  out << "],\n  \"test_months\": " << months << ",\n  \"rows\": " << rows << ",\n  \"seeds\": " << options.seeds
      << ",\n  \"max_rounds\": " << options.max_rounds << ",\n  \"bootstrap\": {\"draws\": " << options.draws
      << ", \"unit\": \"test_month\", \"seed\": " << kBootstrapSeed << "},\n";
}

}  // namespace

ScoreReport run_score(const ScoreOptions& options) {
  require(options.threads >= 1 && options.threads <= 4, "threads must be between 1 and 4");
  require(options.seeds >= 1 && options.max_rounds >= 1 && options.patience >= 1 && options.draws >= 1,
          "seeds, rounds, patience and draws must be positive");
  const bool variance = options.load.target == "next_var";
  std::vector<Sample> samples = load_samples(options.load);
  if (variance) {
    // Rows without finite HAR or EWMA terms are dropped for every model, so all models share rows.
    std::erase_if(samples, [](const Sample& s) {
      for (std::size_t k = 0; k < kHarTerms; ++k) {
        if (!std::isfinite(s.x[s.base_count - kHarTerms + k])) return true;
      }
      return !std::isfinite(s.ewma);
    });
  }
  require(!samples.empty(), "no samples for target " + options.load.target);
  const bool has_family = !options.load.families.empty();

  std::vector<std::string> months_used;
  const Predictions predictions = run_folds(samples, options, has_family, variance, months_used);
  require(!predictions.sample.empty(), "no evaluated folds for target " + options.load.target);
  std::vector<std::string> symbols_of_rows;
  symbols_of_rows.reserve(predictions.sample.size());
  for (const std::size_t i : predictions.sample) symbols_of_rows.push_back(samples[i].symbol);
  const std::size_t months = months_used.size();

  fs::create_directories(options.out);
  write_predictions(options.out / "predictions.csv", samples, predictions);

  const auto obs_of = [&](const std::string& name) {
    return observations(samples, predictions, predictions.columns.at(name));
  };
  const auto bootstrap = [&](const MonthlySeries& ref, const MonthlySeries& cand) {
    return paired_bootstrap(ref, cand, options.draws, kBootstrapSeed);
  };

  ScoreReport report;
  report.has_family = has_family;
  report.rows = predictions.sample.size();
  report.folds = months;
  std::ofstream metrics(options.out / "metrics.json");
  require(bool(metrics), "cannot write metrics.json");
  write_metrics_header(metrics, options, months, report.rows);

  if (!variance) {
    const auto baseline = obs_of("baseline");
    const auto rate = obs_of("base_rate");
    metrics << "  \"models\": {\n    \"baseline\": ";
    write_model(metrics, baseline, months, symbols_of_rows);
    if (has_family) {
      metrics << ",\n    \"baseline_plus_family\": ";
      write_model(metrics, obs_of("baseline_plus_family"), months, symbols_of_rows);
    }
    metrics << ",\n    \"base_rate\": ";
    write_model(metrics, rate, months, symbols_of_rows);
    metrics << "\n  },\n  \"difference\": {\n";
    const MonthlySeries baseline_series = summarize(baseline, months, true);
    if (has_family) {
      const MonthlySeries family_series = summarize(obs_of("baseline_plus_family"), months, true);
      report.family_vs_baseline = bootstrap(baseline_series, family_series);
      metrics << "    \"family_vs_baseline\": ";
      write_difference(metrics, report.family_vs_baseline, true);
      metrics << ",\n";
    }
    report.baseline_vs_base_rate = bootstrap(summarize(rate, months, true), baseline_series);
    metrics << "    \"baseline_vs_base_rate\": ";
    write_difference(metrics, report.baseline_vs_base_rate, true);
    metrics << "\n  }\n}\n";
    return report;
  }

  const std::string model = has_family ? "baseline_plus_family" : "baseline";
  const auto har = obs_of("har");
  const auto ewma = obs_of("ewma");
  const auto model_obs = obs_of(model);
  const MonthlySeries model_series = summarize(model_obs, months, false);
  metrics << "  \"model\": \"" << model << "\",\n  \"qlike\": {\"baseline\": " << json_number(mean_qlike(obs_of("baseline")));
  if (has_family) {
    metrics << ", \"baseline_plus_family\": " << json_number(mean_qlike(obs_of("baseline_plus_family")));
  }
  metrics << ", \"har\": " << json_number(mean_qlike(har)) << ", \"ewma\": " << json_number(mean_qlike(ewma))
          << "},\n  \"difference\": {\n";
  if (has_family) {
    report.family_vs_baseline = bootstrap(summarize(obs_of("baseline"), months, false),
                                          summarize(obs_of("baseline_plus_family"), months, false));
    metrics << "    \"family_vs_baseline\": ";
    write_difference(metrics, report.family_vs_baseline, false);
    metrics << ",\n";
  }
  report.model_vs_har = bootstrap(summarize(har, months, false), model_series);
  metrics << "    \"model_vs_har\": ";
  write_difference(metrics, report.model_vs_har, false);
  metrics << ",\n";
  report.model_vs_ewma = bootstrap(summarize(ewma, months, false), model_series);
  metrics << "    \"model_vs_ewma\": ";
  write_difference(metrics, report.model_vs_ewma, false);
  metrics << "\n  }\n}\n";
  return report;
}

}  // namespace factor
