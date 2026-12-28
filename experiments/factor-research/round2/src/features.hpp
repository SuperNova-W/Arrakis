// Features known by 17:00 New York on session t, and the next-session label.
#pragma once

#include <string>
#include <vector>

#include "data.hpp"

namespace round2 {

struct Feature {
  std::string name;
  std::string group;
  int sign{};  // +1: the forecast may only rise with this input; 0: unconstrained
};

struct Row {
  Day date{};
  Day next{};           // session in which the label resolves
  std::size_t asset{};
  std::vector<double> x;
  double next_return{};
  double target{};      // next_return / trailing volatility, clipped to +/-4
  bool up{};
  bool next_is_etf{};   // the label is the ETF's own return
  bool next_ex{};       // the next session is a known ex-dividend date
  double dividend_load{};  // expected dividend of the next session / trailing volatility; 0 on other days
};

struct Dataset {
  std::vector<Feature> features;
  std::vector<Row> rows;  // sorted by date, then asset
};

// Threshold signal (mean over ranges 0.0% .. 2.5%) and calendar signal of a 60/40 portfolio.
struct Rebalancing {
  Series threshold, calendar;
};
Rebalancing rebalancing_signals(const std::vector<Day>& dates, const Series& equity, const Series& bond);

// Position of a session inside its month, from the rule-based calendar: 1 = first / 1 = last.
int sessions_from_month_start(Day session);
int sessions_to_month_end(Day session);
Day next_rule_session(Day after);
bool is_known_ex_date(const Market& market, std::size_t asset, Day session);
// Expected dividend of the next session as a share of the price, known on session k. 0 when there is none.
double expected_dividend(const Market& market, std::size_t asset, std::size_t k);

// `with_labels` false also returns the newest session, which has no label yet.
Dataset build_dataset(const Market& market, bool with_labels = true);

}  // namespace round2
