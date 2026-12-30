#include "history.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace lh {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kMinIndustries = 40;     // dispersion and breadth need this many of the 49 names

std::string trim(std::string_view text) {
  std::size_t b = 0;
  std::size_t e = text.size();
  auto drop = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '"'; };
  while (b < e && drop(text[b])) ++b;
  while (e > b && drop(text[e - 1])) --e;
  return std::string(text.substr(b, e - b));
}

std::chrono::year_month_day ymd_of(int date) {
  return {std::chrono::year{date / 10000}, std::chrono::month{static_cast<unsigned>((date / 100) % 100)},
          std::chrono::day{static_cast<unsigned>(date % 100)}};
}

// True when the session after `date` is not the next weekday, so a holiday or unscheduled closure lies between.
bool followed_by_holiday(int date, int next_session) {
  const auto today = std::chrono::sys_days{ymd_of(date)};
  const auto weekday = std::chrono::weekday{today};
  const int step = weekday == std::chrono::Friday ? 3 : 1;
  return std::chrono::sys_days{ymd_of(next_session)} != today + std::chrono::days{step};
}

double population_sd(const Vec& v, std::size_t from, std::size_t to) {
  double mean = 0.0;
  for (std::size_t i = from; i < to; ++i) mean += v[i];
  mean /= static_cast<double>(to - from);
  double ss = 0.0;
  for (std::size_t i = from; i < to; ++i) ss += (v[i] - mean) * (v[i] - mean);
  return std::sqrt(ss / static_cast<double>(to - from));
}

}  // namespace

int parse_date(std::string_view text) {
  std::string s = trim(text);
  if (s.size() == 10 && s[4] == '-' && s[7] == '-') s.erase(7, 1).erase(4, 1);
  if (s.size() != 8 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return -1;
  const int value = std::stoi(s);
  const int month = (value / 100) % 100;
  const int day = value % 100;
  if (month < 1 || month > 12 || day < 1 || day > 31) return -1;
  return value;
}

bool parse_number(std::string_view text, double& value) {
  const std::string s = trim(text);
  if (s.empty()) return false;
  char* end = nullptr;
  value = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size()) return false;
  return std::isfinite(value);
}

bool parse_french_percent(std::string_view text, double& percent) {
  if (!parse_number(text, percent)) return false;
  if (std::fabs(percent + 99.99) < 1e-9 || std::fabs(percent + 999.0) < 1e-9) return false;  // Ken French missing codes
  return percent > -100.0;
}

std::vector<std::string> split_fields(std::string_view line) {
  std::vector<std::string> out;
  std::string current;
  for (char c : line) {
    if (c == ',') {
      out.push_back(trim(current));
      current.clear();
    } else {
      current.push_back(c);
    }
  }
  out.push_back(trim(current));
  return out;
}

Prefix make_prefix(const Vec& values) {
  Prefix p;
  p.sum.assign(values.size() + 1, 0.0);
  p.missing.assign(values.size() + 1, 0);
  for (std::size_t i = 0; i < values.size(); ++i) {
    const bool finite = std::isfinite(values[i]);
    p.sum[i + 1] = p.sum[i] + (finite ? values[i] : 0.0);
    p.missing[i + 1] = p.missing[i] + (finite ? 0 : 1);
  }
  return p;
}

double window_sum(const Prefix& p, long end, long length) {
  const long n = static_cast<long>(p.sum.size()) - 1;
  if (length <= 0 || end < 0 || end >= n || end - length + 1 < 0) return kNaN;
  const auto e = static_cast<std::size_t>(end) + 1;
  const auto s = static_cast<std::size_t>(end - length + 1);
  if (p.missing[e] - p.missing[s] != 0) return kNaN;
  return p.sum[e] - p.sum[s];
}

bool is_flag(std::size_t predictor) {
  // turn_of_month, pre_holiday, monday_effect, friday_effect, volatility_state_high (1-based 5,6,7,8,20).
  return predictor == 4 || predictor == 5 || predictor == 6 || predictor == 7 || predictor == 19;
}

