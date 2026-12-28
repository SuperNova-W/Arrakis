// Macro and liquidity factor builder (C++20).
//
// Usage: macro_liquidity_factor <repo_root> <data_dir>
//   reads  <repo_root>/backend/data/history/SPY.csv and <ETF>.csv, <repo_root>/backend/config/etf_universe.json
//   reads  <data_dir>/raw (CSV files only, plus the derived reverse_repo.csv and sofr.csv)
//   writes <data_dir>/panel_dev.csv, <data_dir>/panel_later.csv, <data_dir>/dictionary.tsv
//
// Every input enters a session only through an as-of rule: a value dated d is visible at the first session
// that its publication rule allows. Features are built only from as-of values, so nothing is joined to a
// future return. No row is written after kSealedFrom.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Opt = std::optional<double>;
using Series = std::vector<Opt>;
const double kNaN = std::numeric_limits<double>::quiet_NaN();

constexpr const char* kSealedFrom = "2026-07-27";  // last session any panel may contain
constexpr const char* kDevEnd = "2022-12-30";      // last session of the development period
constexpr size_t kBetaWindow = 126;
constexpr size_t kBetaMinPairs = 60;

void require(bool ok, const std::string& what) {
  if (!ok) throw std::runtime_error("self-test failed: " + what);
}

// ---------------------------------------------------------------- text, numbers, dates

std::vector<std::string> split_csv(std::string_view line) {
  std::vector<std::string> out;
  std::string cell;
  bool quoted = false;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (c == '"') {
      if (quoted && i + 1 < line.size() && line[i + 1] == '"') { cell += '"'; ++i; }
      else quoted = !quoted;
    } else if (c == ',' && !quoted) {
      out.push_back(std::move(cell));
      cell.clear();
    } else if (c != '\r') {
      cell += c;
    }
  }
  out.push_back(std::move(cell));
  return out;
}

Opt parse_number(const std::string& s) {
  if (s.empty() || s == "." || s == "null" || s == "NA" || s == "N/A") return std::nullopt;
  try {
    size_t used = 0;
    double v = std::stod(s, &used);
    if (used != s.size() || !std::isfinite(v)) return std::nullopt;
    return v;
  } catch (...) {
    return std::nullopt;
  }
}

bool is_iso(const std::string& s) { return s.size() == 10 && s[4] == '-' && s[7] == '-'; }

std::string mdy_to_iso(const std::string& s) {
  if (s.size() != 10 || s[2] != '/' || s[5] != '/') return {};
  return s.substr(6, 4) + "-" + s.substr(0, 2) + "-" + s.substr(3, 2);
}

long long days_from_civil(long long y, unsigned m, unsigned d) {
  y -= m <= 2;
  long long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = static_cast<unsigned>(y - era * 400);
  unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<long long>(doe) - 719468;
}

std::string civil_string(long long z) {
  z += 719468;
  long long era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = static_cast<unsigned>(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long long y = static_cast<long long>(yoe) + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  unsigned d = doy - (153 * mp + 2) / 5 + 1;
  unsigned m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
  char buf[16];
  std::snprintf(buf, sizeof buf, "%04lld-%02u-%02u", y, m, d);
  return buf;
}

std::string add_days(const std::string& iso, long long n) {
  long long y = std::stoll(iso.substr(0, 4));
  unsigned m = static_cast<unsigned>(std::stoul(iso.substr(5, 2)));
  unsigned d = static_cast<unsigned>(std::stoul(iso.substr(8, 2)));
  return civil_string(days_from_civil(y, m, d) + n);
}

std::string iso_from_epoch(long long t) {
  std::time_t tt = static_cast<std::time_t>(t);
  std::tm tm{};
  gmtime_r(&tt, &tm);
  char b[11];
  std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
  return b;
}

// ---------------------------------------------------------------- tables

struct Table {
  std::vector<std::string> header;
  std::vector<std::vector<std::string>> rows;
  size_t col(const std::string& name) const {
    for (size_t i = 0; i < header.size(); ++i)
      if (header[i] == name) return i;
    throw std::runtime_error("missing column " + name);
  }
};

Table read_table(const fs::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot read " + path.string());
  Table t;
  std::string line;
  if (!std::getline(in, line)) throw std::runtime_error("empty file " + path.string());
  t.header = split_csv(line);
  while (std::getline(in, line))
    if (!line.empty()) t.rows.push_back(split_csv(line));
  return t;
}

std::string field(const std::vector<std::string>& row, size_t c) { return c < row.size() ? row[c] : std::string{}; }

// ---------------------------------------------------------------- calendar and publication rules

struct Calendar {
  std::vector<std::string> days;  // NYSE sessions from SPY history, ISO, sorted, unique
  size_t n() const { return days.size(); }
  size_t after(const std::string& d) const {  // first session strictly after d
    return static_cast<size_t>(std::upper_bound(days.begin(), days.end(), d) - days.begin());
  }
  size_t on_or_after(const std::string& d) const {  // first session on or after d
    return static_cast<size_t>(std::lower_bound(days.begin(), days.end(), d) - days.begin());
  }
};

// A rule maps a source date to the first session index at which the value may be used. Indices >= n are dropped.
using Rule = std::function<size_t(const std::string&)>;

Rule same_day(const Calendar& c) { return [&c](const std::string& d) { return c.on_or_after(d); }; }
Rule next_session(const Calendar& c) { return [&c](const std::string& d) { return c.after(d); }; }
Rule sessions_later(const Calendar& c, size_t k) {  // usable on the k-th session after d
  return [&c, k](const std::string& d) { return c.after(d) + k - 1; };
}
Rule h41_release(const Calendar& c) {  // Wednesday observation, released Thursday 16:30 ET
  return [&c](const std::string& d) { return c.on_or_after(add_days(d, 1)); };
}
Rule tga_publication(const Calendar& c) {  // record d, published the next business day, usable the session after
  return [&c](const std::string& d) { return c.after(d) + 1; };
}

// ---------------------------------------------------------------- as-of series

Series carry_forward(const Calendar& c, const std::map<size_t, double>& usable_at) {
  Series out(c.n());
  Opt current;
  auto it = usable_at.begin();
  for (size_t i = 0; i < c.n(); ++i) {
    while (it != usable_at.end() && it->first <= i) { current = it->second; ++it; }
    out[i] = current;
  }
  return out;
}

// Latest observation whose rule-mapped session is <= i. Observations must be in date order.
Series asof(const Calendar& c, const std::map<std::string, double>& obs, const Rule& rule) {
  std::map<size_t, double> at;
  for (const auto& [date, value] : obs) {
    size_t k = rule(date);
    if (k < c.n()) at[k] = value;
  }
  return carry_forward(c, at);
}

// Value on exactly that session (used only for beta regressions over past sessions).
Series dated(const Calendar& c, const std::map<std::string, double>& obs) {
  Series out(c.n());
  for (size_t i = 0; i < c.n(); ++i) {
    auto it = obs.find(c.days[i]);
    if (it != obs.end()) out[i] = it->second;
  }
  return out;
}

Series change(const Series& v, size_t k) {
  Series out(v.size());
  for (size_t i = k; i < v.size(); ++i)
    if (v[i] && v[i - k]) out[i] = *v[i] - *v[i - k];
  return out;
}

// Standardize x[i] against the w values before it: (x[i] - mean) / sd. Needs w/2 values and positive variance.
Series standardize(const Series& x, size_t w) {
  Series out(x.size());
  for (size_t i = w; i < x.size(); ++i) {
    if (!x[i]) continue;
    double s = 0, ss = 0;
    size_t cnt = 0;
    for (size_t j = i - w; j < i; ++j)
      if (x[j]) { s += *x[j]; ss += *x[j] * *x[j]; ++cnt; }
    if (cnt < w / 2 || cnt == 0) continue;
    double mean = s / static_cast<double>(cnt);
    double var = ss / static_cast<double>(cnt) - mean * mean;
    if (var > 1e-12) out[i] = (*x[i] - mean) / std::sqrt(var);
  }
  return out;
}

Series combine(const Series& a, const Series& b, const std::function<double(double, double)>& f) {
  Series out(a.size());
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i] && b[i]) out[i] = f(*a[i], *b[i]);
  return out;
}

