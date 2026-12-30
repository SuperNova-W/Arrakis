#include "data.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>

#include "common.hpp"

namespace round2 {
namespace {

using factor::csv;
using factor::require;
using Points = std::map<Day, double>;

const Day kSplice = factor_events::make_day(2016, 12, 30);  // proxies end here; ETF closes follow
constexpr double kNoteToTlt = 0.45;                         // 10-year note return per unit of TLT return

// Fama-French 49-industry names mapped to sectors (long_history/industry_sector.tsv).
const std::map<std::string, std::vector<std::string>>& sector_members() {
  static const std::map<std::string, std::vector<std::string>> members{
      {"XLB", {"Agric", "Chems", "Rubbr", "Txtls", "BldMt", "Steel", "Gold", "Mines", "Paper", "Boxes"}},
      {"XLC", {"Telcm"}},
      {"XLE", {"Coal", "Oil"}},
      {"XLF", {"Banks", "Insur", "Fin"}},
      {"XLI", {"Cnstr", "FabPr", "Mach", "ElcEq", "Aero", "Ships", "Guns", "PerSv", "BusSv", "Trans", "Other"}},
      {"XLK", {"Hardw", "Softw", "Chips", "LabEq"}},
      {"XLP", {"Food", "Soda", "Beer", "Smoke", "Hshld"}},
      {"XLRE", {"RlEst"}},
      {"XLU", {"Util"}},
      {"XLV", {"Hlth", "MedEq", "Drugs"}},
      {"XLY", {"Toys", "Fun", "Books", "Clths", "Autos", "Whlsl", "Rtail", "Meals"}}};
  return members;
}

std::string trimmed(std::string text) {
  std::erase_if(text, [](char c) { return c == ' ' || c == '\r' || c == '"'; });
  return text;
}

Day compact_date(const std::string& text) {
  return factor_events::make_day(std::stoi(text.substr(0, 4)), static_cast<unsigned>(std::stoi(text.substr(4, 2))),
                                 static_cast<unsigned>(std::stoi(text.substr(6, 2))));
}

// First table of a French daily file: name -> date -> percent. Stops at the first line after the table.
std::map<std::string, Points> read_french(const fs::path& path, Day last) {
  std::ifstream in(path);
  require(bool(in), "cannot open " + path.string());
  std::map<std::string, Points> out;
  std::vector<std::string> header;
  bool started = false;
  for (std::string line; std::getline(in, line);) {
    std::vector<std::string> cells = csv(line);
    for (auto& cell : cells) cell = trimmed(cell);
    const bool data = cells.size() > 1 && cells[0].size() == 8 &&
                      std::all_of(cells[0].begin(), cells[0].end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!data) {
      if (started) break;
      if (cells.size() > 1 && cells[0].empty()) header = cells;
      continue;
    }
    started = true;
    require(cells.size() == header.size(), "bad French row in " + path.string());
    const Day day = compact_date(cells[0]);
    if (day > last) break;
    for (std::size_t j = 1; j < cells.size(); ++j) {
      const double value = std::stod(cells[j]);
      if (value > -99.0) out[header[j]][day] = value;
    }
  }
  require(started, "no data in " + path.string());
  return out;
}

Points read_fred(const fs::path& path, Day last) {
  std::ifstream in(path);
  require(bool(in), "cannot open " + path.string());
  Points out;
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    const auto cells = csv(line);
    require(cells.size() == 2, "bad FRED row in " + path.string());
    const std::string value = trimmed(cells[1]);
    if (value.empty() || value == ".") continue;
    const Day day = factor_events::parse_iso(trimmed(cells[0]));
    if (day <= last) out[day] = std::stod(value);
  }
  return out;
}

Points read_closes(const fs::path& path, Day last) {
  std::ifstream in(path);
  require(bool(in), "cannot open " + path.string());
  Points out;
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    const auto cells = csv(line);
    require(cells.size() == 7, "bad history row in " + path.string());
    const Day day = factor_events::parse_iso(factor::date_of(std::stoll(cells[1])));
    if (day > last) continue;
    const double close = std::stod(cells[5]);
    require(close > 0 && !out.contains(day), "bad close in " + path.string());
    out[day] = close;
  }
  return out;
}