Derived derive(const Inputs& in) {
  Derived d;
  const std::size_t n = in.calendar.size();
  d.industry_mom21.reserve(in.industry.size());
  d.industry_sum20.reserve(in.industry.size());
  for (const Vec& r : in.industry) {
    const Prefix p = make_prefix(r);
    Vec m21(n, kNaN);
    Vec s20(n, kNaN);
    for (std::size_t k = 0; k < n; ++k) {
      m21[k] = window_sum(p, static_cast<long>(k), 21);
      s20[k] = window_sum(p, static_cast<long>(k), 20);
    }
    d.industry_mom21.push_back(std::move(m21));
    d.industry_sum20.push_back(std::move(s20));
  }
  d.dispersion.assign(n, kNaN);
  d.breadth.assign(n, kNaN);
  for (std::size_t k = 0; k < n; ++k) {
    std::vector<double> same;
    std::vector<double> trailing;
    for (std::size_t i = 0; i < in.industry.size(); ++i) {
      if (std::isfinite(in.industry[i][k])) same.push_back(in.industry[i][k]);
      if (std::isfinite(d.industry_sum20[i][k])) trailing.push_back(d.industry_sum20[i][k]);
    }
    if (same.size() >= kMinIndustries) {
      const double mean = std::accumulate(same.begin(), same.end(), 0.0) / static_cast<double>(same.size());
      double ss = 0.0;
      for (double v : same) ss += (v - mean) * (v - mean);
      d.dispersion[k] = std::sqrt(ss / static_cast<double>(same.size()));
    }
    if (trailing.size() >= kMinIndustries) {
      const auto positive = std::count_if(trailing.begin(), trailing.end(), [](double v) { return v > 0.0; });
      d.breadth[k] = static_cast<double>(positive) / static_cast<double>(trailing.size());
    }
  }
  return d;
}

std::vector<Features> build_features(const Inputs& in, const Derived& d, const Entity& e) {
  const std::size_t n = in.calendar.size();
  std::vector<Features> out(n);
  for (Features& f : out) f.fill(kNaN);
  const Prefix own = make_prefix(e.ret);
  const Prefix mkt = make_prefix(in.market);

  Vec vol20(n, kNaN);
  for (std::size_t k = 19; k < n; ++k) {
    bool ok = true;
    for (std::size_t i = k - 19; i <= k && ok; ++i) ok = std::isfinite(e.ret[i]);
    if (ok) vol20[k] = population_sd(e.ret, k - 19, k + 1);
  }
  Vec state(n, kNaN);
  for (std::size_t k = 251; k < n; ++k) {
    Vec window(vol20.begin() + static_cast<std::ptrdiff_t>(k - 251), vol20.begin() + static_cast<std::ptrdiff_t>(k + 1));
    if (!std::all_of(window.begin(), window.end(), [](double v) { return std::isfinite(v); })) continue;
    auto q = window.begin() + static_cast<std::ptrdiff_t>(std::floor(0.8 * 251.0));
    std::nth_element(window.begin(), q, window.end());
    state[k] = vol20[k] > *q ? 1.0 : 0.0;
  }
  Vec spread(n, kNaN);
  for (std::size_t k = 0; k < n; ++k) spread[k] = in.y10[k] - in.y3[k];

  // Excluded members for the cross-industry lead-lag, and the members averaged for industry momentum.
  std::vector<char> excluded(in.industry.size(), 0);
  std::vector<char> mapped(in.industry.size(), 1);
  if (!e.members.empty()) {
    std::fill(mapped.begin(), mapped.end(), 0);
    for (std::size_t m : e.members) {
      excluded[m] = 1;
      mapped[m] = 1;
    }
  }

  for (std::size_t k = 0; k < n; ++k) {
    const long kk = static_cast<long>(k);
    Features& f = out[k];
    f[0] = -e.ret[k];
    f[1] = window_sum(own, kk, 21);
    f[2] = window_sum(own, kk - 21, 231);
    f[3] = window_sum(own, kk, 20);
    if (k + 1 < n) {
      const int today = in.calendar[k];
      const int next = in.calendar[k + 1];
      f[4] = (today / 100 != next / 100) ? 1.0 : 0.0;
      f[5] = followed_by_holiday(today, next) ? 1.0 : 0.0;
    }
    const auto weekday = std::chrono::weekday{std::chrono::sys_days{ymd_of(in.calendar[k])}};
    f[6] = weekday == std::chrono::Monday ? 1.0 : 0.0;
    f[7] = weekday == std::chrono::Friday ? 1.0 : 0.0;
    f[8] = vol20[k];
    f[9] = in.vix[k];
    if (k >= 5) f[10] = in.vix[k] - in.vix[k - 5];
    if (k >= 1) f[11] = spread[k - 1];
    if (k >= 6) f[12] = spread[k - 1] - spread[k - 6];

    double lead_sum = 0.0;
    std::size_t lead_n = 0;
    double mom_sum = 0.0;
    std::size_t mom_n = 0;
    for (std::size_t i = 0; i < in.industry.size(); ++i) {
      if (!excluded[i] && std::isfinite(in.industry[i][k])) {
        lead_sum += in.industry[i][k];
        ++lead_n;
      }
      if (mapped[i] && std::isfinite(d.industry_mom21[i][k])) {
        mom_sum += d.industry_mom21[i][k];
        ++mom_n;
      }
    }
    if (lead_n > 0) f[13] = lead_sum / static_cast<double>(lead_n);
    if (mom_n > 0) f[14] = mom_sum / static_cast<double>(mom_n);
    f[15] = d.dispersion[k];
    f[16] = d.breadth[k];
    f[17] = window_sum(mkt, kk, 252);
    f[18] = -window_sum(mkt, kk, 21);
    f[19] = state[k];
  }
  return out;
}