// Fail closed on a stale daily feed: a value that never changes for more than 10 sessions is an error, not data.
void require_fresh(const Series& v, const std::string& name) {
  size_t run = 0, longest = 0;
  for (size_t i = 1; i < v.size(); ++i) {
    if (v[i] && v[i - 1] && *v[i] == *v[i - 1]) longest = std::max(longest, ++run);
    else run = 0;
  }
  if (longest > 10) throw std::runtime_error(name + ": value unchanged for " + std::to_string(longest) + " sessions");
}

// ---------------------------------------------------------------- units and small formulas

double dollars_to_millions(double dollars) { return dollars / 1e6; }

// WALCL, TGA and reverse repo must share units: all three in millions of dollars.
double net_liquidity(double walcl_millions, double tga_millions, double rrp_millions) {
  return walcl_millions - tga_millions - rrp_millions;
}

// OLS slope of y on x, from (x, y) pairs. NaN if there is no variation in x.
double slope(const std::vector<std::pair<double, double>>& xy) {
  if (xy.size() < 2) return kNaN;
  double mx = 0, my = 0;
  for (const auto& [x, y] : xy) { mx += x; my += y; }
  mx /= static_cast<double>(xy.size());
  my /= static_cast<double>(xy.size());
  double cov = 0, var = 0;
  for (const auto& [x, y] : xy) { cov += (x - mx) * (y - my); var += (x - mx) * (x - mx); }
  return var > 1e-15 ? cov / var : kNaN;
}

// Beta times the latest known shock (now minus previous known value). NaN unless all inputs exist.
double interaction(double beta, const Opt& now, const Opt& previous) {
  if (!std::isfinite(beta) || !now || !previous) return kNaN;
  return beta * (*now - *previous);
}

// First-release level changes standardized against the 12 earlier changes (at least 6 needed).
std::vector<double> release_z(const std::vector<double>& levels) {
  std::vector<double> z(levels.size(), kNaN);
  std::vector<double> deltas;
  for (size_t k = 1; k < levels.size(); ++k) {
    double delta = levels[k] - levels[k - 1];
    if (deltas.size() >= 6) {
      size_t begin = deltas.size() > 12 ? deltas.size() - 12 : 0;
      size_t m = deltas.size() - begin;
      double mean = 0, sq = 0;
      for (size_t j = begin; j < deltas.size(); ++j) { mean += deltas[j]; sq += deltas[j] * deltas[j]; }
      mean /= static_cast<double>(m);
      double var = sq / static_cast<double>(m) - mean * mean;
      if (var > 1e-12) z[k] = (delta - mean) / std::sqrt(var);
    }
    deltas.push_back(delta);
  }
  return z;
}

struct AuctionResult {
  size_t avail;
  std::string term;
  double btc;    // bid-to-cover ratio
  double share;  // indirect accepted / total accepted
};

// Deviation of the latest result known at session i from the mean of earlier results for the same term
// in the 126 sessions before it. Needs at least three earlier results. Input sorted by avail.
std::pair<double, double> auction_deviation(const std::vector<AuctionResult>& rs, size_t i) {
  auto end = std::upper_bound(rs.begin(), rs.end(), i, [](size_t v, const AuctionResult& r) { return v < r.avail; });
  if (end == rs.begin()) return {kNaN, kNaN};
  const AuctionResult& last = *(end - 1);
  double sb = 0, ss = 0;
  size_t nb = 0, ns = 0;
  for (const auto& r : rs) {
    if (r.term != last.term || r.avail >= last.avail || r.avail + kBetaWindow < last.avail) continue;
    if (std::isfinite(r.btc)) { sb += r.btc; ++nb; }
    if (std::isfinite(r.share)) { ss += r.share; ++ns; }
  }
  double bdev = nb >= 3 ? last.btc - sb / static_cast<double>(nb) : kNaN;
  double sdev = ns >= 3 ? last.share - ss / static_cast<double>(ns) : kNaN;
  return {bdev, sdev};
}

// Relative revision of each vintage: mean over observations first published before it of (value - first) / |first|.
std::map<std::string, double> relative_revision_by_vintage(const std::map<std::string, std::map<std::string, double>>& by_vintage,
                                                            const std::map<std::string, double>& first,
                                                            const std::map<std::string, std::string>& first_vintage) {
  std::map<std::string, double> out;
  for (const auto& [vintage, values] : by_vintage) {
    double s = 0;
    size_t n = 0;
    for (const auto& [obs, value] : values) {
      auto f = first.find(obs);
      if (f == first.end() || f->second == 0 || !(first_vintage.at(obs) < vintage)) continue;
      s += (value - f->second) / std::abs(f->second);
      ++n;
    }
    if (n) out[vintage] = s / static_cast<double>(n);
  }
  return out;
}

// ---------------------------------------------------------------- raw readers

std::map<std::string, double> read_date_value(const fs::path& path) {
  Table t = read_table(path);
  if (t.header.size() < 2) throw std::runtime_error("expected date,value in " + path.string());
  std::map<std::string, double> out;
  for (const auto& row : t.rows) {
    std::string d = field(row, 0);
    if (!is_iso(d)) continue;
    if (auto v = parse_number(field(row, 1))) out[d] = *v;
  }
  return out;
}

// The balance of one TGA row. Rows labelled "Closing Balance" (2022 onward) carry null in close_today_bal and the
// closing value in open_today_bal; the 2022-01-03 opening of the next day equals it, which is how this was checked.
Opt tga_balance(const std::string& label, const std::string& close_today, const std::string& open_today) {
  if (label == "Treasury General Account (TGA) Closing Balance") return parse_number(open_today);
  return parse_number(close_today);
}

