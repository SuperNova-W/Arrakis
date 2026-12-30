// Unit tests, a lookahead test on the real data, and planted-signal and pure-noise controls.
#include <cmath>
#include <iostream>
#include <random>

#include "common.hpp"
#include "evaluate.hpp"

namespace {
using namespace round2;
using factor_events::make_day;
int failures = 0;

void expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::cout << "FAIL " << what << '\n';
  }
}
void near(double a, double b, double tolerance, const std::string& what) {
  expect(std::abs(a - b) <= tolerance, what + ": " + std::to_string(a) + " vs " + std::to_string(b));
}
bool same(double a, double b) { return (std::isnan(a) && std::isnan(b)) || a == b; }

void test_bond_and_rebalancing() {
  near(par_bond_return(5, 5, 10), 0.05 / 252, 1e-12, "unchanged yield earns the carry");
  near(par_bond_return(5, 5.01, 10) - 0.05 / 252, -0.000779, 2e-6, "one basis point costs the duration");
  // Paper footnote 8: equity +10%, bonds flat, so the 60% weight becomes 66/106.
  const std::vector<Day> dates{make_day(2015, 6, 10), make_day(2015, 6, 11), make_day(2015, 6, 30), make_day(2015, 7, 1)};
  const auto s = rebalancing_signals(dates, {0.10, 0.0, 0.01, 0.0}, {0, 0, 0, 0});
  const double jump = 66.0 / 106 - 0.6;
  near(s.calendar[0], jump, 1e-12, "calendar signal after the jump");
  near(s.threshold[0], jump, 1e-12, "every range sees the jump");
  near(s.threshold[1], 3.0 / 26 * jump, 1e-12, "only the 2.3% to 2.5% ranges still hold it");
  near(s.calendar[1], jump, 1e-12, "calendar signal drifts inside the month");
  expect(s.calendar[2] > jump, "month-end signal is read before rebalancing");
  near(s.calendar[3], 0, 1e-12, "calendar portfolio is reset for the new month");
}

void test_calendar(const Market& market) {
  expect(sessions_from_month_start(make_day(2022, 1, 3)) == 1, "3 Jan 2022 is the first session");
  expect(sessions_to_month_end(make_day(2022, 4, 29)) == 1, "29 Apr 2022 is the last session");
  expect(sessions_to_month_end(make_day(2022, 4, 14)) == 11, "Good Friday 2022 is not counted");
  expect(next_rule_session(make_day(1997, 1, 17)) == make_day(1997, 1, 20), "NYSE traded on MLK day in 1997");
  expect(next_rule_session(make_day(1998, 1, 16)) == make_day(1998, 1, 20), "NYSE closed on MLK day in 1998");
  expect(is_known_ex_date(market, kHyg, make_day(2022, 3, 1)), "HYG ex-date");
  expect(!is_known_ex_date(market, kHyg, make_day(2022, 1, 3)), "no HYG ex-date in January");
  expect(is_known_ex_date(market, kSpy, make_day(2022, 6, 17)), "SPY ex-date");
  expect(is_known_ex_date(market, 8, make_day(2022, 6, 21)), "XLU ex-date from the issuer");
  expect(is_known_ex_date(market, 8, make_day(2017, 3, 17)), "XLU ex-date on a Friday in 2017");
  expect(is_known_ex_date(market, kQqq, make_day(2022, 6, 21)), "QQQ ex-date after a holiday");
  const auto at = [&](Day d) { return static_cast<std::size_t>(std::find(market.dates.begin(), market.dates.end(), d) - market.dates.begin()); };
  // XLU paid 0.4749, 0.4405, 0.3866 and 0.5112 before 21 Dec 2018; the adjusted price is half the traded one.
  near(expected_dividend(market, 8, at(make_day(2018, 12, 20))), (0.474923 + 0.440479 + 0.386647 + 0.511214) / 8 / market.close[8][at(make_day(2018, 12, 20))], 1e-12, "XLU expected dividend uses past amounts only");
  near(expected_dividend(market, 8, at(make_day(2018, 12, 19))), 0, 0, "no dividend on an ordinary day");
    // The rule-based next session must match the real one except around unscheduled closures.
  std::size_t wrong = 0;
  for (std::size_t k = 0; k + 1 < market.dates.size(); ++k) wrong += next_rule_session(market.dates[k]) != market.dates[k + 1];
  expect(wrong <= 7, "unscheduled closures: " + std::to_string(wrong));
}

// Every feature on or before a cut must be identical when later data does not exist.
void test_no_lookahead(const Market& market, const Dataset& full) {
  for (const Day cut : {make_day(1999, 3, 17), make_day(2008, 10, 10), make_day(2016, 12, 30), make_day(2018, 8, 31),
                        make_day(2020, 3, 16), make_day(2021, 11, 30)}) {
    const Dataset part = build_dataset(truncate(market, cut), false);
    std::size_t checked = 0, different = 0, i = 0;
    for (const Row& row : part.rows) {
      while (i < full.rows.size() && (full.rows[i].date < row.date || (full.rows[i].date == row.date && full.rows[i].asset < row.asset))) ++i;
      if (i == full.rows.size() || full.rows[i].date != row.date || full.rows[i].asset != row.asset) continue;
      ++checked;
      for (std::size_t j = 0; j < row.x.size(); ++j) different += !same(row.x[j], full.rows[i].x[j]);
    }
    expect(checked > 20000, "lookahead test covers rows");
    expect(different == 0, "features changed when the future was removed: " + std::to_string(different));
  }
}

