#pragma once

#include "common.hpp"

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace factor {

using Key = std::pair<std::string, std::string>;  // (session_date, symbol)
using Fields = std::vector<std::string>;
using FieldRows = std::map<Key, Fields>;

struct FamilyInput {
  std::string name;
  fs::path panel;       // panel_dev.csv of the family
  fs::path dictionary;  // dictionary.tsv of the family
};

struct LoadOptions {
  fs::path panel;   // backend/data/factors/baseline/panel_dev.csv
  fs::path labels;  // backend/data/factors/baseline/labels.csv
  std::string target;
  std::vector<FamilyInput> families;
  std::vector<std::string> drop_prefixes;
  std::optional<std::uint32_t> placebo_seed;  // shifts family rows in time before the join
};

// One scored row: a baseline (and family) feature vector with its label.
struct Sample {
  std::string date, symbol;
  std::vector<double> x;     // baseline columns, then variance terms (next_var), then family columns
  std::size_t base_count{};  // columns 0 .. base_count-1 belong to the baseline model
  double y{};                // 0 or 1, or the realized variance for next_var
  std::string resolve;       // label resolution date
  double ewma{std::numeric_limits<double>::quiet_NaN()};  // EWMA variance forecast (next_var only)
};

// Columns whose dictionary vintage_status starts with "revised". They cannot be selected.
std::vector<std::string> revised_features(const fs::path& dictionary);

// Circularly shuffles blocks of 63 sessions in time. The same permutation applies to every symbol.
FieldRows shift_family_rows(const FieldRows& rows, std::uint32_t seed);

// Reads the baseline, labels and families, joins them by (date, symbol) and returns sorted samples.
// Throws on any panel, family or label row dated after the cutoff.
std::vector<Sample> load_samples(const LoadOptions& options);

}  // namespace factor