// Federal Reserve Account, TGA closing balance and the older TGA label. One label per date, best label first.
std::map<std::string, double> read_tga(const fs::path& path) {
  Table t = read_table(path);
  size_t cd = t.col("record_date"), ca = t.col("account_type"), cc = t.col("close_today_bal"), co = t.col("open_today_bal");
  const std::vector<std::string> labels{"Treasury General Account (TGA) Closing Balance", "Federal Reserve Account",
                                        "Treasury General Account (TGA)"};
  std::map<std::string, std::pair<size_t, double>> best;
  for (const auto& row : t.rows) {
    std::string d = field(row, cd);
    if (!is_iso(d)) continue;
    auto rank = std::find(labels.begin(), labels.end(), field(row, ca));
    if (rank == labels.end()) continue;
    auto v = tga_balance(field(row, ca), field(row, cc), field(row, co));
    if (!v) continue;
    size_t r = static_cast<size_t>(rank - labels.begin());
    auto it = best.find(d);
    if (it == best.end() || r < it->second.first) best[d] = {r, *v};
  }
  std::map<std::string, double> out;
  for (const auto& [d, rv] : best) out[d] = rv.second;
  return out;
}

// Treasury curves: wanted = (column name, key). Keys are nom3m, nom2y, nom5y, nom10y, real5y, real10y.
void read_curves(const fs::path& raw, const std::string& prefix, const std::vector<std::pair<std::string, std::string>>& wanted,
                 std::map<std::string, std::map<std::string, double>>& out) {
  for (const auto& e : fs::directory_iterator(raw)) {
    auto fn = e.path().filename().string();
    if (fn.rfind(prefix, 0) != 0 || e.path().extension() != ".csv") continue;
    Table t = read_table(e.path());
    size_t cd = t.col("Date");
    std::vector<std::pair<size_t, std::string>> cols;
    for (const auto& [name, key] : wanted) cols.emplace_back(t.col(name), key);
    for (const auto& row : t.rows) {
      std::string d = mdy_to_iso(field(row, cd));
      if (d.empty()) continue;
      for (const auto& [c, key] : cols)
        if (auto v = parse_number(field(row, c))) out[key][d] = *v;
    }
  }
}

struct Alfred {
  std::map<std::string, double> first;                         // observation -> first-release value
  std::map<std::string, std::string> first_vintage;            // observation -> earliest vintage containing it
  std::map<std::string, std::map<std::string, double>> by_vintage;  // vintage -> observation -> value
};

Alfred read_alfred(const fs::path& raw, const std::string& id) {
  Alfred a;
  const std::string prefix = "alfred_" + id + "_";
  for (const auto& e : fs::directory_iterator(raw)) {
    auto fn = e.path().filename().string();
    if (fn.rfind(prefix, 0) != 0 || e.path().extension() != ".csv") continue;
    Table t = read_table(e.path());
    size_t cv = t.col("vintage_date"), co = t.col("observation_date"), cx = t.col("value");
    for (const auto& row : t.rows) {
      std::string v = field(row, cv), o = field(row, co);
      auto x = parse_number(field(row, cx));
      if (!is_iso(v) || !is_iso(o) || !x) continue;
      a.by_vintage[v][o] = *x;
      auto it = a.first_vintage.find(o);
      if (it == a.first_vintage.end() || v < it->second) {
        a.first_vintage[o] = v;
        a.first[o] = *x;
      }
    }
  }
  return a;
}

// ---------------------------------------------------------------- feature metadata

struct Meta {
  const char* name;
  const char* definition;
  const char* source;
  const char* publication;
  const char* vintage;    // real_time or revised
  const char* direction;  // + - none
  const char* rationale;
};

const char* kH41 = "Federal Reserve H.4.1 via FRED (WALCL, WRESBAL)";
const char* kH41Rule = "dated Wednesday; released Thursday 16:30 ET; usable from Thursday's session (Friday if Thursday is a holiday)";
const char* kTga = "Treasury Fiscal Data operating cash balance, Federal Reserve Account / TGA closing balance (millions)";
const char* kTgaRule = "record date d; published next business day; usable from the session after that publication day";
const char* kRrp = "New York Fed reverse repo operations, accepted amount summed by date (dollars, converted to millions)";
const char* kRrpRule = "same-day operations; usable on the operation date";
const char* kSofr = "New York Fed SOFR percent rate";
const char* kSofrRule = "effective date d; published next morning; usable from the next session";
const char* kCurve = "U.S. Treasury daily par yield curve (percent)";
const char* kCurveRule = "curve dated d is published that evening; usable from the session after d";
const char* kReal = "U.S. Treasury daily real yield curve (percent)";
const char* kFred1 = "FRED daily series; usable from the session after its date";
const char* kFred5 = "FRED daily series; usable five sessions after its date";
const char* kAlfred = "FRED/ALFRED monthly vintages (first-release changes and vintage revisions)";
const char* kAlfredRule = "vintage V is usable from the first session on or after V (monthly, so release timing is coarse)";
const char* kAuction = "Treasury Fiscal Data auctions_query, bid-to-cover and indirect accepted share";
const char* kAuctionRule = "usable from max(record_date, auction_date); record_date equals the issue date in every row";
const char* kEtf = "ETF closes from backend/data/history, with Treasury 10-year and FRED WTI shocks";
const char* kEtfRule = "returns known at their close; beta uses sessions up to t-1; the shock is the change in the latest known value";

