#include "features.hpp"

#include <algorithm>
#include <cmath>

#include "common.hpp"

namespace round2 {
namespace {

using namespace std::chrono;
constexpr std::size_t kVolWindow = 21;
constexpr std::size_t kBetaWindow = 126;
constexpr double kClip = 4.0;

bool rule_session(Day d) {
  // The shared calendar lists Martin Luther King Jr. Day for every year; the NYSE first closed for it in 1998.
  const year_month_day ymd{d};
  if (int(ymd.year()) < 1998 && ymd.month() == January && weekday{d} == Monday &&
      d == factor_events::nth_weekday(int(ymd.year()), 1, Monday, 3)) {
    return true;
  }
  return factor_events::is_rule_session(d);
}

double sum(const Series& v, std::size_t k, std::size_t window) {
  if (k + 1 < window) return kNaN;
  double total = 0;
  for (std::size_t j = k + 1 - window; j <= k; ++j) total += v[j];
  return total;  // NaN when any value is missing
}

double deviation(const Series& v, std::size_t k, std::size_t window) {
  const double mean = sum(v, k, window) / static_cast<double>(window);
  if (!std::isfinite(mean)) return kNaN;
  double total = 0;
  for (std::size_t j = k + 1 - window; j <= k; ++j) total += (v[j] - mean) * (v[j] - mean);
  return std::sqrt(total / static_cast<double>(window - 1));
}

double beta(const Series& y, const Series& x, std::size_t k) {
  const double my = sum(y, k, kBetaWindow) / static_cast<double>(kBetaWindow);
  const double mx = sum(x, k, kBetaWindow) / static_cast<double>(kBetaWindow);
  if (!std::isfinite(my) || !std::isfinite(mx)) return kNaN;
  double cov = 0, var = 0;
  for (std::size_t j = k + 1 - kBetaWindow; j <= k; ++j) {
    cov += (y[j] - my) * (x[j] - mx);
    var += (x[j] - mx) * (x[j] - mx);
  }
  return var > 0 ? cov / var : kNaN;
}

Series difference(const Series& v, std::size_t lag) {
  Series out(v.size(), kNaN);
  for (std::size_t k = lag; k < v.size(); ++k) out[k] = v[k] - v[k - lag];
  return out;
}

Series combine(const Series& a, const Series& b, double weight) {
  Series out(a.size());
  for (std::size_t k = 0; k < a.size(); ++k) out[k] = a[k] + weight * b[k];
  return out;
}

double sign_of(double v) { return std::isfinite(v) ? (v > 0 ? 1.0 : v < 0 ? -1.0 : 0.0) : kNaN; }
double flag(bool on) { return on ? 1.0 : 0.0; }

const std::vector<Feature>& feature_list() {
  static const std::vector<Feature> list{
      {"is_sector", "common", 0},        {"is_broad_equity", "common", 0},  {"is_treasury", "common", 0},
      {"is_credit", "common", 0},        {"is_gold", "common", 0},          {"is_oil", "common", 0},
      {"beta_market", "common", 0},      {"beta_stock_minus_bond", "common", 0},
      {"beta_bond", "common", 0},        {"log_vol21", "common", 0},
      {"reb_threshold", "rebalance", 1}, {"reb_calendar_month_end", "rebalance", 1},
      {"reb_momentum", "rebalance", 1},
      {"turn_of_month", "calendar", 1},  {"pre_month_end", "calendar", 1},  {"bond_month_end", "calendar", 1},
      {"pre_holiday", "calendar", 1},    {"expiry_week", "calendar", 0},    {"after_quarterly_expiry", "calendar", 0},
      {"next_weekday", "calendar", 0},   {"next_from_start", "calendar", 0}, {"next_to_end", "calendar", 0},
      {"y10_change1", "rates_credit", 0}, {"y10_change5", "rates_credit", 0}, {"y10_change21", "rates_credit", 0},
      {"y10_vs_year", "rates_credit", 0}, {"slope", "rates_credit", 0},      {"slope_change21", "rates_credit", 0},
      {"credit_change5", "rates_credit", 0}, {"credit_change21", "rates_credit", 0},
      {"credit_vs_3y", "rates_credit", 0}, {"bond_year_momentum", "rates_credit", 1},
      {"bond_month_return", "rates_credit", 0},
      {"vix", "volatility", 0},          {"vix_vs_year", "volatility", 0},  {"vix_change1", "volatility", 0},
      {"vix_change5", "volatility", 0},  {"variance_premium", "volatility", 1}, {"implied_to_realized", "volatility", 0},
      {"own_1", "own_price", 0},         {"own_5", "own_price", 0},         {"own_21", "own_price", 0},
      {"own_252_less_21", "own_price", 0}, {"residual_1", "own_price", 0},  {"residual_5", "own_price", 0},
      {"below_year_high", "own_price", 0}, {"vol_ratio", "own_price", 0},
      {"oil_1", "oil", 0},               {"oil_5", "oil", 0},               {"oil_21", "oil", 0},
      {"market_1", "lead_lag", 0},       {"nasdaq_less_market_1", "lead_lag", 0},
      {"small_less_market_1", "lead_lag", 0}, {"bond_1", "lead_lag", 0},     {"financials_less_market_5", "lead_lag", 0},
      {"cyclical_less_defensive_5", "lead_lag", 0}, {"breadth_21", "lead_lag", 0}, {"dispersion_21", "lead_lag", 0},
      {"ex_dividend", "ex_dividend", 1}};
  return list;
}

Series momentum_signal(const Series& xa) {
  std::vector<std::size_t> windows{21, 42, 63, 126, 252};
  for (std::size_t w = 11; w <= 20; ++w) windows.push_back(w);
  Series out(xa.size(), kNaN);
  for (std::size_t k = 0; k < xa.size(); ++k) {
    double total = 0;
    for (const std::size_t w : windows) total += sign_of(sum(xa, k, w));
    out[k] = total / static_cast<double>(windows.size());
  }
  return out;
}

}  // namespace

Day next_rule_session(Day after) {
  do after += days{1};
  while (!rule_session(after));
  return after;
}

int sessions_from_month_start(Day session) {
  int count = 0;
  for (Day d = sys_days{year_month_day{session}.year() / year_month_day{session}.month() / 1}; d <= session; d += days{1}) {
    if (rule_session(d)) ++count;
  }
  return count;
}

int sessions_to_month_end(Day session) {
  const year_month_day ymd{session};
  int count = 0;
  for (Day d = session; d <= sys_days{ymd.year() / ymd.month() / last}; d += days{1}) {
    if (rule_session(d)) ++count;
  }
  return count;
}

Rebalancing rebalancing_signals(const std::vector<Day>& dates, const Series& equity, const Series& bond) {
  constexpr int kRanges = 26;  // 0.0% to 2.5% in steps of 0.1%
  constexpr double kTarget = 0.6;
  std::array<double, kRanges> weight;
  weight.fill(kTarget);
  double monthly = kTarget;
  Rebalancing out{Series(dates.size(), kNaN), Series(dates.size(), kNaN)};
  const auto drift = [](double w, double e, double b) { return w * (1 + e) / (w * (1 + e) + (1 - w) * (1 + b)); };
  for (std::size_t k = 0; k < dates.size(); ++k) {
    if (!std::isfinite(equity[k]) || !std::isfinite(bond[k])) continue;  // weights stay put over a gap
    double total = 0;
    for (int i = 0; i < kRanges; ++i) {
      double& w = weight[static_cast<std::size_t>(i)];
      w = drift(w, equity[k], bond[k]);
      total += w - kTarget;
      if (std::abs(w - kTarget) >= i / 1000.0) w = kTarget;  // rebalanced after the signal is read
    }
    out.threshold[k] = total / kRanges;
    monthly = drift(monthly, equity[k], bond[k]);
    out.calendar[k] = monthly - kTarget;
    if (sessions_to_month_end(dates[k]) == 1) monthly = kTarget;
  }
  return out;
}

bool is_known_ex_date(const Market& market, std::size_t asset, Day session) {
  const year_month_day ymd{session};
  const unsigned month_number = unsigned(ymd.month());
  if (asset == kHyg || asset == kTlt) {  // iShares bond funds: first session of the month, none in January
    return month_number != 1 && sessions_from_month_start(session) == 1;
  }
  if (asset == kQqq) {  // Monday after the third Friday of each quarter
    if (month_number % 3 != 0) return false;
    return session == next_rule_session(factor_events::nth_weekday(int(ymd.year()), month_number, Friday, 3));
  }
  const auto it = market.dividends.find(kSymbols[asset]);
  return it != market.dividends.end() && it->second.contains(session);
}

double expected_dividend(const Market& m, std::size_t asset, std::size_t k) {
  if (!m.is_etf[asset][k] || !is_known_ex_date(m, asset, next_rule_session(m.dates[k]))) return 0;
  if (asset == kTlt) return m.y10[k] / 100 / 12;
  if (asset == kHyg) return (m.y10[k] + m.baa[k]) / 100 / 12;
  const auto paid = m.dividends.find(kSymbols[asset]);
  if (paid == m.dividends.end()) return 0;  // QQQ: no amounts available
  double total = 0;
  int count = 0;
  for (auto it = paid->second.upper_bound(m.dates[k]); it != paid->second.begin() && count < 4; ++count) total += (--it)->second;
  if (count == 0) return 0;
  const std::string name = kSymbols[asset];
  const bool split_2025 = name == "XLB" || name == "XLE" || name == "XLK" || name == "XLU" || name == "XLY";
  return total / count / (split_2025 ? 2 : 1) / m.close[asset][k];
}

Dataset build_dataset(const Market& m, bool with_labels) {
  Dataset out;
  out.features = feature_list();
  const std::size_t n = m.dates.size();
  const Series& market = m.ret[kSpy];
  const Series xa = combine(market, m.bond10, -1);
  const Rebalancing reb = rebalancing_signals(m.dates, market, m.bond10);
  const Series momentum = momentum_signal(xa);
  const Series dy1 = difference(m.y10, 1), dy5 = difference(m.y10, 5), dy21 = difference(m.y10, 21);
  const Series slope = combine(m.y10, m.y2, -1);
  const Series slope21 = difference(slope, 21);
  const Series baa1 = difference(m.baa, 1), baa5 = difference(m.baa, 5), baa21 = difference(m.baa, 21);
  const Series vix1 = difference(m.vix, 1), vix5 = difference(m.vix, 5);
  const Series ndx_rel = combine(m.ret[kQqq], market, -1);
  const Series small_rel = combine(m.ret[kIwm], market, -1);
  const Series fin_rel = combine(m.ret[3], market, -1);
  Series cyc_def(n, kNaN);
  for (std::size_t k = 0; k < n; ++k) {
    cyc_def[k] = (m.ret[4][k] + m.ret[10][k] + m.ret[0][k]) / 3 - (m.ret[6][k] + m.ret[8][k] + m.ret[9][k]) / 3;
  }

  for (std::size_t k = 0; k < n; ++k) {
    if (with_labels && k + 1 >= n) break;
    const Day next = next_rule_session(m.dates[k]);  // expected next session, known today
    const year_month_day next_ymd{next};
    const int from_start = sessions_from_month_start(next);
    const int to_end = sessions_to_month_end(next);
    const Day expiry = factor_events::monthly_expiry(int(next_ymd.year()), unsigned(next_ymd.month()));
    const Day third_friday = factor_events::nth_weekday(int(next_ymd.year()), unsigned(next_ymd.month()), Friday, 3);
    const bool quarter_month = unsigned(next_ymd.month()) % 3 == 0;
    const bool expiry_week = next <= expiry && next > third_friday - days{5};
    const bool after_expiry = quarter_month && next > third_friday && next <= third_friday + days{7};
    const bool pre_holiday = [&] {
      Day d = next + days{1};
      while (factor_events::is_weekend(d)) d += days{1};
      return !rule_session(d);
    }();
    const bool turn = to_end == 1 || from_start <= 3;
    const bool before_end = to_end >= 5 && to_end <= 9;
    const double month_end_now = flag(sessions_to_month_end(m.dates[k]) <= 5);

    const double dy_scale = deviation(dy1, k, 252);
    const double baa_scale = deviation(baa1, k, 252);
    const double y10_mean = sum(m.y10, k, 252) / 252;
    const double baa_mean = sum(m.baa, k, 756) / 756, baa_dev = deviation(m.baa, k, 756);
    const double vix_mean = sum(m.vix, k, 252) / 252;
    const double market_vol = deviation(market, k, kVolWindow);
    const double implied = m.vix[k] / 100 / std::sqrt(252.0);
    const double premium = implied * implied - market_vol * market_vol;
    const double oil_vol = deviation(m.ret[kUso], k, 63), bond_vol = deviation(m.bond10, k, 63);
    double breadth = 0, sectors = 0, square = 0, mean = 0;
    for (std::size_t a = 0; a < kSpy; ++a) {
      const double r = sum(m.ret[a], k, 21);
      if (!std::isfinite(r)) continue;
      sectors += 1;
      breadth += flag(r > 0);
      mean += r;
      square += r * r;
    }
    const bool enough = sectors >= 9;
    const double dispersion = enough ? std::sqrt(std::max(0.0, square / sectors - mean * mean / sectors / sectors)) : kNaN;

    for (std::size_t a = 0; a < kAssets; ++a) {
      const Series& r = m.ret[a];
      if (with_labels && !m.quoted[a][k + 1]) continue;
      const double vol = deviation(r, k, kVolWindow);
      const double b_market = beta(r, market, k), b_xa = beta(r, xa, k), b_bond = beta(r, m.bond10, k);
      if (!(vol > 1e-6) || !std::isfinite(b_market) || !std::isfinite(b_xa) || !std::isfinite(b_bond)) continue;

      Row row;
      row.date = m.dates[k];
      row.asset = a;
      row.next = with_labels ? m.dates[k + 1] : next;
      row.dividend_load = expected_dividend(m, a, k) / vol;
      row.next_ex = m.is_etf[a][k] && is_known_ex_date(m, a, next);
      if (with_labels) {
        row.next_return = r[k + 1];
        row.target = std::clamp(r[k + 1] / vol, -kClip, kClip);
        row.up = r[k + 1] > 0;
        row.next_is_etf = m.is_etf[a][k + 1];
      }
      const double market_load = b_market / vol, xa_load = b_xa / vol, bond_load = b_bond / vol;
      double high = 0, level = 0;  // log distance below the highest close of the last 252 sessions
      bool complete = k >= 252;
      for (std::size_t j = 0; complete && j < 252; ++j) {
        if (!std::isfinite(r[k - j]) || r[k - j] <= -1) { complete = false; break; }
        level -= std::log1p(r[k - j]);
        high = std::max(high, level);
      }
      const double own21 = sum(r, k, 21);
      row.x = {
          flag(a < kSpy), flag(a >= kSpy && a <= kIwm), flag(a == kTlt), flag(a == kHyg), flag(a == kGld), flag(a == kUso),
          b_market, b_xa, b_bond, std::log(vol),
          -reb.threshold[k] * xa_load, -reb.calendar[k] * month_end_now * xa_load, momentum[k] * xa_load,
          flag(turn) * market_load, -flag(before_end) * market_load, flag(to_end <= 3) * bond_load,
          flag(pre_holiday) * market_load, flag(expiry_week), flag(after_expiry),
          static_cast<double>(weekday{next}.iso_encoding()), static_cast<double>(from_start), static_cast<double>(to_end),
          dy1[k] / dy_scale, dy5[k] / dy_scale, dy21[k] / dy_scale, (m.y10[k] - y10_mean) / dy_scale, slope[k], slope21[k],
          baa5[k] / baa_scale, baa21[k] / baa_scale, (m.baa[k] - baa_mean) / baa_dev,
          sign_of(sum(m.bond10, k, 252)) * market_load, sum(m.bond10, k, 21) / bond_vol,
          m.vix[k], m.vix[k] / vix_mean, vix1[k], vix5[k], premium * market_load, implied / market_vol,
          r[k] / vol, sum(r, k, 5) / vol, own21 / vol, (sum(r, k, 252) - own21) / vol,
          (r[k] - b_market * market[k]) / vol, (sum(r, k, 5) - b_market * sum(market, k, 5)) / vol,
          complete ? high : kNaN, vol / deviation(r, k, kBetaWindow),
          m.ret[kUso][k] / oil_vol, sum(m.ret[kUso], k, 5) / oil_vol, sum(m.ret[kUso], k, 21) / oil_vol,
          market[k] / market_vol, ndx_rel[k] / market_vol, small_rel[k] / market_vol, m.bond10[k] / bond_vol,
          sum(fin_rel, k, 5) / market_vol, sum(cyc_def, k, 5) / market_vol, enough ? breadth / sectors : kNaN, dispersion,
          -flag(row.next_ex) / vol};
      factor::require(row.x.size() == out.features.size(), "feature list and values differ in length");
      out.rows.push_back(std::move(row));
    }
  }
  return out;
}

}  // namespace round2
