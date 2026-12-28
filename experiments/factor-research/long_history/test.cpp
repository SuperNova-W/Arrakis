// Unit tests with hand-computed values. CHECK is always active, so the tests also run in Release builds.
#include "history.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                 \
  do {                                                                              \
    ++g_checks;                                                                     \
    if (!(cond)) {                                                                  \
      ++g_failures;                                                                 \
      std::cerr << __FILE__ << ":" << __LINE__ << " CHECK failed: " #cond "\n";     \
    }                                                                               \
  } while (false)

bool near(double a, double b, double tol = 1e-12) { return std::fabs(a - b) <= tol; }

// Consecutive weekdays starting Monday 2000-01-03 (no holidays).
std::vector<int> weekdays(int count) {
  std::vector<int> out;
  auto d = std::chrono::sys_days{std::chrono::year{2000} / 1 / 3};
  while (static_cast<int>(out.size()) < count) {
    const auto wd = std::chrono::weekday{d};
    if (wd != std::chrono::Saturday && wd != std::chrono::Sunday) {
      const std::chrono::year_month_day ymd{d};
      out.push_back(static_cast<int>(ymd.year()) * 10000 + static_cast<int>(static_cast<unsigned>(ymd.month())) * 100 +
                    static_cast<int>(static_cast<unsigned>(ymd.day())));
    }
    d += std::chrono::days{1};
  }
  return out;
}

// Inputs with flat macro series and the given market and own return paths.
lh::Inputs flat_inputs(const std::vector<int>& calendar, const lh::Vec& market) {
  lh::Inputs in;
  in.calendar = calendar;
  in.market = market;
  in.vix.assign(calendar.size(), 20.0);
  in.y10.assign(calendar.size(), 4.0);
  in.y3.assign(calendar.size(), 3.0);
  in.industry.assign(lh::kIndustryCount, lh::Vec(calendar.size(), kNaN));
  for (std::size_t i = 0; i < lh::kIndustryCount; ++i) in.industry_names.push_back("I" + std::to_string(i));
  return in;
}

void test_parsers() {
  double v = 0.0;
  // Missing codes are dropped, not kept as values.
  CHECK(!lh::parse_french_percent("-99.99", v));
  CHECK(!lh::parse_french_percent("-999", v));
  CHECK(!lh::parse_french_percent("-999.0", v));
  CHECK(!lh::parse_french_percent("", v));
  CHECK(!lh::parse_french_percent("abc", v));
  CHECK(lh::parse_french_percent("  0.56", v) && near(v, 0.56));
  CHECK(lh::parse_french_percent(" -0.07", v) && near(v, -0.07));
  CHECK(lh::parse_french_percent(" 0.00", v) && near(v, 0.0));
  // FRED missing marker and malformed numbers.
  CHECK(!lh::parse_number(".", v));
  CHECK(!lh::parse_number("1.2.3", v));
  CHECK(lh::parse_number("17.24", v) && near(v, 17.24));
  CHECK(lh::parse_date("19630701") == 19630701);
  CHECK(lh::parse_date("1963-07-01") == 19630701);
  CHECK(lh::parse_date("1963-13-01") == -1);
  const auto f = lh::split_fields(R"(,Mkt-RF,"SMB" , HML)");
  CHECK(f.size() == 4 && f[1] == "Mkt-RF" && f[2] == "SMB" && f[3] == "HML");
}