const std::vector<Meta> kMarketMeta = {
    {"walcl_chg21", "21-session change in Federal Reserve total assets (WALCL, millions)", kH41, kH41Rule, "revised", "+",
     "Balance-sheet expansion is a liquidity tailwind; H.4.1 is revised, so it cannot be selected"},
    {"walcl_z63", "WALCL standardized against the preceding 63 sessions", kH41, kH41Rule, "revised", "+",
     "Level of balance-sheet liquidity relative to its recent range"},
    {"wresbal_chg21", "21-session change in reserve balances held at Federal Reserve Banks (WRESBAL, millions)", kH41, kH41Rule, "revised", "+",
     "Bank reserves are the marginal liquidity the banking system holds"},
    {"wresbal_z63", "WRESBAL standardized against the preceding 63 sessions", kH41, kH41Rule, "revised", "+",
     "Reserve level relative to its recent range"},
    {"net_liquidity_level", "WALCL minus TGA minus reverse repo accepted balance, all in millions of dollars", "H.4.1 WALCL; Treasury TGA; NY Fed reverse repo",
     "conservative lag of each component; net value usable when all three are known", "revised", "+",
     "Net liquidity is the standard Fed-based liquidity measure; it inherits WALCL revisions"},
    {"net_liquidity_chg5", "five-session change in net liquidity (millions)", "H.4.1 WALCL; Treasury TGA; NY Fed reverse repo",
     "as net_liquidity_level", "revised", "+", "Short-run liquidity impulse"},
    {"net_liquidity_chg21", "21-session change in net liquidity (millions)", "H.4.1 WALCL; Treasury TGA; NY Fed reverse repo",
     "as net_liquidity_level", "revised", "+", "Monthly liquidity impulse"},
    {"net_liquidity_z63", "net liquidity standardized against the preceding 63 sessions", "H.4.1 WALCL; Treasury TGA; NY Fed reverse repo",
     "as net_liquidity_level", "revised", "+", "Liquidity relative to its recent range"},
    {"tga_chg5", "five-session change in the Treasury General Account (millions)", kTga, kTgaRule, "real_time", "-",
     "Treasury cash build drains reserves; the daily DTS is treated as not revised"},
    {"tga_z63", "TGA standardized against the preceding 63 sessions", kTga, kTgaRule, "real_time", "-",
     "TGA level relative to its recent range"},
    {"rrp_chg5", "five-session change in reverse repo accepted balance (millions)", kRrp, kRrpRule, "real_time", "-",
     "Rising reverse repo takes cash out of the market"},
    {"sofr_z21", "SOFR standardized against the preceding 21 sessions", kSofr, kSofrRule, "real_time", "-",
     "Funding stress shows as an unusually high secured rate"},
    {"sofr_minus_3m", "SOFR minus the 3-month Treasury yield (percentage points)", kSofr, kSofrRule, "real_time", "-",
     "Funding premium over the bill curve"},
    {"nominal_10y_level", "10-year nominal Treasury yield (percent)", kCurve, kCurveRule, "real_time", "none",
     "Level of the long rate; sign has no prior"},
    {"nominal_10y_chg1", "one-session change in the 10-year yield (percentage points)", kCurve, kCurveRule, "real_time", "-",
     "Rising long yields tighten financial conditions"},
    {"nominal_10y_chg5", "five-session change in the 10-year yield (percentage points)", kCurve, kCurveRule, "real_time", "-",
     "Weekly rate impulse"},
    {"nominal_10y_chg21", "21-session change in the 10-year yield (percentage points)", kCurve, kCurveRule, "real_time", "-",
     "Monthly rate impulse"},
    {"nominal_10y_z63", "10-year yield standardized against the preceding 63 sessions", kCurve, kCurveRule, "real_time", "-",
     "Yield relative to its recent range"},
    {"nominal_10y_shock_z63", "one-session 10-year change divided by the trailing 63-session standard deviation of such changes",
     kCurve, kCurveRule, "real_time", "-", "Size of the latest rate move relative to recent moves"},
    {"nominal_2s10s_level", "10-year minus 2-year nominal yield (percentage points)", kCurve, kCurveRule, "real_time", "none",
     "Curve slope; no direction fixed in advance"},
    {"nominal_2s10s_chg5", "five-session change in the 10-year minus 2-year spread", kCurve, kCurveRule, "real_time", "none",
     "Curve steepening or flattening"},
    {"nominal_2s10s_chg21", "21-session change in the 10-year minus 2-year spread", kCurve, kCurveRule, "real_time", "none",
     "Monthly curve shape change"},
    {"nominal_3m10y_level", "10-year minus 3-month nominal yield (percentage points)", kCurve, kCurveRule, "real_time", "none",
     "Term spread; the inversion signal is not given a prior sign here"},
    {"nominal_3m10y_chg5", "five-session change in the 10-year minus 3-month spread", kCurve, kCurveRule, "real_time", "none",
     "Term-spread movement"},
    {"nominal_curvature_level", "2 times 5-year minus 2-year minus 10-year yield (percentage points)", kCurve, kCurveRule, "real_time", "none",
     "Curvature of the nominal curve"},
    {"nominal_curvature_chg5", "five-session change in nominal curvature", kCurve, kCurveRule, "real_time", "none",
     "Curvature movement"},
    {"real_10y_level", "10-year real Treasury yield (percent)", kReal, kCurveRule, "real_time", "none",
     "Real rate level; no direction fixed in advance"},
    {"real_10y_chg5", "five-session change in the 10-year real yield (percentage points)", kReal, kCurveRule, "real_time", "-",
     "Rising real rates tighten conditions"},
    {"real_10y_z63", "10-year real yield standardized against the preceding 63 sessions", kReal, kCurveRule, "real_time", "-",
     "Real rate relative to its recent range"},
    {"real_10y_shock_z63", "one-session 10-year real-yield change divided by its trailing 63-session standard deviation", kReal,
     kCurveRule, "real_time", "-", "Size of the latest real-rate move"},
    {"breakeven_10y_level", "10-year inflation breakeven (FRED T10YIE, percent)", "FRED T10YIE", kFred1, "real_time", "none",
     "Market-implied inflation expectation"},
    {"breakeven_10y_chg5", "five-session change in the 10-year breakeven (percentage points)", "FRED T10YIE", kFred1, "real_time", "none",
     "Inflation expectation movement"},
    {"breakeven_10y_shock_z63", "one-session 10-year breakeven change divided by its trailing 63-session standard deviation",
     "FRED T10YIE", kFred1, "real_time", "none", "Size of the latest breakeven move"},
    {"breakeven_5y_chg5", "five-session change in the 5-year breakeven (percentage points)", "FRED T5YIE", kFred1, "real_time", "none",
     "Short-horizon inflation expectation movement"},
    {"baa_spread_level", "Moody's Baa corporate yield minus 10-year Treasury yield (percentage points)", "FRED BAA10Y", kFred1,
     "revised", "-", "Credit spread; wider spreads signal stress (FRED index is revised, so not selectable)"},
    {"baa_spread_chg21", "21-session change in the Baa corporate spread (percentage points)", "FRED BAA10Y", kFred1, "revised", "-",
     "Monthly credit-stress impulse (revised source)"},
    {"dtwexbgs_chg21", "21-session change in the broad trade-weighted dollar index (FRED DTWEXBGS)", "FRED DTWEXBGS", kFred5,
     "revised", "-", "Strong dollar is a headwind for multinational and commodity earnings"},
    {"dexuseu_chg21", "21-session change in dollars per euro (FRED DEXUSEU)", "FRED DEXUSEU", kFred5, "real_time", "none",
     "Bilateral exchange-rate movement; sector sign not fixed"},
    {"oil_level", "WTI crude spot price (FRED DCOILWTICO, dollars per barrel)", "FRED DCOILWTICO", kFred1, "real_time", "none",
     "Oil price level; sector sign not fixed"},
    {"oil_chg5", "five-session change in WTI (dollars per barrel)", "FRED DCOILWTICO", kFred1, "real_time", "none",
     "Oil weekly move"},
    {"oil_chg21", "21-session change in WTI (dollars per barrel)", "FRED DCOILWTICO", kFred1, "real_time", "none",
     "Oil monthly move"},
    {"oil_z63", "WTI standardized against the preceding 63 sessions", "FRED DCOILWTICO", kFred1, "real_time", "none",
     "Oil level relative to its recent range"},
    {"oil_shock_z63", "one-session WTI change divided by its trailing 63-session standard deviation", "FRED DCOILWTICO", kFred1,
     "real_time", "none", "Size of the latest oil move"},
    {"henry_hub_chg21", "21-session change in Henry Hub natural gas (FRED DHHNGSP)", "FRED DHHNGSP", kFred5, "real_time", "none",
     "Gas price movement"},
    {"oil_gas_spread_level", "WTI minus Henry Hub, dollars per barrel minus dollars per MMBtu; units differ, so this is a level comparison only",
     "FRED DCOILWTICO; FRED DHHNGSP", kFred5, "real_time", "none", "Energy price spread; not a margin measure"},
    {"macro_release_surprise", "mean standardized first-release change of the most recent releases (PAYEMS, UNRATE, CPIAUCSL, "
     "CPILFESL, RSAFS, INDPRO, ICSA, NFCI)", kAlfred, kAlfredRule, "real_time", "+",
     "Positive surprise to activity and inflation data; first-release vintages are point in time"},
    {"macro_revision", "mean relative revision of the latest vintage available, across the same eight series", kAlfred, kAlfredRule,
     "real_time", "none", "Revision size is a data-quality signal with no fixed sign"},
    {"auction_bid_cover_dev", "latest bid-to-cover ratio minus the mean of earlier results for the same term in 126 sessions",
     kAuction, kAuctionRule, "real_time", "none", "Auction demand relative to recent demand for that term"},
    {"auction_indirect_share_dev", "latest indirect accepted share minus the mean of earlier results for the same term in 126 sessions",
     kAuction, kAuctionRule, "real_time", "none", "Foreign and indirect demand relative to recent demand"},
};

