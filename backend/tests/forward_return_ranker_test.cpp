#define ARRAKIS_FORWARD_RANKER_NO_MAIN
#include "../services/ml_model/src/train_forward_return_ranker.cpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <limits>
#include <string>

namespace {

forward_ranker::Dataset monthly_fixture() {
    forward_ranker::Dataset d;
    // Two complete 11-ETF sessions per month give a nonempty expanding train
    // range and enough whole sessions for each purge boundary.
    for (int year = 2021; year <= 2022; ++year) {
        const int final_month = year == 2021 ? 12 : 8;
        for (int month = 1; month <= final_month; ++month) {
            for (int day : {5, 19}) {
                char date[16]{};
                std::snprintf(date, sizeof(date), "%04d-%02d-%02d", year, month, day);
                for (int symbol = 0; symbol < 11; ++symbol) {
                    const auto etf = std::string{"ETF"} + (symbol < 10 ? "0" : "") + std::to_string(symbol);
                    d.dates.emplace_back(std::string{date} + "|" + etf);
                    d.etfs.push_back(etf);
                    d.months.push_back(std::string{date, 7});
                    d.returns.push_back(static_cast<float>(symbol - 5) / 100.0F);
                    d.target_ranks.push_back(static_cast<float>(symbol));
                    d.features.push_back(static_cast<float>(symbol));
                }
            }
        }
    }
    d.feature_names = {"return_1"};
    return d;
}

TEST(ForwardReturnRankerTest, PurgesWholeSessionsAtBothBoundaries) {
    const auto d = monthly_fixture();
    const auto folds = forward_ranker::build_folds(d, "2022-06", "2022-06", 2);
    ASSERT_EQ(folds.size(), 1U);
    const auto& f = folds.front();
    EXPECT_EQ(f.month, "2022-06");
    EXPECT_EQ(f.test.begin, f.validation.end + 22U);
    EXPECT_EQ(f.validation.begin, f.train.end + 22U);
    EXPECT_EQ(f.validation.end - f.validation.begin, 10U * 11U);
    EXPECT_EQ(f.test.end - f.test.begin, 2U * 11U);
}

TEST(ForwardReturnRankerTest, RequiresExactlyElevenDistinctSymbolsPerDate) {
    auto d = monthly_fixture();
    d.etfs[10] = d.etfs[9];
    EXPECT_THROW(static_cast<void>(forward_ranker::sessions(d)), std::runtime_error);
}

TEST(ForwardReturnRankerTest, AcceptsNaNFeaturesAsMissingValues) {
    const auto path = std::filesystem::temp_directory_path() /
        ("arrakis_forward_ranker_nan_fixture_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".csv");
    {
        std::ofstream out{path};
        out << "date,sector_id,target_forward_return,target_rank,return_1,news_sentiment\n";
        for (int i = 0; i < 11; ++i) {
            out << "2022-01-03|ETF" << (i < 10 ? "0" : "") << i << ',' << i << ",0.01," << i << ','
                << (i == 0 ? "nan" : "0.1") << ",999\n";
        }
    }
    const auto d = forward_ranker::load_dataset(path);
    std::filesystem::remove(path);
    ASSERT_EQ(d.cols(), 1U);
    EXPECT_EQ(d.feature_names.front(), "return_1");
    EXPECT_TRUE(std::isnan(d.features.front()));
    EXPECT_FLOAT_EQ(d.features[1], 0.1F);
}

TEST(ForwardReturnRankerTest, FoldSelectionUsesValidationMetricOnly) {
    EXPECT_TRUE(forward_ranker::validation_improves(0.2, -std::numeric_limits<double>::infinity()));
    EXPECT_FALSE(forward_ranker::validation_improves(0.2, 0.2));
    EXPECT_FALSE(forward_ranker::validation_improves(std::numeric_limits<double>::quiet_NaN(), 0.1));
}

TEST(ForwardReturnRankerTest, RejectsTestWindowAfterDevelopmentCutoff) {
    const auto d = monthly_fixture();
    EXPECT_THROW(static_cast<void>(forward_ranker::build_folds(d, "2023-01", "2023-01", 1)), std::invalid_argument);
}

} // namespace
