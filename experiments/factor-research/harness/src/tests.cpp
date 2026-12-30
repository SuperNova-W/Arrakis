#include "tests.hpp"

#include "baseline.hpp"
#include "common.hpp"
#include "folds.hpp"
#include "holm.hpp"
#include "join.hpp"
#include "json.hpp"
#include "score.hpp"
#include "stats.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>

namespace factor {
namespace {

using namespace std::chrono;

int failures = 0;

void expect(bool ok, const std::string& message) {
  if (!ok) throw std::runtime_error(message);
}

void expect_near(double actual, double expected, const std::string& what) {
  expect(std::abs(actual - expected) < 1e-9,
         what + ": expected " + std::to_string(expected) + ", got " + std::to_string(actual));
}

void expect_throws(const std::function<void()>& body, const std::string& what) {
  bool threw = false;
  try {
    body();
  } catch (const std::exception&) {
    threw = true;
  }
  expect(threw, what + " should be refused");
}

void run(const std::string& name, const std::function<void()>& body) {
  try {
    body();
    std::cout << "PASS " << name << '\n';
  } catch (const std::exception& e) {
    ++failures;
    std::cout << "FAIL " << name << ": " << e.what() << '\n';
  }
}

fs::path scratch(const std::string& name) {
  const fs::path dir = fs::temp_directory_path() / ("arrakis-factor-harness-" + name);
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

void write_text(const fs::path& path, const std::string& text) {
  std::ofstream out(path);
  out << text;
}

sys_days parse_iso(const std::string& text) {
  return sys_days{year{std::stoi(text.substr(0, 4))} / month{static_cast<unsigned>(std::stoi(text.substr(5, 2)))} /
                  day{static_cast<unsigned>(std::stoi(text.substr(8, 2)))}};
}

std::string format_iso(sys_days day_value) {
  const year_month_day ymd{day_value};
  char text[16];
  std::snprintf(text, sizeof(text), "%04d-%02u-%02u", int(ymd.year()), unsigned(ymd.month()), unsigned(ymd.day()));
  return text;
}

// Monday to Friday between two ISO dates, inclusive.
std::vector<std::string> weekdays(const std::string& first, const std::string& last) {
  std::vector<std::string> out;
  for (sys_days d = parse_iso(first); d <= parse_iso(last); d += days{1}) {
    const weekday wd{d};
    if (wd != Saturday && wd != Sunday) out.push_back(format_iso(d));
  }
  return out;
}

std::string dictionary_text(const std::string& rows) {
  return "feature\tfamily\tdefinition\tsource\tpublication_rule\tvintage_status\tfirst_date\tprior_direction\t"
         "rationale\n" +
         rows;
}

const std::string kOriginalRow = "z\tfam\tdefinition\tsource\trule\toriginal\t2020-01-01\tnone\trationale\n";

struct Fixture {
  std::string panel;
  std::string labels;
  std::string family;
  std::string dictionary = dictionary_text(kOriginalRow);
};

LoadOptions write_fixture(const fs::path& dir, const Fixture& fixture) {
  write_text(dir / "panel.csv", fixture.panel);
  write_text(dir / "labels.csv", fixture.labels);
  write_text(dir / "family.csv", fixture.family);
  write_text(dir / "dictionary.tsv", fixture.dictionary);
  LoadOptions options;
  options.panel = dir / "panel.csv";
  options.labels = dir / "labels.csv";
  options.target = "next_close_up";
  options.families = {FamilyInput{"fam", dir / "family.csv", dir / "dictionary.tsv"}};
  return options;
}

const std::string kLabelHeader = "session_date,symbol,next_close_up,next_close_up_resolve\n";

// A small panel and labels for SPY and XLC on two sessions.
Fixture join_fixture() {
  Fixture f;
  f.panel = "session_date,symbol,x\n2020-01-02,SPY,1\n2020-01-02,XLC,2\n2020-01-03,SPY,3\n2020-01-03,XLC,4\n";
  f.labels = kLabelHeader + "2020-01-02,SPY,1,2020-01-03\n2020-01-02,XLC,0,2020-01-03\n" +
             "2020-01-03,SPY,1,2020-01-06\n2020-01-03,XLC,0,2020-01-06\n";
  f.family = "session_date,symbol,z\n2020-01-02,*,7\n2020-01-02,XLC,8\n2020-01-03,*,9\n2020-01-03,XLC,\n";
  return f;
}

// Weekday samples whose labels resolve `horizon` sessions later.
std::vector<Sample> daily_samples(const std::string& first, const std::string& last, std::size_t horizon) {
  const auto sessions = weekdays(first, last);
  std::vector<Sample> out;
  for (std::size_t i = 0; i + horizon < sessions.size(); ++i) {
    Sample s;
    s.date = sessions[i];
    s.symbol = "SPY";
    s.x = {0.0};
    s.base_count = 1;
    s.resolve = sessions[i + horizon];
    out.push_back(s);
  }
  return out;
}

Bar bar(const std::string& date, double close) {
  return Bar{date, close, close + 1, close - 1, close + 1, 1000};
}

void write_synthetic(const fs::path& dir, bool planted, bool variance, std::uint32_t seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> normal(0, 1);
  std::uniform_real_distribution<double> uniform(0, 1);
  const auto all = weekdays("2016-07-01", "2022-12-30");
  const std::vector<std::string> symbols{"XLK", "XLF", "SPY"};
  std::string baseline = "session_date,symbol,b1,b2\n";
  std::string family = "session_date,symbol,f1\n";
  std::string labels = variance ? "session_date,symbol,next_var,next_var_resolve\n"
                                : "session_date,symbol,next_close_up,next_close_up_resolve\n";
  for (std::size_t i = 0; i + 1 < all.size(); ++i) {
    for (const auto& symbol : symbols) {
      const std::string key = all[i] + "," + symbol;
      baseline += key + "," + std::to_string(normal(rng)) + "," + std::to_string(normal(rng)) + "\n";
      if (variance) {
        const double v = 1e-4 * std::exp(0.5 * normal(rng));
        family += key + "," + std::to_string(normal(rng)) + "\n";
        labels += key + "," + std::to_string(v) + "," + all[i + 1] + "\n";
        continue;
      }
      const bool up = uniform(rng) < 0.5;
      const double signal = planted ? (up ? 0.8 : -0.8) : 0.0;
      family += key + "," + std::to_string(signal + normal(rng)) + "\n";
      labels += key + "," + (up ? "1" : "0") + "," + all[i + 1] + "\n";
    }
  }
  write_text(dir / "baseline.csv", baseline);
  write_text(dir / "family.csv", family);
  write_text(dir / "labels.csv", labels);
  write_text(dir / "dictionary.tsv", dictionary_text("f1\tsyn\tdefinition\tsource\trule\toriginal\t2016-07-01\tnone\tr\n"));
}

ScoreOptions synthetic_options(const fs::path& dir, const std::string& target, int max_rounds) {
  ScoreOptions options;
  options.load.panel = dir / "baseline.csv";
  options.load.labels = dir / "labels.csv";
  options.load.target = target;
  options.load.families = {FamilyInput{"syn", dir / "family.csv", dir / "dictionary.tsv"}};
  options.out = dir / "out";
  options.seeds = 1;
  options.threads = 1;
  options.max_rounds = max_rounds;
  options.patience = 5;
  return options;
}

void test_auc_and_log_loss() {
  expect_near(auc({0, 1, 0, 1}, {0.1, 0.5, 0.5, 0.9}), 0.875, "AUC with a tie");
  expect_near(auc({0, 0, 1, 1}, {0.1, 0.4, 0.6, 0.9}), 1.0, "perfect ranking");
  expect_near(auc({1, 1}, {0.2, 0.3}), 0.5, "single class");
  const double expected = (-std::log(0.9) - std::log(0.6) - std::log(0.6) - std::log(0.9)) / 4;
  expect_near(log_loss({0, 0, 1, 1}, {0.1, 0.4, 0.6, 0.9}), expected, "hand log loss");
  const Metrics m = classification_metrics({0, 0, 1, 1}, {0.1, 0.4, 0.6, 0.9});
  expect_near(m.balanced_accuracy, 1.0, "balanced accuracy at 0.5");
  expect_near(m.brier, 0.085, "Brier score");
  const CalibrationBins bins = calibration_bins({0, 1, 1}, {0.05, 0.95, 1.0});
  expect(bins[0].n == 1 && bins[9].n == 2 && bins[9].rate == 1.0, "calibration bins at the edges");
}

void test_pooled_statistics_match_multisets() {
  const std::vector<Obs> obs{{0, 1, 0.9}, {0, 0, 0.2}, {1, 1, 0.5}, {1, 0, 0.5}, {1, 0, 0.1},
                             {2, 1, 0.2}, {2, 0, 0.9}};
  const MonthlySeries series = summarize(obs, 3, true);
  const std::vector<double> weights{2, 0, 1};
  const std::vector<double> y{1, 0, 1, 0, 1, 0};
  const std::vector<double> p{0.9, 0.2, 0.9, 0.2, 0.2, 0.9};
  expect_near(pooled_auc(series, weights), auc(y, p), "pooled AUC on a resampled multiset");
  expect_near(pooled_loss(series, weights), log_loss(y, p), "pooled log loss on a resampled multiset");
  const std::vector<double> ones(3, 1.0);
  expect_near(pooled_auc(series, ones), auc({1, 0, 1, 0, 0, 1, 0}, {0.9, 0.2, 0.5, 0.5, 0.1, 0.2, 0.9}), "pooled AUC with unit weights");
}

void test_holm() {
  const auto adjusted = holm_adjust({0.01, 0.04, 0.03});
  expect_near(adjusted[0], 0.03, "Holm smallest");
  expect_near(adjusted[1], 0.06, "Holm middle");
  expect_near(adjusted[2], 0.06, "Holm largest");
  const auto capped = holm_adjust({0.5, 0.6});
  expect_near(capped[0], 1.0, "Holm cap at one");
  expect_near(capped[1], 1.0, "Holm cap at one, second");
}

void test_least_squares() {
  std::vector<std::vector<double>> x;
  std::vector<double> y;
  for (const auto& [x1, x2] : std::vector<std::pair<double, double>>{{0, 0}, {1, 0}, {0, 1}, {1, 1}, {2, 3}, {3, 1}}) {
    x.push_back({1.0, x1, x2});
    y.push_back(1 + 2 * x1 - x2);
  }
  const auto beta = least_squares(x, y);
  expect_near(beta[0], 1, "intercept");
  expect_near(beta[1], 2, "slope on x1");
  expect_near(beta[2], -1, "slope on x2");
}

void test_qlike_and_json() {
  expect_near(qlike(2, 2), 0, "QLIKE at the truth");
  expect_near(qlike(4, 2), 1 - std::log(2.0), "QLIKE at factor two");
  const Json root = parse_json(R"({"a": {"b": [1, 2.5]}, "c": true, "d": null, "e": "x"})");
  expect_near(root.find("a")->find("b")->items[1].as_number(), 2.5, "JSON nested number");
  expect(root.find("missing") == nullptr, "JSON missing key");
}

void test_purge_boundaries() {
  expect(add_months("2019-01", -6) == "2018-07" && add_months("2020-03", -6) == "2019-09" &&
             add_months("2022-12", 1) == "2023-01",
         "month arithmetic");
  expect(test_months().size() == 48 && test_months().front() == "2019-01" && test_months().back() == "2022-12",
         "test months");
  const std::string first = "2020-03-02";
  expect(!is_candidate({"2020-02-28", "SPY", {}, 0, 0, "2020-03-02"}, first), "1-session label resolving on D");
  expect(is_candidate({"2020-02-27", "SPY", {}, 0, 0, "2020-02-28"}, first), "1-session label resolved before D");
  expect(!is_candidate({"2020-02-03", "SPY", {}, 0, 0, "2020-03-02"}, first), "20-session label resolving on D");
  expect(is_candidate({"2020-01-31", "SPY", {}, 0, 0, "2020-02-28"}, first), "20-session label resolved before D");

  for (const std::size_t horizon : {std::size_t{1}, std::size_t{20}}) {
    const auto samples = daily_samples("2018-06-01", "2020-04-30", horizon);
    const auto fold = make_fold(samples, "2020-03");
    expect(fold.has_value(), "fold exists for horizon " + std::to_string(horizon));
    expect(fold->first_date == first && fold->valid_start == "2019-09-01", "fold dates");
    for (const std::size_t i : fold->fit) {
      expect(samples[i].date < fold->valid_start && samples[i].resolve < fold->valid_start, "fit purge");
    }
    for (const std::size_t i : fold->valid) {
      expect(samples[i].date >= fold->valid_start && samples[i].resolve < first, "validation purge");
    }
    for (const std::size_t i : fold->test) expect(samples[i].date.substr(0, 7) == "2020-03", "test month");
  }
}

void test_join_family_with_both_row_types() {
  const fs::path dir = scratch("join");
  const auto samples = load_samples(write_fixture(dir, join_fixture()));
  expect(samples.size() == 4, "four joined samples");
  expect_near(samples[0].x.back(), 7, "SPY 01-02 takes the market row");
  expect_near(samples[1].x.back(), 8, "XLC 01-02 keeps its own value");
  expect_near(samples[2].x.back(), 9, "SPY 01-03 takes the market row");
  expect_near(samples[3].x.back(), 9, "XLC 01-03 fills an empty cell from the market row");
  expect(samples[0].x.size() == 2 && samples[0].base_count == 1, "baseline and family columns");
}

void test_revised_columns_dropped() {
  const fs::path dir = scratch("revised");
  Fixture f = join_fixture();
  f.family = "session_date,symbol,z,zr,zf\n2020-01-02,*,7,1,2\n2020-01-03,*,9,1,2\n";
  f.dictionary = dictionary_text(kOriginalRow +
                                 "zr\tfam\td\ts\tr\trevised\t2020-01-01\tnone\tr\n"
                                 "zf\tfam\td\ts\tr\trevised for FRED shock input\t2020-01-01\tnone\tr\n");
  const LoadOptions options = write_fixture(dir, f);
  const auto revised = revised_features(options.families[0].dictionary);
  expect(revised.size() == 2, "two revised features listed");
  const auto samples = load_samples(options);
  expect(samples[0].x.size() == 2 && samples[0].x.back() == 7, "only the original family column is joined");
}

void test_late_dates_refused() {
  const std::string late_panel = "session_date,symbol,x\n2023-01-03,SPY,1\n";
  const std::string late_label = "session_date,symbol,next_close_up,next_close_up_resolve\n2023-01-03,SPY,1,2023-01-04\n";
  const std::string late_resolve = "session_date,symbol,next_close_up,next_close_up_resolve\n2022-12-29,SPY,1,2023-01-03\n";
  const std::string late_family = "session_date,symbol,z\n2023-01-03,SPY,1\n";
  Fixture ok = join_fixture();
  Fixture a = ok;
  a.panel = late_panel;
  Fixture b = ok;
  b.labels = late_label;
  Fixture c = ok;
  c.labels = late_resolve;
  Fixture d = ok;
  d.family = late_family;
  const fs::path dir = scratch("late");
  expect_throws([&] { load_samples(write_fixture(dir, a)); }, "late panel row");
  expect_throws([&] { load_samples(write_fixture(dir, b)); }, "late label session");
  expect_throws([&] { load_samples(write_fixture(dir, c)); }, "late label resolution");
  expect_throws([&] { load_samples(write_fixture(dir, d)); }, "late family row");
}

void test_late_starting_symbol_labels() {
  const auto sessions = weekdays("2020-01-02", "2020-02-28");
  std::map<std::string, std::vector<Bar>> all;
  for (std::size_t i = 0; i < 25; ++i) all["SPY"].push_back(bar(sessions[i], 100 + static_cast<double>(i)));
  for (std::size_t i = 5; i < 25; ++i) all["XLC"].push_back(bar(sessions[i], 100 + static_cast<double>(i)));
  const auto labels = make_labels(all);
  const auto first = std::find_if(labels.begin(), labels.end(), [](const Label& l) { return l.symbol == "XLC"; });
  expect(first != labels.end() && first->date == sessions[5], "first XLC label is its own first session");
  expect(first->resolved.at("next_close_up") == sessions[6], "next XLC session resolves the 1-session label");
  expect(first->resolved.at("fwd5_up") == sessions[10], "five XLC sessions ahead");
  expect(first->y.at("next_close_up") == 1, "direction from XLC's own bars");
}

void test_placebo_shift_keeps_blocks() {
  FieldRows rows;
  std::vector<std::string> dates;
  for (std::size_t i = 0; i < 130; ++i) {
    char text[16];
    std::snprintf(text, sizeof(text), "2020-%02zu-%02zu", i / 28 + 1, i % 28 + 1);
    dates.push_back(text);
  }
  for (std::size_t i = 0; i < dates.size(); ++i) {
    for (const std::string symbol : {"*", "XLC"}) {
      rows[{dates[i], symbol}] = {dates[i], symbol, std::to_string(i)};
    }
  }
  const FieldRows shifted = shift_family_rows(rows, 7);
  const auto value = [&](std::size_t i, const std::string& symbol) {
    return std::stod(shifted.at({dates[i], symbol})[2]);
  };
  for (std::size_t i = 1; i < 63; ++i) expect_near(value(i, "XLC") - value(i - 1, "XLC"), 1, "block contiguity");
  expect(std::fmod(value(0, "XLC"), 63) == 0, "block starts at a block boundary");
  for (std::size_t i = 126; i < 130; ++i) expect_near(value(i, "XLC"), static_cast<double>(i), "partial block stays");
  for (std::size_t i = 0; i < 130; ++i) expect_near(value(i, "*"), value(i, "XLC"), "one permutation per family");
}

void test_planted_signal_detected() {
  const fs::path dir = scratch("planted");
  write_synthetic(dir, true, false, 11);
  ScoreOptions options = synthetic_options(dir, "next_close_up", 60);
  const ScoreReport report = run_score(options);
  expect(report.family_vs_baseline.loss_improvement.estimate > 0, "planted family improves log loss");
  expect(report.family_vs_baseline.loss_improvement.p_one_sided < 0.05, "planted signal p < 0.05");
}

void test_noise_false_positives() {
  int below = 0;
  for (std::uint32_t seed = 1; seed <= 20; ++seed) {
    const fs::path dir = scratch("noise-" + std::to_string(seed));
    write_synthetic(dir, false, false, 100 + seed);
    const ScoreReport report = run_score(synthetic_options(dir, "next_close_up", 10));
    if (report.family_vs_baseline.loss_improvement.p_one_sided < 0.05) ++below;
  }
  std::cout << "pure-noise runs with p < 0.05: " << below << " of 20\n";
  expect(below <= 4, "pure-noise family below 0.05 in " + std::to_string(below) + " of 20 runs");
}

void test_variance_path_runs() {
  const fs::path dir = scratch("variance");
  write_synthetic(dir, false, true, 5);
  const ScoreReport report = run_score(synthetic_options(dir, "next_var", 20));
  expect(std::isfinite(report.model_vs_har.loss_improvement.estimate), "model vs HAR QLIKE");
  expect(std::isfinite(report.model_vs_ewma.loss_improvement.estimate), "model vs EWMA QLIKE");
  expect(report.rows > 0 && report.folds > 0, "variance rows scored");
}

void test_holm_file_reader() {
  const fs::path dir = scratch("holm");
  const auto make = [&](const std::string& name, const std::string& target, double p) {
    const fs::path path = dir / name;
    write_text(path, "{\"target\": \"" + target + "\", \"difference\": {\"family_vs_baseline\": {\"log_loss_improvement\": "
                     "{\"estimate\": 0.01, \"ci95\": [0.001, 0.02], \"p_one_sided\": " + std::to_string(p) +
                     "}, \"auc_difference\": {\"estimate\": 0.02, \"ci95\": [0, 0.04], \"p_one_sided\": 0.1}}}}");
    return path;
  };
  expect(run_holm({make("a.json", "next_close_up", 0.01), make("b.json", "fwd5_up", 0.04)}) == 0,
         "holm reads two files");
}

}  // namespace

int run_tests() {
  run("AUC with ties, log loss and calibration", test_auc_and_log_loss);
  run("pooled AUC and log loss equal the resampled multiset", test_pooled_statistics_match_multisets);
  run("Holm adjustment on a known example", test_holm);
  run("OLS recovers a known system", test_least_squares);
  run("QLIKE, JSON parser", test_qlike_and_json);
  run("purge at 1- and 20-session boundaries", test_purge_boundaries);
  run("family join with market and ETF rows", test_join_family_with_both_row_types);
  run("revised columns are dropped", test_revised_columns_dropped);
  run("dates after the cutoff are refused", test_late_dates_refused);
  run("late-starting symbol labels are dated correctly", test_late_starting_symbol_labels);
  run("placebo shift keeps 63-session blocks", test_placebo_shift_keeps_blocks);
  run("planted signal gives p < 0.05", test_planted_signal_detected);
  run("pure noise over 20 seeds: at most 4 below 0.05", test_noise_false_positives);
  run("variance path runs end to end", test_variance_path_runs);
  run("Holm reads metrics files", test_holm_file_reader);
  std::cout << (failures == 0 ? "all factor harness tests passed\n" : "factor harness tests FAILED\n");
  return failures == 0 ? 0 : 1;
}

}  // namespace factor