const std::vector<Meta> kEtfMeta = {
    {"beta_rate", "trailing 126-session OLS slope of ETF daily return on the 10-year yield change", kEtf, kEtfRule, "real_time", "none",
     "Rate sensitivity of the ETF over the most recent window"},
    {"beta_oil", "trailing 126-session OLS slope of ETF daily return on the WTI change", kEtf, kEtfRule, "real_time", "none",
     "Oil sensitivity of the ETF over the most recent window"},
    {"beta_rate_x_shock", "beta_rate times the latest known 10-year yield change", kEtf, kEtfRule, "real_time", "+",
     "Predicted ETF move from the latest rate shock, if the shock carries into the next session"},
    {"beta_oil_x_shock", "beta_oil times the latest known WTI change", kEtf, kEtfRule, "real_time", "+",
     "Predicted ETF move from the latest oil shock, if the shock carries into the next session"},
};

// ---------------------------------------------------------------- build

struct Panel {
  Calendar cal;
  std::map<std::string, Series> market;                      // feature name -> market-wide series
  std::map<std::string, std::map<std::string, Series>> etf;  // symbol -> feature name -> series
  std::map<std::string, std::vector<bool>> priced;           // symbol -> has a close on session i
  std::string check;                                         // printed net-liquidity arithmetic
};

Calendar load_sessions(const fs::path& spy) {
  Table t = read_table(spy);
  size_t ct = t.col("timestamp_utc");
  Calendar c;
  for (const auto& row : t.rows) {
    auto v = parse_number(field(row, ct));
    if (!v) continue;
    std::string d = iso_from_epoch(static_cast<long long>(*v));
    if (d <= kSealedFrom) c.days.push_back(d);
  }
  std::sort(c.days.begin(), c.days.end());
  c.days.erase(std::unique(c.days.begin(), c.days.end()), c.days.end());
  if (c.days.empty()) throw std::runtime_error("no sessions in SPY history");
  return c;
}

std::map<std::string, double> close_by_date(const fs::path& path) {
  Table t = read_table(path);
  size_t ct = t.col("timestamp_utc"), cc = t.col("close");
  std::map<std::string, double> out;
  for (const auto& row : t.rows) {
    auto ts = parse_number(field(row, ct));
    auto close = parse_number(field(row, cc));
    if (ts && close) out[iso_from_epoch(static_cast<long long>(*ts))] = *close;
  }
  return out;
}

std::vector<std::string> etf_symbols(const fs::path& config) {
  std::ifstream in(config);
  std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::regex re("\\\"symbol\\\"\\s*:\\s*\\\"([A-Z]+)\\\"");
  std::vector<std::string> out;
  for (std::sregex_iterator it(all.begin(), all.end(), re), end; it != end; ++it) out.push_back((*it)[1]);
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  if (out.empty()) throw std::runtime_error("ETF universe has no symbols");
  return out;
}

