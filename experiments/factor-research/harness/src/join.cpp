#include "join.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

namespace factor {
namespace {

constexpr std::size_t kPlaceboBlock = 63;
constexpr double kEwmaDecay = 0.94;
constexpr std::size_t kHarWindows[] = {1, 5, 22};
constexpr std::string_view kVarianceColumn = "next_var";
constexpr std::string_view kVarianceResolve = "next_var_resolve";

double missing() { return std::numeric_limits<double>::quiet_NaN(); }

// Full-precision text, so derived values round-trip exactly through the cell strings.
std::string exact_text(double value) {
  std::ostringstream out;
  out.precision(17);
  out << value;
  return out.str();
}

// A CSV keyed by (session_date, symbol). Every row is checked against the cutoff.
struct Table {
  Fields header;
  FieldRows rows;
  std::map<std::string, std::size_t> column;
};

Table read_table(const fs::path& path, const std::string& what) {
  std::ifstream in(path);
  require(bool(in), "cannot open " + what + ": " + path.string());
  std::string line;
  require(bool(std::getline(in, line)), "empty " + what + ": " + path.string());
  Table table;
  table.header = csv(line);
  require(table.header.size() >= 3 && table.header[0] == "session_date" && table.header[1] == "symbol",
          "bad header in " + what + ": " + path.string());
  std::vector<std::size_t> resolve_columns;
  for (std::size_t i = 0; i < table.header.size(); ++i) {
    table.column[table.header[i]] = i;
    const std::string& name = table.header[i];
    if (name.size() > 8 && name.compare(name.size() - 8, 8, "_resolve") == 0) resolve_columns.push_back(i);
  }
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    Fields fields = csv(line);
    require(fields.size() == table.header.size(), "bad row in " + what + ": " + path.string());
    require_not_late(fields[0], what + " session");
    for (const std::size_t i : resolve_columns) {
      if (!fields[i].empty()) require_not_late(fields[i], what + " resolution");
    }
    Key key{fields[0], fields[1]};
    require(!table.rows.contains(key), "duplicate " + what + " key " + fields[0] + " " + fields[1]);
    table.rows.emplace(std::move(key), std::move(fields));
  }
  return table;
}

// Baseline features (all columns except the keys) with drop_prefixes applied.
struct Joined {
  std::vector<std::string> names;
  FieldRows cells;
  std::size_t base_count{};
};

bool dropped(const std::string& name, const std::vector<std::string>& prefixes) {
  return std::any_of(prefixes.begin(), prefixes.end(),
                     [&](const std::string& prefix) { return name.starts_with(prefix); });
}

Joined read_baseline(const Table& table, const std::vector<std::string>& drop_prefixes) {
  std::vector<std::size_t> columns;
  Joined joined;
  for (std::size_t i = 2; i < table.header.size(); ++i) {
    if (dropped(table.header[i], drop_prefixes)) continue;
    columns.push_back(i);
    joined.names.push_back(table.header[i]);
  }
  for (const auto& [key, fields] : table.rows) {
    Fields selected;
    selected.reserve(columns.size());
    for (const std::size_t i : columns) selected.push_back(fields[i]);
    joined.cells.emplace(key, std::move(selected));
  }
  return joined;
}

// Mean of the `window` most recent values ending at `last` (inclusive). NaN if history is short.
double trailing_mean(const std::map<std::string, double>& series,
                     std::map<std::string, double>::const_iterator last, std::size_t window) {
  double sum = 0;
  auto it = last;
  for (std::size_t i = 0; i < window; ++i) {
    sum += it->second;
    if (i + 1 == window) break;
    if (it == series.begin()) return missing();
    --it;
  }
  return sum / static_cast<double>(window);
}

// Adds log trailing variance means (HAR terms) to every row and returns the EWMA forecast for each row.
// The variance of bar t is the next_var label of the previous session, joined by resolution date.
std::map<Key, double> add_variance_terms(Joined& joined, const Table& labels) {
  const auto value_col = labels.column.find(std::string(kVarianceColumn));
  const auto resolve_col = labels.column.find(std::string(kVarianceResolve));
  require(value_col != labels.column.end() && resolve_col != labels.column.end(),
          "next_var target needs next_var and next_var_resolve columns");
  std::map<std::string, std::map<std::string, double>> bars;  // symbol -> bar date -> variance
  for (const auto& [key, fields] : labels.rows) {
    if (fields[value_col->second].empty()) continue;
    bars[key.second][fields[resolve_col->second]] = std::stod(fields[value_col->second]);
  }
  std::map<Key, double> ewma;
  for (const auto& [symbol, series] : bars) {
    double level = 0;
    bool first = true;
    for (const auto& [date, variance] : series) {
      level = first ? variance : kEwmaDecay * level + (1 - kEwmaDecay) * variance;
      first = false;
      ewma[{date, symbol}] = level;
    }
  }
  for (auto& [key, cells] : joined.cells) {
    const auto& series = bars[key.second];
    const auto last = series.find(key.first);
    for (const std::size_t window : kHarWindows) {
      double value = missing();
      if (last != series.end()) {
        const double mean_variance = trailing_mean(series, last, window);
        if (std::isfinite(mean_variance)) value = std::log(std::max(mean_variance, 1e-12));
      }
      cells.push_back(value == value ? exact_text(value) : std::string());
    }
  }
  joined.names.insert(joined.names.end(), {"har_log_rv1", "har_log_rv5", "har_log_rv22"});
  joined.base_count = joined.names.size();
  return ewma;
}

void add_family(Joined& joined, const FamilyInput& family, const std::vector<std::string>& drop_prefixes,
                std::optional<std::uint32_t> placebo_seed) {
  const std::vector<std::string> revised = revised_features(family.dictionary);
  if (!revised.empty()) {
    std::cerr << "family " << family.name << " dropped revised columns:";
    for (const auto& name : revised) std::cerr << ' ' << name;
    std::cerr << '\n';
  }
  Table table = read_table(family.panel, "family " + family.name);
  if (placebo_seed) table.rows = shift_family_rows(table.rows, *placebo_seed);

  std::vector<std::size_t> columns;
  std::vector<std::string> names;
  for (std::size_t i = 2; i < table.header.size(); ++i) {
    const std::string& name = table.header[i];
    if (dropped(name, drop_prefixes) || std::find(revised.begin(), revised.end(), name) != revised.end()) {
      continue;
    }
    columns.push_back(i);
    names.push_back(family.name + "__" + name);
  }

  std::vector<std::size_t> filled(columns.size(), 0);
  for (auto& [key, cells] : joined.cells) {
    const auto exact = table.rows.find(key);
    const auto market = table.rows.find({key.first, "*"});
    for (std::size_t j = 0; j < columns.size(); ++j) {
      std::string value;
      if (exact != table.rows.end()) value = exact->second[columns[j]];
      if (value.empty() && market != table.rows.end()) value = market->second[columns[j]];
      if (!value.empty()) ++filled[j];
      cells.push_back(std::move(value));
    }
  }
  for (std::size_t j = 0; j < columns.size(); ++j) {
    if (filled[j] == 0) throw std::runtime_error("family column entirely empty after join: " + names[j]);
  }
  joined.names.insert(joined.names.end(), names.begin(), names.end());
  std::cerr << "family " << family.name << ": " << columns.size() << " columns joined\n";
}

// Target labels by key. Rows with an empty target cell are skipped.
std::map<Key, std::pair<double, std::string>> target_labels(const Table& labels, const std::string& target) {
  const auto value_col = labels.column.find(target);
  const auto resolve_col = labels.column.find(target + "_resolve");
  require(value_col != labels.column.end() && resolve_col != labels.column.end(),
          "labels have no " + target + " column");
  std::map<Key, std::pair<double, std::string>> out;
  for (const auto& [key, fields] : labels.rows) {
    if (fields[value_col->second].empty()) continue;
    out[key] = {std::stod(fields[value_col->second]), fields[resolve_col->second]};
  }
  return out;
}

}  // namespace