// The same test from the raw files, so the loader itself is covered.
void test_loader_cut(const Market& market) {
  const Day cut = make_day(2019, 5, 31);
  const Market early = load_market("backend/data/factors/round2/raw", "backend/data/history", cut);
  const Market expected = truncate(market, cut);
  expect(early.dates == expected.dates, "loader stops at the cut");
  bool equal = true;
  for (std::size_t a = 0; a < kAssets; ++a) {
    for (std::size_t k = 0; k < early.dates.size(); ++k) equal = equal && same(early.ret[a][k], expected.ret[a][k]);
  }
  for (std::size_t k = 0; k < early.dates.size(); ++k) {
    equal = equal && same(early.vix[k], expected.vix[k]) && same(early.y10[k], expected.y10[k]) && same(early.baa[k], expected.baa[k]);
  }
  expect(equal, "loader values do not depend on later rows");
}

void test_labels(const Market& market, const Dataset& data) {
  std::map<Day, std::size_t> position;
  for (std::size_t k = 0; k < market.dates.size(); ++k) position[market.dates[k]] = k;
  bool ok = true;
  for (const Row& row : data.rows) {
    const std::size_t k = position.at(row.date);
    ok = ok && row.next == market.dates[k + 1] && row.next_return == market.ret[row.asset][k + 1] && row.up == (row.next_return > 0);
  }
  expect(ok, "labels are the next session's return");
}

void test_base_rate_scores_half() {
  Dataset data;
  data.features = {{"x", "common", 0}};
  YearResult year{2000, 0, {}};
  std::mt19937 rng(1);
  for (std::size_t i = 0; i < 400; ++i) {
    Row row;
    row.date = make_day(2000, 1, 3) + std::chrono::days{static_cast<int>(i % 300)};
    row.asset = i % 2;
    row.up = rng() % 10 < (i % 2 ? 8U : 3U);
    data.rows.push_back(row);
    year.forecasts.push_back({i, i % 2 ? 0.8 : 0.3, i % 2 ? 0.8 : 0.3, 0});
  }
  const auto e = evaluate(data, {year}, [](const Row&) { return true; });
  near(e.within_auc, 0.5, 1e-12, "a constant forecast per asset has within-year AUC 0.5");
  near(e.gain.estimate, 0, 1e-15, "identical forecasts have no gain");
}

// Replaces every return with noise, optionally adding a small effect of one real feature.
Dataset synthetic(const Dataset& real, unsigned seed, double strength) {
  Dataset data = real;
  std::erase_if(data.rows, [](const Row& r) { return year_of(r.date) > 2006; });
  std::mt19937 rng(seed);
  std::normal_distribution<double> normal;
  std::size_t signal = 0;
  while (data.features[signal].name != "own_1") ++signal;
  Day day{};
  double common = 0;
  for (Row& row : data.rows) {
    if (row.date != day) {
      day = row.date;
      common = normal(rng);
    }
    const double x = std::isfinite(row.x[signal]) ? std::clamp(row.x[signal], -2.0, 2.0) : 0;
    row.target = std::clamp(0.03 + strength * x + 0.7 * common + 0.7 * normal(rng), -4.0, 4.0);
    row.up = row.target > 0;
  }
  return data;
}

void test_controls(const Dataset& real) {
  const auto score = [](const Dataset& data) {
    const auto columns = columns_for(data, {"own_price"});
    ModelOptions options;
    options.seeds = 2;
    std::vector<YearResult> years;
    for (int year = 2004; year <= 2006; ++year) years.push_back(forecast_year(data, columns, year, options));
    return evaluate(data, years, [](const Row&) { return true; });
  };
  const auto planted = score(synthetic(real, 1, 0.12));
  expect(planted.gain.p_one_sided < 0.05 && planted.within_auc > 0.52, "planted signal is found, p " + std::to_string(planted.gain.p_one_sided));
  int false_positives = 0;
  double auc = 0;
  for (unsigned seed = 10; seed < 30; ++seed) {
    const auto e = score(synthetic(real, seed, 0));
    false_positives += e.gain.p_one_sided < 0.05;
    auc += e.within_auc / 20;
  }
  std::cout << "noise control: " << false_positives << " of 20 below 0.05, mean AUC " << auc << '\n';
  expect(false_positives <= 3, "noise is rarely called a signal");
  near(auc, 0.5, 0.01, "noise AUC is centred on 0.5");
}

}  // namespace

int main() {
  try {
    fs::path root = fs::current_path();
    while (!fs::exists(root / "backend/config/etf_universe.json") && root != root.parent_path()) root = root.parent_path();
    fs::current_path(root);
    const Market market = load_market("backend/data/factors/round2/raw", "backend/data/history", make_day(2022, 12, 30));
    const Dataset data = build_dataset(market);
    test_bond_and_rebalancing();
    test_calendar(market);
    test_labels(market, data);
    test_no_lookahead(market, data);
    test_loader_cut(market);
    test_base_rate_scores_half();
    test_controls(data);
  } catch (const std::exception& error) {
    std::cout << "ERROR " << error.what() << '\n';
    return 1;
  }
  std::cout << (failures ? "round 2 tests FAILED\n" : "all round 2 tests passed\n");
  return failures ? 1 : 0;
}
