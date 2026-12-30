// Long-history predictor study. Reads raw files under DATA_DIR/raw and ETF closes under REPO/backend/data/history.
// Writes DATA_DIR/results.tsv, model_input.tsv (industries, market, NASDAQ) and transfer_input.tsv (sectors, ETFs).
// Usage: long_history_study REPO_ROOT DATA_DIR
#include "history.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using lh::Entity;
using lh::Features;
using lh::Vec;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::array<const char*, lh::kFeatureCount> kNames{
    "short_term_reversal", "one_month_momentum", "twelve_minus_one_momentum", "time_series_20d_trend",
    "turn_of_month", "pre_holiday", "monday_effect", "friday_effect", "trailing_20d_volatility", "vix_level",
    "vix_5d_change", "yield_curve_10y_3m", "yield_curve_5d_change", "cross_industry_lead_lag_1d",
    "industry_20d_momentum", "industry_return_dispersion", "industry_breadth", "market_12m_momentum",
    "market_1m_reversal", "volatility_state_high"};
constexpr std::array<const char*, 11> kSectorEtfs{"XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};
constexpr std::array<const char*, 7> kContextEtfs{"SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
constexpr std::size_t kStudyEntities = 3 + lh::kIndustryCount;  // market, two NASDAQ indexes, 49 industries

struct Era {
  const char* name;
  int from;
  int to;
};
constexpr std::array<Era, 5> kEras{{{"all", 19630701, 20221230},
                                    {"1963-1989", 19630701, 19891231},
                                    {"1990-2004", 19900101, 20041231},
                                    {"2005-2018", 20050101, 20181231},
                                    {"2019-2022", 20190101, 20221230}}};

std::string fmt(double v) {
  if (!std::isfinite(v)) return "";
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.9g", v);
  return buf;
}

std::map<int, double> read_fred(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::map<int, double> out;
  std::string line;
  std::getline(in, line);  // header
  while (std::getline(in, line)) {
    const auto f = lh::split_fields(line);
    if (f.size() < 2) continue;
    const int d = lh::parse_date(f[0]);
    double v = 0.0;
    if (d >= 0 && d <= lh::kCutoff && lh::parse_number(f[1], v)) out[d] = v;  // "." (missing) is skipped
  }
  return out;
}

Vec align(const std::map<int, double>& series, const std::vector<int>& calendar) {
  Vec out(calendar.size(), kNaN);
  for (std::size_t k = 0; k < calendar.size(); ++k) {
    const auto it = series.find(calendar[k]);
    if (it != series.end()) out[k] = it->second;
  }
  return out;
}

Vec log_returns_from_levels(const Vec& level) {
  Vec out(level.size(), kNaN);
  for (std::size_t k = 1; k < level.size(); ++k) {
    if (level[k] > 0.0 && level[k - 1] > 0.0) out[k] = std::log(level[k]) - std::log(level[k - 1]);
  }
  return out;
}

struct FrenchMarket {
  std::vector<int> dates;   // every session in the daily section up to the cutoff
  Vec market;               // aligned to dates: log(1 + (Mkt-RF + RF) / 100); NaN if missing
};

FrenchMarket read_french_market(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  FrenchMarket out;
  std::string line;
  bool started = false;
  while (std::getline(in, line)) {
    const auto f = lh::split_fields(line);
    if (!started) {
      if (f.size() >= 5 && f[1] == "Mkt-RF") started = true;
      continue;
    }
    if (f.empty()) continue;
    const int d = lh::parse_date(f[0]);
    if (d < 0) {
      if (!out.dates.empty()) break;  // the daily section ends at the first non-date line
      continue;
    }
    if (f.size() < 5) throw std::runtime_error("short French market row at " + f[0]);
    double mkt = 0.0;
    double rf = 0.0;
    const bool ok = lh::parse_french_percent(f[1], mkt) && lh::parse_french_percent(f[4], rf);
    if (d > lh::kCutoff) continue;
    out.dates.push_back(d);
    out.market.push_back(ok ? std::log1p((mkt + rf) / 100.0) : kNaN);
  }
  return out;
}

struct FrenchIndustries {
  std::vector<std::string> names;
  std::map<int, std::vector<double>> percent;  // value-weighted daily returns, NaN where missing
};

FrenchIndustries read_french_industries(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  FrenchIndustries out;
  std::string line;
  bool in_value_weighted = false;
  while (std::getline(in, line)) {
    if (!in_value_weighted) {
      if (line.find("Average Value Weighted Returns") != std::string::npos) in_value_weighted = true;
      continue;
    }
    const auto f = lh::split_fields(line);
    if (out.names.empty()) {
      if (f.size() == lh::kIndustryCount + 1 && f[0].empty()) {
        out.names.assign(f.begin() + 1, f.end());
      }
      continue;
    }
    if (f.empty() || f[0].empty()) continue;
    const int d = lh::parse_date(f[0]);
    if (d < 0) {
      if (!out.percent.empty()) break;  // the equal-weighted section starts here and must not be read
      continue;
    }
    if (f.size() != lh::kIndustryCount + 1) throw std::runtime_error("bad industry row at " + f[0]);
    if (d > lh::kCutoff) continue;
    std::vector<double> values(lh::kIndustryCount, kNaN);
    for (std::size_t i = 0; i < lh::kIndustryCount; ++i) {
      double pct = 0.0;
      if (lh::parse_french_percent(f[i + 1], pct)) values[i] = pct;
    }
    out.percent[d] = values;
  }
  if (out.names.size() != lh::kIndustryCount) throw std::runtime_error("industry header not found");
  return out;
}

// ETF daily closes keyed by the UTC date of the bar (regular-session bars fall on the same date in New York).
std::map<int, double> read_etf_closes(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::map<int, double> out;
  std::string line;
  std::getline(in, line);  // header
  while (std::getline(in, line)) {
    const auto f = lh::split_fields(line);
    if (f.size() < 6) continue;
    double sec = 0.0;
    double close = 0.0;
    if (!lh::parse_number(f[1], sec) || !lh::parse_number(f[5], close) || close <= 0.0) continue;
    const auto days = std::chrono::sys_days{std::chrono::days{static_cast<int>(sec / 86400.0)}};
    const std::chrono::year_month_day ymd{days};
    const int d = static_cast<int>(ymd.year()) * 10000 + static_cast<int>(static_cast<unsigned>(ymd.month())) * 100 +
                  static_cast<int>(static_cast<unsigned>(ymd.day()));
    if (d <= lh::kCutoff) out[d] = close;
  }
  return out;
}

std::map<std::string, std::vector<std::size_t>> read_sector_map(const std::string& path,
                                                               const std::vector<std::string>& names) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::map<std::string, std::vector<std::size_t>> out;
  std::string line;
  std::getline(in, line);  // header
  while (std::getline(in, line)) {
    const auto tab = line.find('\t');
    if (tab == std::string::npos) continue;
    const std::string industry = line.substr(0, tab);
    const std::string sector = line.substr(tab + 1);
    const auto it = std::find(names.begin(), names.end(), industry);
    if (it == names.end()) throw std::runtime_error("sector map names unknown industry " + industry);
    out[sector].push_back(static_cast<std::size_t>(std::distance(names.begin(), it)));
  }
  return out;
}

void check_universe(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  for (const char* sym : kSectorEtfs) {
    if (text.find(std::string("\"symbol\":\"") + sym + "\"") == std::string::npos) throw std::runtime_error(std::string("universe lacks ") + sym);
  }
  for (const char* sym : kContextEtfs) {
    if (text.find(std::string("\"symbol\":\"") + sym + "\"") == std::string::npos) throw std::runtime_error(std::string("universe lacks ") + sym);
  }
}

struct Hypothesis {
  std::string name;
  char sign;
  long horizon;
};

std::vector<Hypothesis> read_hypotheses(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::vector<Hypothesis> out;
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    std::vector<std::string> f;
    std::string cur;
    for (char c : line) {
      if (c == '\t') {
        f.push_back(cur);
        cur.clear();
      } else {
        cur.push_back(c);
      }
    }
    f.push_back(cur);
    if (f.size() < 4) continue;
    out.push_back({f[1], f[2][0], std::stol(f[3])});
  }
  if (out.size() != lh::kFeatureCount) throw std::runtime_error("hypotheses.tsv must list 20 predictors");
  for (std::size_t j = 0; j < out.size(); ++j) {
    if (out[j].name != kNames[j]) throw std::runtime_error("predictor order mismatch at " + out[j].name);
  }
  return out;
}

