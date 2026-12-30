#pragma once

#include "common.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace factor_events {

// One row of raw/fed_text.csv, written by score_text.sh. The first column is the release day, so the prefix
// check can cut the file by date.
struct TextScore {
    Day release;
    std::string type;                     // statement or minutes
    double tone = 0.0;                    // mean FinBERT (positive minus negative) over scored sentences
    std::optional<double> changed_share;  // statements only; empty for the first statement
    std::size_t sentences = 0;
    std::string file;
};

std::vector<TextScore> read_text_scores(const std::filesystem::path& csv);
void write_text_scores(const std::filesystem::path& csv, const std::vector<TextScore>& rows);

}  // namespace factor_events