Panel build_panel(const fs::path& root, const fs::path& raw) {
  Panel p;
  p.cal = load_sessions(root / "backend/data/history/SPY.csv");
  const Calendar& cal = p.cal;
  const size_t n = cal.n();

  // Rates and balance sheet.
  auto h41 = h41_release(cal);
  Series walcl = asof(cal, read_date_value(raw / "fred_WALCL.csv"), h41);
  Series wresbal = asof(cal, read_date_value(raw / "fred_WRESBAL.csv"), h41);
  Series tga = asof(cal, read_tga(raw / "tga.csv"), tga_publication(cal));
  Series rrp = asof(cal, [&] {
    auto m = read_date_value(raw / "reverse_repo.csv");
    for (auto& [d, v] : m) v = dollars_to_millions(v);
    return m;
  }(), same_day(cal));
  Series sofr = asof(cal, read_date_value(raw / "sofr.csv"), next_session(cal));
  require_fresh(tga, "tga");
  require_fresh(rrp, "reverse_repo");

  std::map<std::string, std::map<std::string, double>> curves;
  read_curves(raw, "treasury_daily_treasury_yield_curve_",
              {{"3 Mo", "nom3m"}, {"2 Yr", "nom2y"}, {"5 Yr", "nom5y"}, {"10 Yr", "nom10y"}}, curves);
  read_curves(raw, "treasury_daily_treasury_real_yield_curve_", {{"10 YR", "real10y"}}, curves);
  Series n3m = asof(cal, curves["nom3m"], next_session(cal));
  Series n2 = asof(cal, curves["nom2y"], next_session(cal));
  Series n5 = asof(cal, curves["nom5y"], next_session(cal));
  Series n10 = asof(cal, curves["nom10y"], next_session(cal));
  Series r10 = asof(cal, curves["real10y"], next_session(cal));
  // Dated 10-year yield for beta regressions: a past session's value, used only once it is known.
  Series n10_dated = dated(cal, curves["nom10y"]);
  require_fresh(n10, "nominal_10y");

  Series t10 = asof(cal, read_date_value(raw / "fred_T10YIE.csv"), next_session(cal));
  Series t5 = asof(cal, read_date_value(raw / "fred_T5YIE.csv"), next_session(cal));
  Series baa = asof(cal, read_date_value(raw / "fred_BAA10Y.csv"), next_session(cal));
  Series dxy = asof(cal, read_date_value(raw / "fred_DTWEXBGS.csv"), sessions_later(cal, 5));
  Series eur = asof(cal, read_date_value(raw / "fred_DEXUSEU.csv"), sessions_later(cal, 5));
  Series hh = asof(cal, read_date_value(raw / "fred_DHHNGSP.csv"), sessions_later(cal, 5));
  auto oil_obs = read_date_value(raw / "fred_DCOILWTICO.csv");
  Series oil = asof(cal, oil_obs, next_session(cal));
  Series oil_dated = dated(cal, oil_obs);

  // Net liquidity: every component is in millions of dollars.
  Series net(n);
  for (size_t i = 0; i < n; ++i)
    if (walcl[i] && tga[i] && rrp[i]) net[i] = net_liquidity(*walcl[i], *tga[i], *rrp[i]);
  for (size_t i = 0; i < n; ++i) {
    if (cal.days[i] != "2024-06-28") continue;
    std::ostringstream o;
    o << std::setprecision(12) << "check 2024-06-28 (millions): WALCL " << walcl[i].value_or(kNaN) << " - TGA "
      << tga[i].value_or(kNaN) << " - RRP " << rrp[i].value_or(kNaN) << " = net " << net[i].value_or(kNaN);
    p.check = o.str();
  }

  auto& m = p.market;
  m["walcl_chg21"] = change(walcl, 21);
  m["walcl_z63"] = standardize(walcl, 63);
  m["wresbal_chg21"] = change(wresbal, 21);
  m["wresbal_z63"] = standardize(wresbal, 63);
  m["net_liquidity_level"] = net;
  m["net_liquidity_chg5"] = change(net, 5);
  m["net_liquidity_chg21"] = change(net, 21);
  m["net_liquidity_z63"] = standardize(net, 63);
  m["tga_chg5"] = change(tga, 5);
  m["tga_z63"] = standardize(tga, 63);
  m["rrp_chg5"] = change(rrp, 5);
  m["sofr_z21"] = standardize(sofr, 21);
  m["sofr_minus_3m"] = combine(sofr, n3m, [](double a, double b) { return a - b; });

  m["nominal_10y_level"] = n10;
  m["nominal_10y_chg1"] = change(n10, 1);
  m["nominal_10y_chg5"] = change(n10, 5);
  m["nominal_10y_chg21"] = change(n10, 21);
  m["nominal_10y_z63"] = standardize(n10, 63);
  m["nominal_10y_shock_z63"] = standardize(change(n10, 1), 63);
  Series s2s10 = combine(n10, n2, [](double a, double b) { return a - b; });
  m["nominal_2s10s_level"] = s2s10;
  m["nominal_2s10s_chg5"] = change(s2s10, 5);
  m["nominal_2s10s_chg21"] = change(s2s10, 21);
  Series s3m10 = combine(n10, n3m, [](double a, double b) { return a - b; });
  m["nominal_3m10y_level"] = s3m10;
  m["nominal_3m10y_chg5"] = change(s3m10, 5);
  Series curv(n);
  for (size_t i = 0; i < n; ++i)
    if (n5[i] && n2[i] && n10[i]) curv[i] = 2 * *n5[i] - *n2[i] - *n10[i];
  m["nominal_curvature_level"] = curv;
  m["nominal_curvature_chg5"] = change(curv, 5);

  m["real_10y_level"] = r10;
  m["real_10y_chg5"] = change(r10, 5);
  m["real_10y_z63"] = standardize(r10, 63);
  m["real_10y_shock_z63"] = standardize(change(r10, 1), 63);

  m["breakeven_10y_level"] = t10;
  m["breakeven_10y_chg5"] = change(t10, 5);
  m["breakeven_10y_shock_z63"] = standardize(change(t10, 1), 63);
  m["breakeven_5y_chg5"] = change(t5, 5);

  m["baa_spread_level"] = baa;
  m["baa_spread_chg21"] = change(baa, 21);
  m["dtwexbgs_chg21"] = change(dxy, 21);
  m["dexuseu_chg21"] = change(eur, 21);

  m["oil_level"] = oil;
  m["oil_chg5"] = change(oil, 5);
  m["oil_chg21"] = change(oil, 21);
  m["oil_z63"] = standardize(oil, 63);
  m["oil_shock_z63"] = standardize(change(oil, 1), 63);
  m["henry_hub_chg21"] = change(hh, 21);
  m["oil_gas_spread_level"] = combine(oil, hh, [](double a, double b) { return a - b; });

  // Macro first releases and vintage revisions.
  const std::vector<std::string> macro_ids{"PAYEMS", "UNRATE", "CPIAUCSL", "CPILFESL", "RSAFS", "INDPRO", "ICSA", "NFCI"};
  std::map<size_t, std::pair<double, size_t>> surprise_sums;
  std::vector<std::map<std::string, double>> revisions;
  for (const auto& id : macro_ids) {
    Alfred a = read_alfred(raw, id);
    std::vector<std::string> obs;
    std::vector<double> levels;
    for (const auto& [o, v] : a.first) { obs.push_back(o); levels.push_back(v); }
    auto z = release_z(levels);
    for (size_t k = 1; k < obs.size(); ++k) {
      if (!std::isfinite(z[k])) continue;
      // Both releases must be public; the later of the two first-appearance vintages governs.
      const std::string& later = std::max(a.first_vintage.at(obs[k]), a.first_vintage.at(obs[k - 1]));
      size_t idx = cal.on_or_after(later);
      if (idx < n) { surprise_sums[idx].first += z[k]; surprise_sums[idx].second += 1; }
    }
    revisions.push_back(relative_revision_by_vintage(a.by_vintage, a.first, a.first_vintage));
  }
  std::map<size_t, double> surprise_at;
  for (const auto& [idx, sc] : surprise_sums) surprise_at[idx] = sc.first / static_cast<double>(sc.second);
  m["macro_release_surprise"] = carry_forward(cal, surprise_at);
  Series revision(n);
  for (size_t i = 0; i < n; ++i) {
    double s = 0;
    size_t cnt = 0;
    for (const auto& rev : revisions) {
      auto it = rev.upper_bound(cal.days[i]);  // vintage V usable when V <= session date
      if (it == rev.begin()) continue;
      s += std::prev(it)->second;
      ++cnt;
    }
    if (cnt) revision[i] = s / static_cast<double>(cnt);
  }
  m["macro_revision"] = revision;

  // Treasury auctions. Result usable from the later of record_date and auction_date.
  Table auc = read_table(raw / "auctions.csv");
  size_t cr = auc.col("record_date"), ca = auc.col("auction_date"), ct = auc.col("security_term"),
         cb = auc.col("bid_to_cover_ratio"), ci = auc.col("indirect_bidder_accepted"), cto = auc.col("total_accepted");
  std::vector<AuctionResult> results;
  for (const auto& row : auc.rows) {
    std::string rec = field(row, cr), date = field(row, ca);
    if (!is_iso(rec) || !is_iso(date)) continue;
    auto btc = parse_number(field(row, cb));
    if (!btc) continue;
    auto ind = parse_number(field(row, ci)), tot = parse_number(field(row, cto));
    double share = (ind && tot && *tot > 0) ? *ind / *tot : kNaN;
    size_t avail = cal.on_or_after(std::max(rec, date));
    if (avail < n) results.push_back({avail, field(row, ct), *btc, share});
  }
  std::sort(results.begin(), results.end(), [](const AuctionResult& a, const AuctionResult& b) {
    return a.avail == b.avail ? a.term < b.term : a.avail < b.avail;
  });
  Series bid(n), ind_share(n);
  for (size_t i = 0; i < n; ++i) {
    auto [bd, sd] = auction_deviation(results, i);
    if (std::isfinite(bd)) bid[i] = bd;
    if (std::isfinite(sd)) ind_share[i] = sd;
  }
  m["auction_bid_cover_dev"] = bid;
  m["auction_indirect_share_dev"] = ind_share;

  // ETF rows: beta to the 10-year and WTI, using past sessions only.
  for (const auto& sym : etf_symbols(root / "backend/config/etf_universe.json")) {
    auto closes = close_by_date(root / "backend/data/history" / (sym + ".csv"));
    Series close = dated(cal, closes);
    Series ret(n);
    for (size_t j = 1; j < n; ++j)
      if (close[j] && close[j - 1]) ret[j] = *close[j] / *close[j - 1] - 1.0;
    Series dy(n), dO(n);
    for (size_t j = 1; j < n; ++j) {
      if (n10_dated[j] && n10_dated[j - 1]) dy[j] = *n10_dated[j] - *n10_dated[j - 1];
      if (oil_dated[j] && oil_dated[j - 1]) dO[j] = *oil_dated[j] - *oil_dated[j - 1];
    }
    Series beta_r(n), beta_o(n), inter_r(n), inter_o(n);
    std::vector<bool> priced(n, false);
    for (size_t i = 0; i < n; ++i) {
      priced[i] = close[i].has_value();
      if (!close[i]) continue;
      std::vector<std::pair<double, double>> rate_pairs, oil_pairs;
      size_t from = i > kBetaWindow ? i - kBetaWindow : 0;
      for (size_t j = std::max<size_t>(from, 1); j < i; ++j) {  // sessions up to i-1 only
        if (!ret[j]) continue;
        if (dy[j]) rate_pairs.emplace_back(*dy[j], *ret[j]);
        if (dO[j]) oil_pairs.emplace_back(*dO[j], *ret[j]);
      }
      double br = rate_pairs.size() >= kBetaMinPairs ? slope(rate_pairs) : kNaN;
      double bo = oil_pairs.size() >= kBetaMinPairs ? slope(oil_pairs) : kNaN;
      if (std::isfinite(br)) beta_r[i] = br;
      if (std::isfinite(bo)) beta_o[i] = bo;
      // Latest known shock: the value known at session i minus the value known at session i-1.
      if (i >= 1) {
        inter_r[i] = interaction(br, n10[i], n10[i - 1]);
        inter_o[i] = interaction(bo, oil[i], oil[i - 1]);
      }
    }
    p.etf[sym] = {{"beta_rate", beta_r}, {"beta_oil", beta_o}, {"beta_rate_x_shock", inter_r}, {"beta_oil_x_shock", inter_o}};
    p.priced[sym] = priced;
  }
  return p;
}