std::vector<std::string> revised_features(const fs::path& dictionary) {
  std::ifstream in(dictionary);
  require(bool(in), "missing family dictionary: " + dictionary.string());
  std::string line;
  require(bool(std::getline(in, line)), "empty family dictionary: " + dictionary.string());
  const Fields header = tsv(line);
  const auto feature_col = std::find(header.begin(), header.end(), "feature");
  const auto status_col = std::find(header.begin(), header.end(), "vintage_status");
  require(feature_col != header.end() && status_col != header.end(),
          "family dictionary needs feature and vintage_status columns: " + dictionary.string());
  const auto feature_index = static_cast<std::size_t>(feature_col - header.begin());
  const auto status_index = static_cast<std::size_t>(status_col - header.begin());
  std::vector<std::string> revised;
  while (std::getline(in, line)) {
    const Fields fields = tsv(line);
    if (fields.size() != header.size()) continue;
    if (fields[status_index].starts_with("revised")) revised.push_back(fields[feature_index]);
  }
  return revised;
}

FieldRows shift_family_rows(const FieldRows& rows, std::uint32_t seed) {
  std::vector<std::string> dates;
  for (const auto& [key, fields] : rows) {
    if (dates.empty() || dates.back() != key.first) dates.push_back(key.first);
  }
  const std::size_t full_blocks = dates.size() / kPlaceboBlock;
  std::vector<std::size_t> block_order(full_blocks);
  std::iota(block_order.begin(), block_order.end(), std::size_t{0});
  std::mt19937 rng(seed);
  for (std::size_t i = full_blocks; i > 1; --i) {
    std::swap(block_order[i - 1], block_order[rng() % i]);
  }
  // Session i takes its features from session source[i]. A trailing partial block stays in place.
  std::vector<std::size_t> source(dates.size());
  for (std::size_t i = 0; i < dates.size(); ++i) {
    source[i] = i < full_blocks * kPlaceboBlock
                    ? block_order[i / kPlaceboBlock] * kPlaceboBlock + i % kPlaceboBlock
                    : i;
  }
  FieldRows out;
  for (const auto& [key, fields] : rows) {
    const auto index = static_cast<std::size_t>(std::lower_bound(dates.begin(), dates.end(), key.first) - dates.begin());
    const auto source_row = rows.find({dates[source[index]], key.second});
    if (source_row == rows.end()) continue;
    Fields copy = source_row->second;
    copy[0] = key.first;
    out.emplace(key, std::move(copy));
  }
  return out;
}