void test_twelve_minus_one_momentum() {
  // Constant 0.1% daily return: 12-1 is the return over sessions k-251..k-21, i.e. 231 sessions.
  const auto cal = weekdays(300);
  lh::Vec ret(cal.size(), 0.001);
  ret[0] = kNaN;
  lh::Vec market(cal.size(), 0.0);
  const auto in = flat_inputs(cal, market);
  lh::Entity e{"TEST", "etf", ret, {}};
  const auto d = lh::derive(in);
  const auto feats = lh::build_features(in, d, e);
  const std::size_t k = 290;
  CHECK(near(feats[k][2], 231 * 0.001, 1e-9));
  CHECK(near(feats[k][1], 21 * 0.001, 1e-9));
  // A shock to the last 21 sessions must leave the 12-1 value unchanged and move 1-month momentum.
  lh::Vec shocked = ret;
  for (std::size_t i = k - 20; i <= k; ++i) shocked[i] += 1.0;
  lh::Entity s{"SHOCK", "etf", shocked, {}};
  const auto shocked_feats = lh::build_features(in, d, s);
  CHECK(near(shocked_feats[k][2], 231 * 0.001, 1e-9));
  CHECK(near(shocked_feats[k][1], 21 * 0.001 + 21.0, 1e-9));
  // The first 251 sessions cannot form 12-1 momentum.
  CHECK(std::isnan(feats[250][2]));
  CHECK(!std::isnan(feats[252][2]));
}

void test_calendar_flags() {
  // Turn of month: 2024-01-31 is the last session of January, 2024-01-30 is not.
  const std::vector<int> cal{20240129, 20240130, 20240131, 20240201, 20240202};
  const auto in = flat_inputs(cal, lh::Vec(cal.size(), 0.0));
  lh::Entity e{"TEST", "etf", lh::Vec(cal.size(), 0.0), {}};
  const auto feats = lh::build_features(in, lh::derive(in), e);
  CHECK(feats[2][4] == 1.0);
  CHECK(feats[1][4] == 0.0);
  // Monday 2024-01-29 and Friday 2024-02-02.
  CHECK(feats[0][6] == 1.0 && feats[0][7] == 0.0);
  CHECK(feats[4][7] == 1.0 && feats[4][6] == 0.0);

  // Pre-holiday: Good Friday 2024-03-29 is closed, so Thursday 2024-03-28 precedes a holiday.
  const std::vector<int> hol{20240326, 20240327, 20240328, 20240401, 20240402};
  const auto hin = flat_inputs(hol, lh::Vec(hol.size(), 0.0));
  lh::Entity he{"TEST", "etf", lh::Vec(hol.size(), 0.0), {}};
  const auto hf = lh::build_features(hin, lh::derive(hin), he);
  CHECK(hf[2][5] == 1.0);
  CHECK(hf[0][5] == 0.0);
  CHECK(hf[1][5] == 0.0);
}

void test_forward_and_missing() {
  const lh::Vec ret{0.01, 0.02, 0.03, 0.04};
  const auto f1 = lh::forward_return(ret, 2, 0);
  CHECK(near(f1[0], 0.05));
  CHECK(near(f1[1], 0.07));
  CHECK(std::isnan(f1[2]));  // window runs past the end
  const auto f2 = lh::forward_return(ret, 2, 1);
  CHECK(near(f2[0], 0.07));
  CHECK(std::isnan(f2[1]));
  const lh::Vec gap{0.01, 0.02, kNaN, 0.04};
  const auto g = lh::forward_return(gap, 2, 0);
  CHECK(std::isnan(g[0]));  // a missing return inside the window stays missing
  CHECK(std::isnan(g[1]));  // window [2..3] includes the missing return
}

void test_trailing_standardize() {
  const lh::Vec x{1.0, 2.0, 3.0, 4.0};
  const auto z = lh::trailing_standardize(x, 2);
  CHECK(std::isnan(z[0]) && std::isnan(z[1]));
  // Prior values {1, 2}: mean 1.5, population sd 0.5, so z = (3 - 1.5) / 0.5 = 3.
  CHECK(near(z[2], 3.0));
  // Prior values {1, 2, 3}: mean 2, population sd sqrt(2/3), so z = (4 - 2) / sqrt(2/3).
  CHECK(near(z[3], 2.0 / std::sqrt(2.0 / 3.0), 1e-12));
}

