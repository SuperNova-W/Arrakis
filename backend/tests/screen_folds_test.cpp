#include "arrakis/model/screen_folds.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

TEST(ScreenFoldTest, ExcludesOneObservedSessionBeforeTestMonth) {
    const std::vector<std::string> dates{"2022-12-28", "2022-12-29", "2022-12-30", "2023-01-03"};
    const auto boundary = arrakis::model::screening::boundary_for_month(dates, "2023-01");
    EXPECT_EQ(boundary.embargo_date, "2022-12-30");
    EXPECT_TRUE(arrakis::model::screening::training_row_allowed("2022-12-29", boundary));
    EXPECT_FALSE(arrakis::model::screening::training_row_allowed("2022-12-30", boundary));
    EXPECT_FALSE(arrakis::model::screening::training_row_allowed("2023-01-03", boundary));
}
