#pragma once

#include "common.hpp"

#include <vector>

namespace factor {

// Reads family-vs-baseline results from several metrics.json files, adjusts the log loss p-values with
// Holm across the files, prints a table, and returns 0. Throws if a file lacks the comparison.
int run_holm(const std::vector<fs::path>& files);

}  // namespace factor