void test_newey_west() {
  // Four sessions, one row each. x = 0..3 centred to -1.5..1.5, y = {0,1,1,3}. Slope 0.9.
  // Scores (x - mean) * residual: -0.15, -0.10, -0.35, 0.60. Lag-1 Bartlett weight 1/2.
  // Meat = 0.515 + 2 * 0.5 * (-0.16) = 0.355, so the variance is 0.355 / 5^2.
  const std::vector<double> scores{-0.15, -0.10, -0.35, 0.60};
  CHECK(near(lh::newey_west_meat(scores, 1), 0.355));
  CHECK(near(lh::newey_west_meat(scores, 0), 0.515));
  // Lag 2: lag-1 weight 1 - 1/3 = 2/3, lag-2 weight 1 - 2/3 = 1/3. Lag-2 product: -0.15*-0.35 + -0.10*0.60 = -0.0075.
  // Meat = 0.515 + 2 * (2/3 * -0.16 + 1/3 * -0.0075) = 0.515 - 0.218333... = 0.296666...
  CHECK(near(lh::newey_west_meat(scores, 2), 0.515 + 2.0 * (2.0 / 3.0 * -0.16 + 1.0 / 3.0 * -0.0075)));
}

void test_benjamini_hochberg() {
  // p = {0.01, 0.04, 0.03, 0.2}. Raw p*m/rank in ascending order: 0.04, 0.06 (0.03), 0.0533 (0.04), 0.2.
  // Taking the running minimum from the largest p gives q = 0.04, 0.0533, 0.0533, 0.2.
  const auto q = lh::benjamini_hochberg({0.01, 0.04, 0.03, 0.2});
  CHECK(near(q[0], 0.04));
  CHECK(near(q[1], 0.04 * 4.0 / 3.0));
  CHECK(near(q[2], 0.04 * 4.0 / 3.0));
  CHECK(near(q[3], 0.2));
  const auto with_nan = lh::benjamini_hochberg({0.01, kNaN});
  CHECK(near(with_nan[0], 0.01) && std::isnan(with_nan[1]));
}

void test_purge() {
  // A label that ends on the test start shares that session with the test row and must be dropped.
  CHECK(!lh::label_purged(20240104, 20240105));
  CHECK(lh::label_purged(20240105, 20240105));
  CHECK(lh::label_purged(20240108, 20240105));
}

// Inputs truncated to the first `count` sessions. Every series is cut, so nothing after the cut is visible.
lh::Inputs truncate(const lh::Inputs& in, std::size_t count) {
  lh::Inputs out;
  out.calendar.assign(in.calendar.begin(), in.calendar.begin() + static_cast<std::ptrdiff_t>(count));
  auto cut = [count](const lh::Vec& v) { return lh::Vec(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(count)); };
  out.market = cut(in.market);
  out.vix = cut(in.vix);
  out.y10 = cut(in.y10);
  out.y3 = cut(in.y3);
  out.industry_names = in.industry_names;
  for (const auto& s : in.industry) out.industry.push_back(cut(s));
  return out;
}