Vec forward_return(const Vec& ret, long horizon, long delay) {
  const Prefix p = make_prefix(ret);
  Vec out(ret.size(), kNaN);
  for (std::size_t k = 0; k < ret.size(); ++k) {
    out[k] = window_sum(p, static_cast<long>(k) + delay + horizon, horizon);
  }
  return out;
}

Vec trailing_standardize(const Vec& x, std::size_t min_count) {
  Vec z(x.size(), kNaN);
  std::size_t count = 0;
  double mean = 0.0;
  double m2 = 0.0;
  for (std::size_t k = 0; k < x.size(); ++k) {
    if (std::isfinite(x[k])) {
      if (count >= min_count) {
        const double sd = std::sqrt(m2 / static_cast<double>(count));
        if (sd > 0.0) z[k] = (x[k] - mean) / sd;
      }
      ++count;
      const double delta = x[k] - mean;
      mean += delta / static_cast<double>(count);
      m2 += delta * (x[k] - mean);
    }
  }
  return z;
}

double newey_west_meat(const std::vector<double>& scores, long lag) {
  const std::size_t n = scores.size();
  double meat = 0.0;
  for (double s : scores) meat += s * s;
  for (long l = 1; l <= lag; ++l) {
    const auto lu = static_cast<std::size_t>(l);
    const double w = 1.0 - static_cast<double>(l) / (static_cast<double>(lag) + 1.0);
    double c = 0.0;
    for (std::size_t k = lu; k < n; ++k) c += scores[k] * scores[k - lu];
    meat += 2.0 * w * c;
  }
  return meat;
}