// True when the source has a quote for session k and the one before it.
std::vector<bool> quoted_pairs(const std::vector<Day>& dates, const Points& level) {
  std::vector<bool> out(dates.size(), false);
  for (std::size_t k = 1; k < dates.size(); ++k) out[k] = level.contains(dates[k]) && level.contains(dates[k - 1]);
  return out;
}

// Returns between consecutive sessions. A missing level on either side gives NaN; levels must be positive.
Series level_returns(const std::vector<Day>& dates, const Points& level) {
  Series out(dates.size(), kNaN);
  for (std::size_t k = 1; k < dates.size(); ++k) {
    const auto a = level.find(dates[k - 1]);
    const auto b = level.find(dates[k]);
    if (a != level.end() && b != level.end() && a->second > 0 && b->second > 0) out[k] = b->second / a->second - 1;
  }
  return out;
}

// Most recent value on or before session k - lag.
Series carried(const std::vector<Day>& dates, const Points& values, std::size_t lag) {
  Series out(dates.size(), kNaN);
  for (std::size_t k = lag; k < dates.size(); ++k) {
    auto it = values.upper_bound(dates[k - lag]);
    if (it == values.begin()) continue;
    --it;
    if ((dates[k - lag] - it->first).count() <= 10) out[k] = it->second;
  }
  return out;
}

// Returns of a daily level whose missing quotes carry the last one forward (zero change).
Series carried_returns(const std::vector<Day>& dates, const Points& level) {
  const Series v = carried(dates, level, 0);
  Series out(dates.size(), kNaN);
  for (std::size_t k = 1; k < dates.size(); ++k) {
    if (v[k] > 0 && v[k - 1] > 0) out[k] = v[k] / v[k - 1] - 1;
  }
  return out;
}

Series bond_returns(const std::vector<Day>& dates, const Points& yields, int years) {
  const Series y = carried(dates, yields, 0);
  Series out(dates.size(), kNaN);
  for (std::size_t k = 1; k < dates.size(); ++k) {
    if (std::isfinite(y[k]) && std::isfinite(y[k - 1])) out[k] = par_bond_return(y[k - 1], y[k], years);
  }
  return out;
}

}  // namespace

double par_bond_return(double yield_before, double yield_after, int years) {
  const double coupon = yield_before / 200;
  const double rate = yield_after / 200;
  double price = 0;
  double discount = 1;
  for (int i = 0; i < 2 * years; ++i) {
    discount /= 1 + rate;
    price += coupon * discount;
  }
  return price + discount - 1 + yield_before / 100 / 252;
}

