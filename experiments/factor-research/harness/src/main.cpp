// Factor research harness: builds the baseline panel and labels, scores families against the baseline
// with walk-forward XGBoost, compares results with Holm, and runs the self-tests.
// Run from the repository root. See experiments/factor-research/PROTOCOL.md.

#include "baseline.hpp"
#include "holm.hpp"
#include "score.hpp"
#include "tests.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace factor {
namespace {

constexpr std::string_view kFactorsRoot = "backend/data/factors";

FamilyInput family_input(const std::string& name) {
  require(!name.empty() && name.find('/') == std::string::npos, "bad family name: " + name);
  const fs::path folder = fs::path(kFactorsRoot) / name;
  return FamilyInput{name, folder / "panel_dev.csv", folder / "dictionary.tsv"};
}

ScoreOptions parse_score(int argc, char** argv) {
  ScoreOptions options;
  options.load.panel = fs::path(kFactorsRoot) / "baseline" / "panel_dev.csv";
  options.load.labels = fs::path(kFactorsRoot) / "baseline" / "labels.csv";
  for (int i = 2; i < argc; i += 2) {
    const std::string flag = argv[i];
    require(i + 1 < argc, flag + " needs a value");
    const std::string value = argv[i + 1];
    if (flag == "--target") {
      require(std::find(targets.begin(), targets.end(), value) != targets.end(), "unknown target: " + value);
      options.load.target = value;
    } else if (flag == "--out") {
      options.out = value;
    } else if (flag == "--family") {
      options.load.families.push_back(family_input(value));
    } else if (flag == "--drop-prefix") {
      options.load.drop_prefixes.push_back(value);
    } else if (flag == "--seeds") {
      options.seeds = std::stoi(value);
    } else if (flag == "--threads") {
      options.threads = std::stoi(value);
    } else if (flag == "--placebo") {
      options.load.placebo_seed = static_cast<std::uint32_t>(std::stoul(value));
    } else {
      throw std::runtime_error("unknown option: " + flag);
    }
  }
  require(!options.load.target.empty(), "score needs --target");
  require(!options.out.empty(), "score needs --out");
  return options;
}

int score_command(int argc, char** argv) {
  const ScoreOptions options = parse_score(argc, argv);
  const ScoreReport report = run_score(options);
  std::cout << options.load.target << ": " << report.rows << " scored rows over " << report.folds
            << " test months, written to " << options.out.string() << '\n';
  return 0;
}

int usage() {
  std::cerr << "usage:\n"
               "  factor_harness build_baseline\n"
               "  factor_harness build_panel REPO_ROOT DATA_DIR\n"
               "  factor_harness score --target T --out DIR [--family NAME]... [--drop-prefix P]... "
               "[--seeds N] [--threads N] [--placebo SEED]\n"
               "  factor_harness holm METRICS_JSON...\n"
               "  factor_harness test\n";
  return 2;
}

}  // namespace
}  // namespace factor

int main(int argc, char** argv) {
  using namespace factor;
  try {
    if (argc < 2) return usage();
    const std::string command = argv[1];
    if (command == "build_baseline" || command == "build_labels") {
      build_baseline(".", "backend/data/factors/baseline", true);
      return 0;
    }
    if (command == "build_panel") {
      require(argc == 4, "usage: factor_harness build_panel REPO_ROOT DATA_DIR");
      build_baseline(argv[2], argv[3], false);
      return 0;
    }
    if (command == "score") return score_command(argc, argv);
    if (command == "holm") {
      std::vector<fs::path> files;
      for (int i = 2; i < argc; ++i) files.emplace_back(argv[i]);
      return run_holm(files);
    }
    if (command == "test") return run_tests();
    return usage();
  } catch (const std::exception& e) {
    std::cerr << "factor_harness: " << e.what() << '\n';
    return 1;
  }
}
