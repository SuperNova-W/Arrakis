// factor_round2 stage1|stage2 ... : see README.md.
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>

#include "common.hpp"
#include "evaluate.hpp"

namespace {

using namespace round2;
const Day kDevelopmentEnd = factor_events::make_day(2022, 12, 30);

std::set<std::string> split(const std::string& text) {
  std::set<std::string> out;
  std::stringstream in(text);
  for (std::string part; std::getline(in, part, ',');) {
    if (!part.empty()) out.insert(part);
  }
  return out;
}

void write_predictions(const fs::path& path, const Dataset& data, const std::vector<YearResult>& years) {
  std::ofstream out(path);
  factor::require(bool(out), "cannot write " + path.string());
  out << "date,symbol,up,next_ex,next_return,base,model,score\n" << std::setprecision(10);
  for (const auto& year : years) {
    for (const auto& f : year.forecasts) {
      const Row& row = data.rows[f.row];
      out << factor_events::iso(row.date) << ',' << kSymbols[row.asset] << ',' << row.up << ',' << row.next_ex << ','
          << row.next_return << ',' << f.base << ',' << f.model << ',' << f.score << '\n';
    }
  }
}

void print(std::ostream& out, const std::string& name, const Evaluation& e, double adjusted) {
  out << name << '\t' << e.rows << '\t' << e.months << '\t' << e.base_loss << '\t' << e.model_loss << '\t'
      << e.gain.estimate << '\t' << e.gain.low << '\t' << e.gain.high << '\t' << e.gain.p_one_sided << '\t' << adjusted
      << '\t' << e.within_auc << '\t' << e.score_correlation << '\t' << e.base_hits << '\t' << e.model_hits << '\n';
}
constexpr const char* kHeader =
    "name\trows\tmonths\tbase_log_loss\tmodel_log_loss\tgain\tgain_low\tgain_high\tp_one_sided\tp_holm\twithin_auc\t"
    "score_correlation\tbase_hit_rate\tmodel_hit_rate\n";

int run(int argc, char** argv) {
  factor::require(argc >= 3, "usage: factor_round2 stage1 OUT | stage2 OUT GROUPS | dividends OUT | dump OUT");
  const std::string command = argv[1];
  const fs::path out = argv[2];
  fs::create_directories(out);
  const Market market = load_market("backend/data/factors/round2/raw", "backend/data/history", kDevelopmentEnd);
  const Dataset data = build_dataset(market);
  for (const Row& row : data.rows) factor::require(row.next <= kDevelopmentEnd, "label after the development period");
  std::cerr << data.rows.size() << " rows, " << factor_events::iso(data.rows.front().date) << " to "
            << factor_events::iso(data.rows.back().date) << '\n';

  if (command == "dump") {
    std::ofstream file(out / "features.csv");
    file << "date,symbol,next_return,next_ex";
    for (const auto& f : data.features) file << ',' << f.name;
    file << '\n' << std::setprecision(10);
    for (const Row& row : data.rows) {
      file << factor_events::iso(row.date) << ',' << kSymbols[row.asset] << ',' << row.next_return << ',' << row.next_ex;
      for (const double v : row.x) {
        file << ',';
        if (std::isfinite(v)) file << v;
      }
      file << '\n';
    }
    return 0;
  }

  if (command == "dividends") {
    std::vector<YearResult> years;
    for (int year = 2018; year <= 2022; ++year) years.push_back(dividend_correction(data, year));
    write_predictions(out / "dividends.csv", data, years);
    std::ofstream file(out / "results.tsv");
    const auto report = [&](const std::string& name, const Keep& keep) {
      const Evaluation e = evaluate(data, years, keep);
      print(file, name, e, e.gain.p_one_sided);
      print(std::cout, name, e, e.gain.p_one_sided);
    };
    file << kHeader;
    std::cout << kHeader;
    report("all_rows", [](const Row&) { return true; });
    report("ex_dates", [](const Row& r) { return r.dividend_load > 0; });
    report("ex_dates_HYG", [](const Row& r) { return r.dividend_load > 0 && r.asset == kHyg; });
    report("ex_dates_TLT", [](const Row& r) { return r.dividend_load > 0 && r.asset == kTlt; });
    report("ex_dates_SPDR", [](const Row& r) { return r.dividend_load > 0 && r.asset <= kSpy; });
    return 0;
  }

  const bool first_stage = command == "stage1";
  factor::require(first_stage || (command == "stage2" && argc == 4), "bad command");
  std::vector<std::pair<std::string, std::set<std::string>>> tests;
  const std::set<std::string> all{"rebalance", "calendar", "rates_credit", "volatility", "own_price", "oil", "lead_lag"};
  if (first_stage) {
    for (const auto& group : all) tests.push_back({group, {group}});
    tests.push_back({"all", all});
  } else {
    tests.push_back({"candidate", split(argv[3])});
  }
  const int from = first_stage ? 2004 : 2018, to = first_stage ? 2016 : 2022;

  std::vector<Evaluation> results;
  std::ofstream yearly(out / "yearly.tsv");
  yearly << "name\tyear\ttrees\tgain\twithin_auc\n";
  for (const auto& [name, groups] : tests) {
    const auto columns = columns_for(data, groups);
    std::vector<YearResult> years;
    for (int year = from; year <= to; ++year) {
      years.push_back(forecast_year(data, columns, year, {}));
      const Evaluation one = evaluate(data, {years.back()}, [](const Row&) { return true; });
      yearly << name << '\t' << year << '\t' << years.back().rounds << '\t' << one.gain.estimate << '\t' << one.within_auc
             << '\n' << std::flush;
    }
    write_predictions(out / (name + ".csv"), data, years);
    results.push_back(evaluate(data, years, [](const Row&) { return true; }));
    if (!first_stage) {
      results.push_back(evaluate(data, years, [](const Row& r) { return !r.next_ex; }));
      results.push_back(evaluate(data, years, [](const Row& r) { return r.next_ex; }));
    }
  }
  std::vector<double> p, adjusted;
  for (const auto& e : results) p.push_back(e.gain.p_one_sided);
  adjusted = first_stage ? factor::holm_adjust(p) : p;
  std::ofstream file(out / "results.tsv");
  file << kHeader;
  std::cout << kHeader;
  const std::vector<std::string> parts{"all_rows", "without_ex_dates", "only_ex_dates"};
  for (std::size_t i = 0; i < results.size(); ++i) {
    const std::string name = first_stage ? tests[i].first : parts[i];
    print(file, name, results[i], adjusted[i]);
    print(std::cout, name, results[i], adjusted[i]);
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& error) {
    std::cerr << "factor_round2: " << error.what() << '\n';
    return 1;
  }
}
