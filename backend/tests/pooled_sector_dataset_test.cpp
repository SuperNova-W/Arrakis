#include "arrakis/model/dataset.hpp"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <string_view>

namespace {
constexpr std::array<std::string_view, 11> kSectors{
    "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};
}

TEST(PooledSectorDataset, AllInputsShareChronologicalTargetSchema) {
    const std::filesystem::path root{ARRAKIS_SECTOR_TRAINING_DIR};
    arrakis::model::Dataset reference;
    for (const auto sector : kSectors) {
        const auto data = arrakis::model::load_csv(
            root / (std::string{sector} + ".csv"), "target_next_close_up");
        ASSERT_GT(data.row_count(), 1000U) << sector;
        ASSERT_EQ(data.feature_count(), 36U) << sector;
        ASSERT_EQ(data.feature_names, reference.feature_names.empty() ? data.feature_names : reference.feature_names)
            << sector;
        ASSERT_EQ(data.dates.front(), "2019-01-02") << sector;
        ASSERT_EQ(data.dates.back(), "2023-12-28") << sector;
        for (std::size_t i = 1; i < data.dates.size(); ++i) EXPECT_LT(data.dates[i - 1], data.dates[i]) << sector;
        for (const float label : data.labels) EXPECT_TRUE(label == 0.0F || label == 1.0F) << sector;
        if (reference.feature_names.empty()) reference = data;
    }
}
