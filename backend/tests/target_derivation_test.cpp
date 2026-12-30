#include "arrakis/model/target_derivation.hpp"

#include <gtest/gtest.h>

#include <stdexcept>

TEST(TargetDerivation, ComparesAlignedCloseToCloseReturnsAgainstSpy) {
    // XLK gains 2%; SPY gains 1%, so the next-day relative target is positive.
    EXPECT_TRUE(arrakis::model::relative_return_direction(100.0, 102.0, 200.0, 202.0));
    // XLK gains less than SPY over the same interval.
    EXPECT_FALSE(arrakis::model::relative_return_direction(100.0, 101.0, 200.0, 204.0));
    // Equal returns are not a positive target.
    EXPECT_FALSE(arrakis::model::relative_return_direction(100.0, 102.0, 200.0, 204.0));
}

TEST(TargetDerivation, RejectsInvalidPrices) {
    EXPECT_THROW(static_cast<void>(arrakis::model::relative_return_direction(
                     0.0, 101.0, 200.0, 201.0)),
                 std::invalid_argument);
}