void test_prefix() {
  // Rebuilding from inputs cut after index K must reproduce every earlier feature exactly.
  std::mt19937_64 rng(5);
  std::normal_distribution<double> nd(0.0, 0.01);
  const auto cal = weekdays(600);
  lh::Vec ret(cal.size());
  lh::Vec market(cal.size());
  for (std::size_t i = 0; i < cal.size(); ++i) {
    ret[i] = nd(rng);
    market[i] = nd(rng);
  }
  auto full = flat_inputs(cal, market);
  for (std::size_t i = 0; i < cal.size(); ++i) full.vix[i] = 15.0 + 10.0 * std::fabs(std::sin(0.01 * static_cast<double>(i)));
  for (auto& s : full.industry) {
    s.assign(cal.size(), 0.0);
    for (std::size_t i = 0; i < cal.size(); ++i) s[i] = nd(rng);
  }
  const std::size_t K = 400;  // cut after index K: sessions 0..K remain
  const lh::Inputs cut = truncate(full, K + 1);
  const lh::Vec ret_cut(ret.begin(), ret.begin() + static_cast<std::ptrdiff_t>(K + 1));
  const lh::Entity ef{"E", "etf", ret, {3, 4}};
  const lh::Entity ec{"E", "etf", ret_cut, {3, 4}};
  const auto a = lh::build_features(full, lh::derive(full), ef);
  const auto b = lh::build_features(cut, lh::derive(cut), ec);
  std::size_t mismatches = 0;
  // Session K is the last cut session, so its next-session calendar flags are unavailable. Compare through K-1.
  for (std::size_t k = 0; k < K; ++k) {
    for (std::size_t j = 0; j < lh::kFeatureCount; ++j) {
      const double x = a[k][j];
      const double y = b[k][j];
      if (!((std::isnan(x) && std::isnan(y)) || x == y)) ++mismatches;
    }
  }
  CHECK(mismatches == 0);
  // The cut must actually change the last session, or the test would pass trivially.
  CHECK(std::isnan(b[K][4]) && !std::isnan(a[K][4]));
  const auto za = lh::trailing_standardize(ret, 252);
  const auto zb = lh::trailing_standardize(ret_cut, 252);
  std::size_t z_mismatches = 0;
  for (std::size_t k = 0; k < K; ++k) {
    if (!((std::isnan(za[k]) && std::isnan(zb[k])) || za[k] == zb[k])) ++z_mismatches;
  }
  CHECK(z_mismatches == 0);
}

void test_noise_control() {
  // Two hundred independent noise predictors against independent noise returns. About 5% should reject at |t| > 1.96.
  std::mt19937_64 rng(991);
  std::normal_distribution<double> nd(0.0, 1.0);
  constexpr std::size_t n = 500;
  lh::Vec y(n);
  for (double& v : y) v = nd(rng);
  int rejects = 0;
  for (int j = 0; j < 200; ++j) {
    lh::Vec x(n);
    for (double& v : x) v = nd(rng);
    const std::vector<const lh::Vec*> xs{&x};
    const std::vector<const lh::Vec*> ys{&y};
    const lh::Fit f = lh::pooled_fit(xs, ys, 0, n, 5);
    if (std::fabs(f.t) > 1.96) ++rejects;
  }
  std::cerr << "noise control rejections at 5%: " << rejects << " of 200\n";
  CHECK(rejects >= 2 && rejects <= 20);
}

void test_input_table() {
  const std::string path = "long_history_test_input.tsv";
  {
    std::ofstream out(path);
    out << "series\tgroup\tdate\tend1\ty1\tend5\ty5\tend20\ty20";
    for (int j = 0; j < 20; ++j) out << "\tx" << j;
    out << "\nMKT\tmarket\t20240103\t20240104\t0.01\t\t\t\t";
    for (int j = 0; j < 20; ++j) out << (j == 3 ? "\t" : "\t0.5");
    out << "\n";
  }
  const auto rows = lh::read_input_table(path);
  std::remove(path.c_str());
  CHECK(rows.size() == 1);
  if (rows.size() == 1) {
    CHECK(rows[0].date == 20240103);
    CHECK(rows[0].end[0] == 20240104);
    CHECK(near(rows[0].y[0], 0.01));
    CHECK(rows[0].end[1] == 0 && std::isnan(rows[0].y[1]));
    CHECK(std::isnan(rows[0].x[3]) && near(rows[0].x[4], 0.5));
  }
}

}  // namespace

int main() {
  test_parsers();
  test_twelve_minus_one_momentum();
  test_calendar_flags();
  test_forward_and_missing();
  test_trailing_standardize();
  test_newey_west();
  test_benjamini_hochberg();
  test_purge();
  test_prefix();
  test_noise_control();
  test_input_table();
  std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
  return g_failures == 0 ? 0 : 1;
}
