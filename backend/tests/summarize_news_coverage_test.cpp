#define ARRAKIS_SUMMARIZE_NEWS_COVERAGE_NO_MAIN
#include "../services/ml_model/src/summarize_news_coverage.cpp"

#include <gtest/gtest.h>

namespace {

TEST(NewsCoverageSummaryTest, ComparesAgainstTrainingBaseRate) {
    const Rows rows{{"2023-01-03", 0.0F, 0.2F}, {"2023-01-04", 1.0F, 0.8F},
                    {"2023-02-03", 0.0F, 0.3F}, {"2023-02-06", 1.0F, 0.7F}};
    const auto result = summarize(rows, 0.25);
    EXPECT_DOUBLE_EQ(result.metrics.roc_auc, 1.0);
    EXPECT_DOUBLE_EQ(result.balanced_accuracy, 1.0);
    EXPECT_LT(result.brier, result.base_brier);
    EXPECT_NEAR(result.base_log_loss, 0.5623351446188083, 1.0e-12);
}

TEST(NewsCoverageSummaryTest, MonthBlockBootstrapIsPairedAndDeterministic) {
    const Rows full{{"2023-01-03", 0.0F, 0.2F}, {"2023-01-04", 1.0F, 0.8F},
                    {"2023-02-03", 0.0F, 0.3F}, {"2023-02-06", 1.0F, 0.7F}};
    const Rows capped{{"2023-01-03", 0.0F, 0.4F}, {"2023-01-04", 1.0F, 0.6F},
                      {"2023-02-03", 0.0F, 0.4F}, {"2023-02-06", 1.0F, 0.6F}};
    const auto full_months = group_months(full);
    const auto capped_months = group_months(capped);
    const auto first = bootstrap_delta(full_months, capped_months, 0.5, 0.5, 0, 128, 42);
    const auto second = bootstrap_delta(full_months, capped_months, 0.5, 0.5, 0, 128, 42);
    EXPECT_EQ(first, second);
    EXPECT_EQ(first.size(), 128U);
}

TEST(NewsCoverageSummaryTest, RejectsNonmatchingDatesOrLabels) {
    const Rows full{{"2023-01-03", 0.0F, 0.2F}};
    const Rows different_label{{"2023-01-03", 1.0F, 0.8F}};
    const Rows different_date{{"2023-01-04", 0.0F, 0.2F}};
    EXPECT_THROW(require_paired_rows(full, different_label), std::runtime_error);
    EXPECT_THROW(require_paired_rows(full, different_date), std::runtime_error);
}

TEST(NewsCoverageSummaryTest, RequiresAllRegisteredCalendarMonths) {
    const Rows partial{{"2023-01-03", 0.0F, 0.2F}, {"2023-02-03", 1.0F, 0.8F}};
    const auto months = group_months(partial);
    EXPECT_THROW(require_twelve_month_blocks(months, months), std::runtime_error);
}

}  // namespace