std::string text(double x) {
  if (!std::isfinite(x)) return {};
  std::ostringstream o;
  o << std::setprecision(12) << x;
  return o.str();
}

std::string text(const Opt& x) { return x ? text(*x) : std::string{}; }

// Writes panel rows for both periods and records each column's first development date.
void write_panels(const Panel& p, const fs::path& data, std::vector<std::string>& names, std::vector<std::string>& first_date) {
  std::vector<std::string> market_names, etf_names;
  for (const auto& meta : kMarketMeta) market_names.push_back(meta.name);
  for (const auto& meta : kEtfMeta) etf_names.push_back(meta.name);
  names = market_names;
  names.insert(names.end(), etf_names.begin(), etf_names.end());
  first_date.assign(names.size(), std::string{});

  const fs::path dev_tmp = data / "panel_dev.csv.tmp", later_tmp = data / "panel_later.csv.tmp";
  std::ofstream dev(dev_tmp), later(later_tmp);
  if (!dev || !later) throw std::runtime_error("cannot write panel temporary files");
  auto header = [&](std::ostream& o) {
    o << "session_date,symbol";
    for (const auto& name : names) o << ',' << name;
    o << '\n';
  };
  header(dev);
  header(later);

  const size_t n_market = kMarketMeta.size();
  for (size_t i = 0; i < p.cal.n(); ++i) {
    const std::string& day = p.cal.days[i];
    const bool in_dev = day <= kDevEnd;
    std::ostream& out = in_dev ? static_cast<std::ostream&>(dev) : static_cast<std::ostream&>(later);
    auto emit = [&](const std::string& symbol, const std::vector<std::string>& cells) {
      out << day << ',' << symbol;
      for (const auto& c : cells) out << ',' << c;
      out << '\n';
      if (in_dev)
        for (size_t j = 0; j < cells.size(); ++j)
          if (!cells[j].empty() && first_date[j].empty()) first_date[j] = day;
    };
    // Market-wide row: market columns only. ETF columns stay empty and the scorer fills them from this row.
    std::vector<std::string> market_cells(names.size());
    for (size_t j = 0; j < n_market; ++j) market_cells[j] = text(p.market.at(kMarketMeta[j].name)[i]);
    emit("*", market_cells);
    // ETF rows: ETF columns only, and only on sessions where the ETF has a close.
    for (const auto& [symbol, features] : p.etf) {
      if (!p.priced.at(symbol)[i]) continue;
      std::vector<std::string> cells(names.size());
      for (size_t k = 0; k < kEtfMeta.size(); ++k) cells[n_market + k] = text(features.at(kEtfMeta[k].name)[i]);
      emit(symbol, cells);
    }
  }
  dev.close();
  later.close();
  if (!dev || !later) throw std::runtime_error("failed writing panel temporary files");
  fs::rename(dev_tmp, data / "panel_dev.csv");
  fs::rename(later_tmp, data / "panel_later.csv");
}

void write_dictionary(const fs::path& data, const std::vector<std::string>& first_date) {
  const fs::path tmp = data / "dictionary.tsv.tmp";
  std::ofstream out(tmp);
  if (!out) throw std::runtime_error("cannot write dictionary");
  out << "feature\tfamily\tdefinition\tsource\tpublication_rule\tvintage_status\tfirst_date\tprior_direction\trationale\n";
  size_t j = 0;
  auto write = [&](const Meta& meta) {
    out << meta.name << "\tmacro_liquidity\t" << meta.definition << '\t' << meta.source << '\t' << meta.publication << '\t'
        << meta.vintage << '\t' << (first_date[j].empty() ? "not_available" : first_date[j]) << '\t' << meta.direction << '\t'
        << meta.rationale << '\n';
    ++j;
  };
  for (const auto& meta : kMarketMeta) write(meta);
  for (const auto& meta : kEtfMeta) write(meta);
  out.close();
  if (!out) throw std::runtime_error("failed writing dictionary");
  fs::rename(tmp, data / "dictionary.tsv");
}

