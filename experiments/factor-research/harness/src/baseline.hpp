#pragma once

#include "common.hpp"

#include <map>
#include <string>
#include <vector>

namespace factor {

struct Bar {
  std::string date;
  double open{}, high{}, low{}, close{}, volume{};
};

struct Row {
  std::string date, symbol;
  std::vector<double> x;
};

struct Label {
  std::string date, symbol;
  std::map<std::string, double> y;
  std::map<std::string, std::string> resolved;
};

// Writes panel_dev.csv, panel_later.csv, labels.csv and (optionally) dictionary.tsv and manifest.json.
void build_baseline(const fs::path& root, const fs::path& out, bool deliver_aux = true);
std::map<std::string, std::vector<Bar>> load_prices(const fs::path& root);
std::vector<Label> make_labels(const std::map<std::string, std::vector<Bar>>& all);

}  // namespace factor
