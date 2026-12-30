#include "holm.hpp"

#include "json.hpp"
#include "stats.hpp"

#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace factor {
namespace {

constexpr double kAlpha = 0.05;

struct Entry {
  fs::path file;
  std::string target;
  double improvement{};
  double ci_low{};
  double auc_difference{};
  double p_raw{};
};

const Json& member(const Json& object, std::string_view key, const fs::path& file) {
  const Json* found = object.find(key);
  require(found != nullptr, "missing \"" + std::string(key) + "\" in " + file.string());
  return *found;
}

Entry read_entry(const fs::path& file) {
  std::ifstream in(file);
  require(bool(in), "cannot read " + file.string());
  std::stringstream text;
  text << in.rdbuf();
  const Json root = parse_json(text.str());
  const Json& family = member(member(root, "difference", file), "family_vs_baseline", file);
  const Json& loss = member(family, "log_loss_improvement", file);
  const Json& interval = member(loss, "ci95", file);
  require(interval.items.size() == 2, "ci95 must hold two values in " + file.string());

  Entry entry;
  entry.file = file;
  entry.target = member(root, "target", file).text;
  entry.improvement = member(loss, "estimate", file).as_number();
  entry.ci_low = interval.items[0].as_number();
  entry.p_raw = member(loss, "p_one_sided", file).as_number();
  entry.auc_difference = member(member(family, "auc_difference", file), "estimate", file).as_number();
  return entry;
}

}  // namespace

int run_holm(const std::vector<fs::path>& files) {
  require(!files.empty(), "holm needs at least one metrics.json file");
  std::vector<Entry> entries;
  for (const auto& file : files) entries.push_back(read_entry(file));
  std::vector<double> raw;
  for (const auto& entry : entries) raw.push_back(entry.p_raw);
  const std::vector<double> adjusted = holm_adjust(raw);

  std::cout << std::left << std::setw(16) << "target" << std::setw(14) << "ll_gain" << std::setw(14)
            << "ci95_low" << std::setw(12) << "p_raw" << std::setw(12) << "p_holm" << std::setw(12)
            << "auc_diff" << "result  file\n";
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const Entry& e = entries[i];
    const bool pass = e.ci_low > 0 && adjusted[i] < kAlpha && e.auc_difference > 0;
    std::cout << std::left << std::setw(16) << e.target << std::setw(14) << std::setprecision(5) << e.improvement
              << std::setw(14) << e.ci_low << std::setw(12) << e.p_raw << std::setw(12) << adjusted[i]
              << std::setw(12) << e.auc_difference << (pass ? "PASS    " : "not supp ") << e.file.string()
              << '\n';
  }
  return 0;
}

}  // namespace factor