Fit pooled_fit(const std::vector<const Vec*>& x, const std::vector<const Vec*>& y, std::size_t lo, std::size_t hi,
               long lag) {
  Fit f{};
  const double nan = kNaN;
  f.slope = f.se = f.t = f.p = nan;
  const std::size_t width = hi > lo ? hi - lo : 0;
  std::vector<char> has(width, 0);
  double n = 0.0;
  double sx = 0.0;
  double sy = 0.0;
  for (std::size_t s = 0; s < x.size(); ++s) {
    for (std::size_t k = lo; k < hi; ++k) {
      const double xv = (*x[s])[k];
      const double yv = (*y[s])[k];
      if (!std::isfinite(xv) || !std::isfinite(yv)) continue;
      n += 1.0;
      sx += xv;
      sy += yv;
      has[k - lo] = 1;
    }
  }
  f.obs = static_cast<std::size_t>(n);
  if (n < 30.0) return f;
  const double mx = sx / n;
  const double my = sy / n;
  double sxx = 0.0;
  double sxy = 0.0;
  for (std::size_t s = 0; s < x.size(); ++s) {
    for (std::size_t k = lo; k < hi; ++k) {
      const double xv = (*x[s])[k];
      const double yv = (*y[s])[k];
      if (!std::isfinite(xv) || !std::isfinite(yv)) continue;
      const double dx = xv - mx;
      sxx += dx * dx;
      sxy += dx * (yv - my);
    }
  }
  if (sxx <= 0.0) return f;
  const double b = sxy / sxx;
  // Score per session: sum over series of (x - mx) * residual. Its sum equals (b - beta) * sxx.
  std::vector<double> score(width, 0.0);
  for (std::size_t s = 0; s < x.size(); ++s) {
    for (std::size_t k = lo; k < hi; ++k) {
      const double xv = (*x[s])[k];
      const double yv = (*y[s])[k];
      if (!std::isfinite(xv) || !std::isfinite(yv)) continue;
      const double dx = xv - mx;
      score[k - lo] += dx * ((yv - my) - b * dx);
    }
  }
  const auto dates = static_cast<double>(std::count(has.begin(), has.end(), static_cast<char>(1)));
  f.dates = static_cast<std::size_t>(dates);
  if (dates < 30.0) return f;
  const double meat = std::max(0.0, newey_west_meat(score, lag));
  f.slope = b;
  f.se = std::sqrt(meat * dates / (dates - 1.0)) / sxx;
  f.t = b / f.se;
  f.p = two_sided_p(f.t);
  return f;
}

std::vector<double> benjamini_hochberg(const std::vector<double>& p) {
  std::vector<double> q(p.size(), kNaN);
  std::vector<std::size_t> idx;
  for (std::size_t i = 0; i < p.size(); ++i) {
    if (std::isfinite(p[i])) idx.push_back(i);
  }
  std::sort(idx.begin(), idx.end(), [&](std::size_t a, std::size_t b) { return p[a] < p[b]; });
  const auto m = static_cast<double>(idx.size());
  double running = 1.0;
  for (std::size_t rank = idx.size(); rank >= 1; --rank) {
    const std::size_t i = idx[rank - 1];
    running = std::min(running, p[i] * m / static_cast<double>(rank));
    q[i] = running;
  }
  return q;
}

double two_sided_p(double t) {
  if (!std::isfinite(t)) return kNaN;
  return std::erfc(std::fabs(t) / std::sqrt(2.0));
}

bool label_purged(int label_end_date, int test_start_date) { return label_end_date >= test_start_date; }

std::vector<InputRow> read_input_table(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::string line;
  std::getline(in, line);  // header
  std::vector<InputRow> rows;
  const std::size_t columns = 3 + 6 + kFeatureCount;
  while (std::getline(in, line)) {
    std::vector<std::string_view> f;
    std::size_t start = 0;
    while (true) {
      const std::size_t tab = line.find('\t', start);
      f.emplace_back(line.data() + start, (tab == std::string::npos ? line.size() : tab) - start);
      if (tab == std::string::npos) break;
      start = tab + 1;
    }
    if (f.size() != columns) throw std::runtime_error("bad input row with " + std::to_string(f.size()) + " fields in " + path);
    InputRow r;
    r.series = std::string(f[0]);
    r.group = std::string(f[1]);
    r.date = parse_date(f[2]);
    for (std::size_t h = 0; h < 3; ++h) {
      const std::string_view end = f[3 + 2 * h];
      r.end[h] = end.empty() ? 0 : parse_date(end);
      double y = kNaN;
      if (!parse_number(f[4 + 2 * h], y)) y = kNaN;
      r.y[h] = y;
    }
    for (std::size_t j = 0; j < kFeatureCount; ++j) {
      double x = kNaN;
      if (!parse_number(f[9 + j], x)) x = kNaN;
      r.x[j] = x;
    }
    rows.push_back(std::move(r));
  }
  return rows;
}

}  // namespace lh