std::vector<Sample> load_samples(const LoadOptions& options) {
  const Table baseline_table = read_table(options.panel, "baseline panel");
  Joined joined = read_baseline(baseline_table, options.drop_prefixes);
  const Table labels = read_table(options.labels, "labels");
  std::map<Key, double> ewma;
  if (options.target == "next_var") {
    ewma = add_variance_terms(joined, labels);
  } else {
    joined.base_count = joined.names.size();
  }
  for (const auto& family : options.families) {
    add_family(joined, family, options.drop_prefixes, options.placebo_seed);
  }
  const auto target = target_labels(labels, options.target);

  std::vector<Sample> out;
  for (const auto& [key, cells] : joined.cells) {
    const auto label = target.find(key);
    if (label == target.end()) continue;
    Sample sample;
    sample.date = key.first;
    sample.symbol = key.second;
    sample.x.reserve(cells.size());
    for (const auto& cell : cells) {
      double value = missing();
      try {
        if (!cell.empty()) value = std::stod(cell);
      } catch (const std::exception&) {
        value = missing();
      }
      sample.x.push_back(value);
    }
    sample.base_count = joined.base_count;
    sample.y = label->second.first;
    sample.resolve = label->second.second;
    const auto ewma_value = ewma.find(key);
    if (ewma_value != ewma.end()) sample.ewma = ewma_value->second;
    out.push_back(std::move(sample));
  }
  return out;
}

}  // namespace factor