// ---------------------------------------------------------------- self-test

void self_test() {
  // Publication lags. A calendar holds the sessions that exist; rules return the first usable session index.
  Calendar c{{"2024-07-03", "2024-07-05", "2024-07-08", "2024-07-09"}};
  require(next_session(c)("2024-07-03") == 1, "daily FRED and Treasury curve dated 07-03 is usable 07-05, not 07-03");
  require(same_day(c)("2024-07-05") == 1, "reverse repo is usable on its own operation date");
  require(next_session(c)("2024-07-05") == 2, "SOFR dated 07-05 is usable 07-08");
  require(sessions_later(c, 1)("2024-07-03") == 1, "one-session rule equals the next session");
  require(sessions_later(c, 5)("2024-07-03") == 5, "five-session rule: usable on the fifth session after the date");
  require(tga_publication(c)("2024-07-03") == 2, "TGA record 07-03 is published 07-05 and usable 07-08");
  require(tga_publication(c)("2024-07-03") > next_session(c)("2024-07-03"), "TGA lags the next-session rule");

  // H.4.1: Wednesday observation, released Thursday. A Thursday holiday moves the release to Friday.
  Calendar normal{{"2024-07-03", "2024-07-04", "2024-07-05"}};
  require(h41_release(normal)("2024-07-03") == 1, "H.4.1 Wednesday 07-03 is usable on Thursday 07-04");
  Calendar thanksgiving{{"2024-11-27", "2024-11-29", "2024-12-02"}};  // Thursday 11-28 is a holiday
  require(h41_release(thanksgiving)("2024-11-27") == 1, "Thursday holiday: H.4.1 is usable on Friday 11-29");

  // ALFRED vintage choice: V usable from the first session on or after V.
  Calendar vint{{"2024-01-31", "2024-02-01", "2024-02-29", "2024-03-01"}};
  require(same_day(vint)("2024-02-29") == 2, "a vintage is usable on its own session date");
  require(same_day(c)("2024-07-06") == 2, "a Saturday vintage is usable from Monday 07-08");
  Series picked = asof(vint, {{"2024-01-31", 10.0}, {"2024-02-29", 12.0}}, same_day(vint));
  require(picked[1] && *picked[1] == 10.0, "2024-02-01 uses the 01-31 vintage, not the 02-29 vintage");
  require(picked[2] && *picked[2] == 12.0, "2024-02-29 uses the 02-29 vintage on the same day");

  // Prefix invariant for as-of values: cutting the inputs does not change earlier values.
  Calendar full{{"2024-01-02", "2024-01-03", "2024-02-01", "2024-03-01"}};
  Calendar cut{{"2024-01-02", "2024-01-03"}};
  Series a = asof(full, {{"2024-01-02", 1.0}, {"2024-02-01", 2.0}, {"2024-03-01", 3.0}}, next_session(full));
  Series b = asof(cut, {{"2024-01-02", 1.0}}, next_session(cut));
  require(a[0] == b[0] && a[1] == b[1], "as-of prefix invariant");

  // Units: net liquidity is computed in millions; reverse repo arrives in dollars.
  require(dollars_to_millions(850000000.0) == 850.0, "reverse repo dollars to millions");
  require(net_liquidity(7000000.0, 800000.0, dollars_to_millions(850000000.0)) == 6199150.0,
          "net liquidity 7,000,000 - 800,000 - 850 millions");
  require(add_days("2024-02-28", 1) == "2024-02-29" && add_days("2024-12-31", 1) == "2025-01-01", "date arithmetic");
  // TGA: the 2022-onward closing balance is in open_today_bal; older labels use close_today_bal.
  require(tga_balance("Treasury General Account (TGA) Closing Balance", "null", "744206") == std::optional<double>{744206.0},
          "TGA closing-balance row reads open_today_bal");
  require(tga_balance("Federal Reserve Account", "164963", "223452") == std::optional<double>{164963.0},
          "older Federal Reserve Account row reads close_today_bal");
  require(!tga_balance("Treasury General Account (TGA) Closing Balance", "null", "null"), "missing balance stays missing");

  // Hand-computed values, one per subfamily.
  Series x{1.0, 2.5, 4.0};
  require(change(x, 1)[2] && std::abs(*change(x, 1)[2] - 1.5) < 1e-12, "change: 4.0 - 2.5 = 1.5");
  Series z{1.0, 2.0, 3.0, 4.0};
  require(standardize(z, 3)[3] && std::abs(*standardize(z, 3)[3] - std::sqrt(6.0)) < 1e-12, "z-score: (4-2)/sqrt(2/3)");
  auto rz = release_z({0, 1, 4, 5, 8, 9, 12, 16});
  require(std::abs(rz[7] - 2.0) < 1e-12, "macro surprise: latest change 4 against 1,3,1,3,1,3 (mean 2, sd 1)");
  std::vector<AuctionResult> results{{0, "4-Week", 3.0, kNaN}, {1, "4-Week", 4.0, kNaN}, {2, "4-Week", 5.0, kNaN},
                                     {3, "4-Week", 8.0, kNaN}};
  require(std::abs(auction_deviation(results, 3).first - 4.0) < 1e-12, "auction: 8 against earlier mean 4");
  require(std::abs(slope({{1.0, 2.0}, {2.0, 4.0}, {3.0, 6.0}}) - 2.0) < 1e-12, "beta: slope 2");
  require(std::abs(interaction(2.0, Opt{1.5}, Opt{1.0}) - 1.0) < 1e-12, "beta times shock: 2 times 0.5");
  auto rev = relative_revision_by_vintage({{"2024-01-31", {{"o", 10.0}}}, {"2024-02-29", {{"o", 12.0}}}}, {{"o", 10.0}},
                                          {{"o", "2024-01-31"}});
  require(std::abs(rev.at("2024-02-29") - 0.2) < 1e-12, "revision: (12-10)/10");
  require(!rev.count("2024-01-31"), "a vintage that first published an observation has no revision");
  Series ten{4.2}, two{3.7};
  require(combine(ten, two, [](double a, double b) { return a - b; })[0] && std::abs(*combine(ten, two, [](double a, double b) { return a - b; })[0] - 0.5) < 1e-12,
          "curve slope: 10-year 4.2 minus 2-year 3.7 equals 0.5");
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc > 1 && std::string(argv[1]) == "--self-test") {
      self_test();
      std::cout << "macro_liquidity tests ok\n";
      return EXIT_SUCCESS;
    }
    if (argc < 3) throw std::runtime_error("usage: macro_liquidity_factor <repo_root> <data_dir>");
    const fs::path root = argv[1], data = argv[2];
    Panel p = build_panel(root, data / "raw");
    std::vector<std::string> names, first_date;
    write_panels(p, data, names, first_date);
    write_dictionary(data, first_date);
    std::cout << p.check << '\n'
              << "wrote panels for " << p.cal.n() << " sessions, " << names.size() << " columns\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
