#include "arrakis/straddle/model.hpp"

#include <gtest/gtest.h>

#include <cmath>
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
}  // namespace