Market load_market(const fs::path& raw, const fs::path& history, Day last) {
  const auto industries = read_french(raw / "49_Industry_Portfolios_Daily.csv", last);
  const auto factors = read_french(raw / "F-F_Research_Data_Factors_daily.csv", last);
  std::array<Points, kAssets> closes;
  for (std::size_t a = 0; a < kAssets; ++a) closes[a] = read_closes(history / (std::string(kSymbols[a]) + ".csv"), last);

  Market m;
  std::set<Day> days;
  const Day first = factor_events::make_day(1989, 1, 1);
  for (const auto& [day, value] : factors.at("Mkt-RF")) {
    if (day >= first && day <= kSplice) days.insert(day);
  }
  for (const auto& [day, value] : closes[kSpy]) {
    if (day > kSplice) days.insert(day);
  }
  m.dates.assign(days.begin(), days.end());
  const std::size_t n = m.dates.size();

  // Proxy returns.
  std::array<Series, kAssets> proxy;
  proxy.fill(Series(n, kNaN));
  for (std::size_t k = 0; k < n; ++k) {
    const Day day = m.dates[k];
    for (std::size_t a = 0; a < kSpy; ++a) {
      double sum = 0;
      std::size_t count = 0;
      for (const auto& name : sector_members().at(kSymbols[a])) {
        const auto& series = industries.at(name);
        if (const auto it = series.find(day); it != series.end()) {
          sum += it->second / 100;
          ++count;
        }
      }
      if (count > 0) proxy[a][k] = sum / static_cast<double>(count);
    }
    const auto mkt = factors.at("Mkt-RF").find(day);
    if (mkt == factors.at("Mkt-RF").end()) continue;
    const double market = (mkt->second + factors.at("RF").at(day)) / 100;
    proxy[kSpy][k] = market;
    proxy[kIwm][k] = market + 0.8 * factors.at("SMB").at(day) / 100;
  }
  proxy[kQqq] = level_returns(m.dates, read_fred(raw / "NASDAQ100.csv", last));
  const Points oil = read_fred(raw / "DCOILWTICO.csv", last), y20 = read_fred(raw / "DGS20.csv", last);
  proxy[kUso] = carried_returns(m.dates, oil);
  proxy[kTlt] = bond_returns(m.dates, y20, 20);
  const std::vector<bool> oil_quoted = quoted_pairs(m.dates, oil), y20_quoted = quoted_pairs(m.dates, y20);

  for (std::size_t a = 0; a < kAssets; ++a) {
    const Series own = level_returns(m.dates, closes[a]);
    const bool has_proxy = a != kHyg && a != kGld;
    m.ret[a].assign(n, kNaN);
    m.close[a].assign(n, kNaN);
    m.is_etf[a].assign(n, false);
    m.quoted[a].assign(n, false);
    for (std::size_t k = 0; k < n; ++k) {
      const bool use_own = std::isfinite(own[k]) && (!has_proxy || m.dates[k] > kSplice);
      m.ret[a][k] = use_own ? own[k] : proxy[a][k];
      // XLC has no fund before June 2018, so its proxy runs until then. No other proxy passes the splice.
      if (!use_own && m.dates[k] > kSplice && a != 1) m.ret[a][k] = kNaN;
      m.is_etf[a][k] = use_own;
      if (const auto it = closes[a].find(m.dates[k]); it != closes[a].end()) m.close[a][k] = it->second;
      const bool proxy_quoted = a == kUso ? oil_quoted[k] : a == kTlt ? y20_quoted[k] : true;
      m.quoted[a][k] = std::isfinite(m.ret[a][k]) && (use_own || proxy_quoted);
    }
  }

  const Points y10 = read_fred(raw / "DGS10.csv", last);
  m.bond10 = bond_returns(m.dates, y10, 10);
  for (std::size_t k = 0; k < n; ++k) {
    if (m.dates[k] > kSplice) m.bond10[k] = kNoteToTlt * m.ret[kTlt][k];
  }
  m.vix = carried(m.dates, read_fred(raw / "VIXCLS.csv", last), 0);
  m.y10 = carried(m.dates, y10, 1);
  m.y2 = carried(m.dates, read_fred(raw / "DGS2.csv", last), 1);
  m.baa = carried(m.dates, read_fred(raw / "BAA10Y.csv", last), 1);

  // The issuer publishes ex-dates ahead of time, so dates after `last` may be read; no prices are involved.
  std::ifstream in(raw / "spdr_exdates.csv");
  require(bool(in), "missing spdr_exdates.csv");
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    const auto cells = csv(line);
    m.dividends[cells.at(0)][factor_events::parse_iso(cells.at(1))] += std::stod(cells.at(2));
  }
  return m;
}

Market truncate(const Market& market, Day last) {
  Market out = market;
  const auto end = std::upper_bound(out.dates.begin(), out.dates.end(), last);
  const auto n = static_cast<std::size_t>(end - out.dates.begin());
  out.dates.resize(n);
  for (auto& series : out.ret) series.resize(n);
  for (auto& series : out.close) series.resize(n);
  for (auto& flags : out.is_etf) flags.resize(n);
  for (auto& flags : out.quoted) flags.resize(n);
  for (Series* series : {&out.bond10, &out.vix, &out.y10, &out.y2, &out.baa}) series->resize(n);
  return out;
}

}  // namespace round2