// Row-level export for model and transfer inputs. Labels are delay-0 forward log returns.
void write_inputs(std::ofstream& out, const std::string& group, const std::string& name, const std::vector<int>& calendar,
                  const std::vector<Features>& features, const std::array<Vec, 3>& labels) {
  for (std::size_t k = 0; k < calendar.size(); ++k) {
    if (calendar[k] < lh::kSampleStart) continue;
    out << name << '\t' << group << '\t' << calendar[k];
    for (std::size_t h = 0; h < 3; ++h) {
      const std::size_t end = k + static_cast<std::size_t>(lh::kHorizons[h]);
      const bool has_end = end < calendar.size() && std::isfinite(labels[h][k]);
      out << '\t' << (has_end ? std::to_string(calendar[end]) : std::string{}) << '\t' << fmt(labels[h][k]);
    }
    for (double x : features[k]) out << '\t' << fmt(x);
    out << '\n';
  }
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 3) throw std::runtime_error("usage: long_history_study REPO_ROOT DATA_DIR");
    const std::string repo = argv[1];
    const std::string data = argv[2];
    const std::string raw = data + "/raw";
    const std::string source = repo + "/experiments/factor-research/long_history";

    check_universe(repo + "/backend/config/etf_universe.json");
    const auto hypotheses = read_hypotheses(source + "/hypotheses.tsv");

    // Calendar: every French market session up to the cutoff. All other series are aligned to it.
    const FrenchMarket fm = read_french_market(raw + "/F-F_Research_Data_Factors_daily.csv");
    const std::vector<int>& calendar = fm.dates;
    const FrenchIndustries fi = read_french_industries(raw + "/49_Industry_Portfolios_Daily.csv");

    // Yields are used as the previous session's observation, inside the predictors (x11, x12).
    lh::Inputs in;
    in.calendar = calendar;
    in.market = fm.market;
    in.vix = align(read_fred(raw + "/VIXCLS.csv"), calendar);
    in.y10 = align(read_fred(raw + "/DGS10.csv"), calendar);
    in.y3 = align(read_fred(raw + "/DGS3MO.csv"), calendar);
    in.industry_names.assign(fi.names.begin(), fi.names.end());
    in.industry.assign(lh::kIndustryCount, Vec(calendar.size(), kNaN));
    for (std::size_t k = 0; k < calendar.size(); ++k) {
      const auto it = fi.percent.find(calendar[k]);
      if (it == fi.percent.end()) continue;
      for (std::size_t i = 0; i < lh::kIndustryCount; ++i) {
        if (std::isfinite(it->second[i])) in.industry[i][k] = std::log1p(it->second[i] / 100.0);
      }
    }
    const lh::Derived derived = lh::derive(in);

    // Entities: 0 = market, 1-2 = NASDAQ indexes, 3-51 = industries, then sectors and ETFs (transfer only).
    std::vector<Entity> entities;
    entities.push_back({"MKT", "market", in.market, {}});
    entities.push_back({"NASDAQCOM", "nasdaq", log_returns_from_levels(align(read_fred(raw + "/NASDAQCOM.csv"), calendar)), {}});
    entities.push_back({"NASDAQ100", "nasdaq", log_returns_from_levels(align(read_fred(raw + "/NASDAQ100.csv"), calendar)), {}});
    for (std::size_t i = 0; i < lh::kIndustryCount; ++i) entities.push_back({in.industry_names[i], "industries", in.industry[i], {i}});
    const auto sectors = read_sector_map(source + "/industry_sector.tsv", in.industry_names);
    for (const char* sym : kSectorEtfs) {
      const auto it = sectors.find(sym);
      if (it == sectors.end()) throw std::runtime_error(std::string("no industries mapped to ") + sym);
      Vec r(calendar.size(), kNaN);
      for (std::size_t k = 0; k < calendar.size(); ++k) {
        double sum = 0.0;
        std::size_t count = 0;
        for (std::size_t m : it->second) {
          if (std::isfinite(in.industry[m][k])) {
            sum += in.industry[m][k];
            ++count;
          }
        }
        if (count > 0) r[k] = sum / static_cast<double>(count);  // partial sectors use available members
      }
      entities.push_back({std::string("SECTOR_") + sym, "sector", r, it->second});
    }
    for (const char* sym : kSectorEtfs) {
      const auto closes = read_etf_closes(repo + "/backend/data/history/" + sym + ".csv");
      Vec level(calendar.size(), kNaN);
      for (std::size_t k = 0; k < calendar.size(); ++k) {
        const auto it = closes.find(calendar[k]);
        if (it != closes.end()) level[k] = std::log(it->second);
      }
      const auto& members = sectors.at(sym);
      entities.push_back({std::string("ETF_") + sym, "etf", log_returns_from_levels(level), members});
    }
    for (const char* sym : kContextEtfs) {
      const auto closes = read_etf_closes(repo + "/backend/data/history/" + sym + ".csv");
      Vec level(calendar.size(), kNaN);
      for (std::size_t k = 0; k < calendar.size(); ++k) {
        const auto it = closes.find(calendar[k]);
        if (it != closes.end()) level[k] = std::log(it->second);
      }
      entities.push_back({std::string("ETF_") + sym, "etf", log_returns_from_levels(level), {}});
    }

    // Features for every entity; raw features and labels kept for the study entities only.
    std::vector<std::vector<Features>> study_features(kStudyEntities);
    std::vector<std::array<Vec, 6>> labels(kStudyEntities);  // (h, delay) pairs, index = 2*hi + delay
    std::ofstream model(data + "/model_input.tsv");
    model << "series\tgroup\tdate";
    for (int h : lh::kHorizons) model << "\tend" << h << "\ty" << h;
    for (std::size_t j = 0; j < lh::kFeatureCount; ++j) model << "\tx" << j;
    model << '\n';
    std::ofstream transfer(data + "/transfer_input.tsv");
    transfer << "series\tgroup\tdate";
    for (int h : lh::kHorizons) transfer << "\tend" << h << "\ty" << h;
    for (std::size_t j = 0; j < lh::kFeatureCount; ++j) transfer << "\tx" << j;
    transfer << '\n';

    for (std::size_t e = 0; e < entities.size(); ++e) {
      const auto features = lh::build_features(in, derived, entities[e]);
      std::array<Vec, 3> delay0{};
      for (std::size_t hi = 0; hi < lh::kHorizons.size(); ++hi) {
        delay0[hi] = lh::forward_return(entities[e].ret, lh::kHorizons[hi], 0);
      }
      if (e < kStudyEntities) {
        study_features[e] = features;
        for (std::size_t hi = 0; hi < lh::kHorizons.size(); ++hi) {
          for (long delay = 0; delay <= 1; ++delay) {
            labels[e][2 * hi + static_cast<std::size_t>(delay)] = lh::forward_return(entities[e].ret, lh::kHorizons[hi], delay);
          }
        }
        write_inputs(model, entities[e].group, entities[e].name, calendar, features, delay0);
      } else {
        write_inputs(transfer, entities[e].group, entities[e].name, calendar, features, delay0);
      }
    }
    model.close();
    transfer.close();

    // Study: pooled groups, every predictor, horizon, delay and era. Standardise by trailing statistics only.
    struct Row {
      std::string predictor, group, unit;
      long horizon, delay;
      std::string era;
      lh::Fit fit;
      char sign;
      bool prespecified;
      double q{kNaN};
    };
    std::vector<Row> rows;
    const std::array<std::pair<std::string, std::vector<std::size_t>>, 3> groups{
        {{"market", {0}}, {"nasdaq", {1, 2}}, {"industries", {}}}};
    std::vector<std::size_t> industry_ids;
    for (std::size_t i = 0; i < lh::kIndustryCount; ++i) industry_ids.push_back(3 + i);

    for (std::size_t j = 0; j < lh::kFeatureCount; ++j) {
      std::vector<Vec> analysis(kStudyEntities);
      for (std::size_t e = 0; e < kStudyEntities; ++e) {
        Vec col(calendar.size(), kNaN);
        for (std::size_t k = 0; k < calendar.size(); ++k) col[k] = study_features[e][k][j];
        analysis[e] = lh::is_flag(j) ? col : lh::trailing_standardize(col, 252);
      }
      for (const auto& [gname, ids0] : groups) {
        std::vector<std::size_t> ids = ids0.empty() ? industry_ids : ids0;
        for (std::size_t hi = 0; hi < lh::kHorizons.size(); ++hi) {
          for (long delay = 0; delay <= 1; ++delay) {
            const long h = lh::kHorizons[hi];
            std::vector<const Vec*> xs;
            std::vector<const Vec*> ys;
            for (std::size_t e : ids) {
              xs.push_back(&analysis[e]);
              ys.push_back(&labels[e][2 * hi + static_cast<std::size_t>(delay)]);
            }
            for (const Era& era : kEras) {
              const auto lo = static_cast<std::size_t>(std::lower_bound(calendar.begin(), calendar.end(), era.from) - calendar.begin());
              const auto hi_idx = static_cast<std::size_t>(std::upper_bound(calendar.begin(), calendar.end(), era.to) - calendar.begin());
              const lh::Fit fit = lh::pooled_fit(xs, ys, lo, hi_idx, h);
              const char sign = hypotheses[j].sign;
              rows.push_back({kNames[j], gname, lh::is_flag(j) ? "bp_on_minus_off" : "bp_per_trailing_sd",
                              h, delay, era.name, fit, sign, hypotheses[j].horizon == h, kNaN});
            }
          }
        }
      }
    }

    std::vector<double> p_full;
    std::vector<std::size_t> full_index;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].era == "all") {
        p_full.push_back(rows[i].fit.p);
        full_index.push_back(i);
      }
    }
    const auto q = lh::benjamini_hochberg(p_full);
    for (std::size_t i = 0; i < full_index.size(); ++i) rows[full_index[i]].q = q[i];

    std::ofstream out(data + "/results.tsv");
    out << "predictor\tseries_group\thorizon\tdelay\tera\tn_dates\tn_obs\teffect_bp\teffect_unit\tt_nw\tp\tq_bh_full_sample\t"
           "expected_sign\tsign_matches\tprespecified_horizon\n";
    for (const Row& r : rows) {
      const double effect = r.fit.slope * 10000.0;
      std::string match = "NA";
      if (std::isfinite(effect) && effect != 0.0) {
        match = ((effect > 0.0) == (r.sign == '+')) ? "yes" : "no";
      }
      out << r.predictor << '\t' << r.group << '\t' << r.horizon << '\t' << r.delay << '\t' << r.era << '\t' << r.fit.dates
          << '\t' << r.fit.obs << '\t' << fmt(effect) << '\t' << r.unit << '\t' << fmt(r.fit.t) << '\t' << fmt(r.fit.p) << '\t'
          << (r.era == "all" ? fmt(r.q) : std::string("NA")) << '\t' << r.sign << '\t' << match << '\t'
          << (r.prespecified ? "yes" : "no") << '\n';
    }
    std::cerr << "entities=" << entities.size() << " sessions=" << calendar.size() << " result_rows=" << rows.size()
              << " wrote " << data << "/results.tsv\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
