#include "arrakis/straddle/model.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

namespace {
using namespace arrakis::straddle;

TEST(QuantileNormal, MatchesKnownPoints) {
    const std::vector<double> q{0, 1, 2, 3, 4}, r{0, .25, .5, .75, 1};
    EXPECT_NEAR(quantile_normal(2, q, r), 0.0, 1e-9);
    EXPECT_NEAR(quantile_normal(3, q, r), 0.6744897501960817, 1e-9);
    EXPECT_NEAR(quantile_normal(-5, q, r), -5.199337582290661, 1e-9);
    EXPECT_NEAR(quantile_normal(9, q, r), 5.199337582290661, 1e-9);
    // Repeated training values take the middle of their range, as scikit-learn does.
    EXPECT_NEAR(quantile_normal(1, {0, 1, 1, 1, 4}, r), 0.0, 1e-9);
}

TEST(Model, LoadsTheDeployedFilesAndRejectsMissingInputs) {
    const Model model(ARRAKIS_STRADDLE_MODEL_DIR);
    EXPECT_FALSE(model.id().empty());
    EXPECT_THROW((void)model.predict({{"rv63", 0.02}}), std::invalid_argument);
    EXPECT_THROW(Model("/nonexistent"), std::runtime_error);
}

TEST(ReadInputs, RejectsAMissingColumnEvenWithoutRows) {
    const Model model(ARRAKIS_STRADDLE_MODEL_DIR);
    const auto required = model.required_inputs();
    EXPECT_NE(std::find(required.begin(), required.end(), "sprl"), required.end());
    EXPECT_EQ(std::find(required.begin(), required.end(), "pm"), required.end());
    const auto file = std::filesystem::temp_directory_path() / "straddle_inputs_header.csv";
    const auto write = [&](const std::string& skip) {
        std::ofstream out(file, std::ios::trunc);
        out << "symbol,report_date,as_of,entry_date,exit_date,expiry";
        for (const auto& name : required)
            if (name != skip) out << ',' << name;
        out << '\n';
    };
    write("");
    EXPECT_TRUE(read_inputs(file, required).empty());
    write("sprl");  // the nightly export once left this out
    EXPECT_THROW((void)read_inputs(file, required), std::runtime_error);
    std::filesystem::remove(file);
}
}  // namespace
