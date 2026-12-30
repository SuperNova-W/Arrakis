#include "arrakis/model/research_backtest.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace {

using arrakis::model::ResearchBacktestConfig;
using arrakis::model::ResearchPrediction;
using arrakis::model::ResearchPriceBar;
using arrakis::model::ResearchPortfolioConfig;
using arrakis::model::ResearchPortfolioPrediction;
using arrakis::model::ResearchPortfolioPriceBar;

std::vector<ResearchPortfolioPriceBar> portfolio_prices() {
    return {
        {"XLE", "2024-01-01", 50.0, 50.0},
        {"XLE", "2024-01-02", 50.0, 55.0},
        {"XLE", "2024-01-03", 50.0, 50.0},
        {"XLF", "2024-01-01", 100.0, 100.0},
        {"XLF", "2024-01-02", 100.0, 120.0},
        {"XLF", "2024-01-03", 100.0, 100.0},
        {"XLK", "2024-01-01", 100.0, 100.0},
        {"XLK", "2024-01-02", 100.0, 200.0},
        {"XLK", "2024-01-03", 100.0, 100.0},
    };
}

TEST(ResearchBacktest, EntersAtNextOpenAndChargesBothSidesOfTurnover) {
    const std::vector<ResearchPrediction> predictions{
        {"2024-01-01", 1, 0.9},
        {"2024-01-02", 0, 0.1},
    };
    const std::vector<ResearchPriceBar> prices{
        {"2024-01-01", 100.0, 100.0},
        {"2024-01-02", 100.0, 110.0},
        {"2024-01-03", 121.0, 121.0},
        {"2024-01-04", 110.0, 110.0},
    };
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.fee_bps = 1.0;
    config.half_spread_bps = 2.0;
    config.slippage_bps = 2.0;

    const auto report = arrakis::model::run_research_backtest(predictions, prices, config);

    ASSERT_EQ(report.daily_results.size(), 3U);
    EXPECT_DOUBLE_EQ(report.daily_results[0].position, 0.0);
    EXPECT_DOUBLE_EQ(report.daily_results[1].position, 1.0);
    EXPECT_DOUBLE_EQ(report.daily_results[1].turnover, 2.0);
    EXPECT_TRUE(report.daily_results[1].trade_closed);
    EXPECT_NEAR(report.daily_results[1].net_return, 1.1 * (1.0 - 0.0005) * (1.0 - 0.0005) - 1.0, 1.0e-12);
    EXPECT_DOUBLE_EQ(report.daily_results[2].position, 0.0);
    EXPECT_DOUBLE_EQ(report.daily_results[2].turnover, 0.0);
    EXPECT_FALSE(report.daily_results[2].trade_closed);
    EXPECT_DOUBLE_EQ(report.daily_results[2].net_return, 0.0);
    EXPECT_EQ(report.classification.rows, 2U);
    EXPECT_DOUBLE_EQ(report.classification.accuracy, 1.0);
    EXPECT_DOUBLE_EQ(report.classification.roc_auc, 1.0);
    EXPECT_EQ(report.monthly_folds.size(), 1U);
    EXPECT_EQ(report.strategy.closed_trades, 1U);
    EXPECT_DOUBLE_EQ(report.strategy.hit_rate, 1.0);
    ASSERT_EQ(report.cost_sensitivity.size(), 4U);
    EXPECT_DOUBLE_EQ(report.cost_sensitivity[0].cost_multiplier, 0.5);
    EXPECT_DOUBLE_EQ(report.cost_sensitivity[1].cost_multiplier, 1.0);
    EXPECT_DOUBLE_EQ(report.cost_sensitivity[2].cost_multiplier, 1.5);
    EXPECT_DOUBLE_EQ(report.cost_sensitivity[3].cost_multiplier, 2.0);
    EXPECT_GT(report.cost_sensitivity[0].performance.total_return,
              report.cost_sensitivity[1].performance.total_return);
    EXPECT_GT(report.cost_sensitivity[1].performance.total_return,
              report.cost_sensitivity[2].performance.total_return);
    EXPECT_GT(report.cost_sensitivity[2].performance.total_return,
              report.cost_sensitivity[3].performance.total_return);

    config.fee_bps = 5000.0;
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(predictions, prices, config)),
                 std::invalid_argument);
}

TEST(ResearchBacktest, LiquidatesAtEndAndIncludesClosingCost) {
    const std::vector<ResearchPrediction> predictions{{"2024-01-01", 0, 0.9}};
    const std::vector<ResearchPriceBar> prices{
        {"2024-01-01", 100.0, 100.0},
        {"2024-01-02", 100.0, 100.0},
    };
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";

    const auto report = arrakis::model::run_research_backtest(predictions, prices, config);

    ASSERT_EQ(report.daily_results.size(), 2U);
    EXPECT_DOUBLE_EQ(report.daily_results.back().turnover, 2.0);
    EXPECT_NEAR(report.daily_results.back().cost_fraction, 0.001, 1.0e-12);
    EXPECT_TRUE(report.daily_results.back().trade_closed);
    EXPECT_EQ(report.strategy.hit_rate, 0.0);
    EXPECT_NEAR(report.strategy.total_return, (1.0 - 0.0005) * (1.0 - 0.0005) - 1.0, 1.0e-12);
}

TEST(ResearchBacktest, RejectsInvalidExposureAndMissingExecutionSession) {
    const std::vector<ResearchPrediction> predictions{{"2024-01-01", 1, 0.9}};
    const std::vector<ResearchPriceBar> prices{{"2024-01-01", 100.0, 100.0}};
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.maximum_long_exposure = 1.1;
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(predictions, prices, config)), std::invalid_argument);

    config.maximum_long_exposure = 1.0;
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(predictions, prices, config)), std::invalid_argument);
}

TEST(ResearchBacktest, RejectsLabelsThatDoNotMatchNextSessionExecutionPrices) {
    const std::vector<ResearchPrediction> predictions{{"2024-01-01", 0, 0.9}};
    const std::vector<ResearchPriceBar> prices{
        {"2024-01-01", 100.0, 100.0},
        {"2024-01-02", 100.0, 101.0},
    };
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(predictions, prices, config)), std::invalid_argument);
}

TEST(ResearchBacktest, UsesClosedTradeReturnsForProfitFactor) {
    const std::vector<ResearchPrediction> predictions{
        {"2024-01-01", 1, 0.9},
        {"2024-01-02", 0, 0.9},
    };
    const std::vector<ResearchPriceBar> prices{
        {"2024-01-01", 100.0, 100.0},
        {"2024-01-02", 100.0, 110.0},
        {"2024-01-03", 100.0, 90.0},
    };
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.fee_bps = 0.0;
    config.half_spread_bps = 0.0;
    config.slippage_bps = 0.0;

    const auto report = arrakis::model::run_research_backtest(predictions, prices, config);

    EXPECT_EQ(report.strategy.closed_trades, 2U);
    EXPECT_NEAR(report.strategy.profit_factor, 1.0, 1.0e-12);
}

TEST(ResearchBacktest, NextCloseTargetIsCheckedSeparatelyFromDelayedOpenToCloseReturn) {
    const std::vector<ResearchPrediction> predictions{{"2024-01-01", 1, 0.9}};
    const std::vector<ResearchPriceBar> prices{
        {"2024-01-01", 95.0, 100.0},
        {"2024-01-02", 110.0, 105.0},
        {"2024-01-03", 105.0, 106.0},
    };
    ResearchBacktestConfig config;
    config.target_name = "target_next_close_up";
    config.fee_bps = 5.0;
    config.half_spread_bps = 5.0;
    config.slippage_bps = 5.0;
    const auto report = arrakis::model::run_research_backtest(predictions, prices, config);

    ASSERT_EQ(report.classification.rows, 1U);
    ASSERT_EQ(report.daily_results.size(), 2U);
    EXPECT_EQ(report.daily_results[1].date, "2024-01-02");
    EXPECT_EQ(report.daily_results[1].label, 1);
    EXPECT_NEAR(report.daily_results[1].gross_return, 105.0 / 110.0 - 1.0, 1.0e-12);
    EXPECT_NEAR(report.daily_results[1].net_return,
                (105.0 / 110.0) * std::pow(1.0 - 15.0 / 10000.0, 2.0) - 1.0,
                1.0e-12);
    EXPECT_LT(report.daily_results[1].net_return, report.daily_results[1].gross_return);

    const std::vector<ResearchPrediction> wrong_label{{"2024-01-01", 0, 0.9}};
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(wrong_label, prices, config)), std::invalid_argument);
    const std::vector<ResearchPrediction> missing_date{{"2023-12-31", 1, 0.9}};
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(missing_date, prices, config)), std::invalid_argument);

    config.target_name = "forward_return_1d_open_to_close_up";
    config.execution_delay_sessions = 2U;
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_backtest(predictions, prices, config)), std::invalid_argument);
}

TEST(ResearchBacktest, UsesDeterministicCircularBlockBootstrapForAggregateUncertainty) {
    constexpr double returns[]{0.010, -0.006, 0.004, -0.012, 0.008, -0.003,
                               0.015, -0.009, 0.002, -0.005, 0.011, -0.007};
    std::vector<ResearchPriceBar> prices;
    prices.reserve(13U);
    auto previous_close = 100.0;
    for (std::size_t index = 0; index < 13U; ++index) {
        const auto date = "2024-01-" + std::string(index < 9U ? "0" : "") + std::to_string(index + 1U);
        const auto open = previous_close;
        const auto close = index == 0U ? open : open * (1.0 + returns[index - 1U]);
        prices.push_back({date, open, close});
        previous_close = close;
    }
    std::vector<ResearchPrediction> predictions;
    predictions.reserve(12U);
    for (std::size_t index = 0; index < 12U; ++index) {
        const auto date = "2024-01-" + std::string(index < 9U ? "0" : "") + std::to_string(index + 1U);
        const auto label = prices[index + 1U].close > prices[index + 1U].open ? 1 : 0;
        predictions.push_back({date, label, index % 2U == 0U ? 0.9 : 0.1});
    }
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.bootstrap_block_sessions = 3U;
    config.bootstrap_samples = 250U;
    config.bootstrap_seed = 8675309U;

    const auto first = arrakis::model::run_research_backtest(predictions, prices, config);
    const auto repeated = arrakis::model::run_research_backtest(predictions, prices, config);

    EXPECT_EQ(first.dependence_aware.block_sessions, 3U);
    EXPECT_EQ(first.dependence_aware.requested_samples, 250U);
    EXPECT_EQ(first.dependence_aware.finite_sharpe_samples, 250U);
    ASSERT_EQ(first.block_length_sensitivity.size(), 4U);
    EXPECT_EQ(first.block_length_sensitivity[0].requested_block_sessions, 5U);
    EXPECT_EQ(first.block_length_sensitivity[0].block_sessions, 5U);
    EXPECT_EQ(first.block_length_sensitivity[3].requested_block_sessions, 40U);
    EXPECT_EQ(first.block_length_sensitivity[3].block_sessions, first.daily_results.size());
    EXPECT_LE(first.dependence_aware.strategy_sharpe_ci_low, first.dependence_aware.strategy_sharpe_ci_high);
    EXPECT_LE(first.dependence_aware.annualized_excess_return_ci_low,
              first.dependence_aware.annualized_excess_return_ci_high);
    EXPECT_DOUBLE_EQ(first.dependence_aware.strategy_sharpe_ci_low,
                     repeated.dependence_aware.strategy_sharpe_ci_low);
    EXPECT_DOUBLE_EQ(first.dependence_aware.strategy_sharpe_ci_high,
                     repeated.dependence_aware.strategy_sharpe_ci_high);
    EXPECT_DOUBLE_EQ(first.dependence_aware.annualized_excess_return_ci_low,
                     repeated.dependence_aware.annualized_excess_return_ci_low);
    EXPECT_DOUBLE_EQ(first.dependence_aware.annualized_excess_return_ci_high,
                     repeated.dependence_aware.annualized_excess_return_ci_high);
    for (std::size_t index = 0; index < first.block_length_sensitivity.size(); ++index) {
        EXPECT_DOUBLE_EQ(first.block_length_sensitivity[index].strategy_sharpe_ci_low,
                         repeated.block_length_sensitivity[index].strategy_sharpe_ci_low);
        EXPECT_DOUBLE_EQ(first.block_length_sensitivity[index].strategy_sharpe_ci_high,
                         repeated.block_length_sensitivity[index].strategy_sharpe_ci_high);
    }
}

TEST(ResearchBacktest, ReportsLookaheadSafeVolatilityRegimes) {
    std::vector<ResearchPriceBar> prices;
    prices.reserve(201U);
    auto previous_close = 100.0;
    for (std::size_t index = 0; index <= 200U; ++index) {
        const auto date = "2024-" + std::to_string(100000U + index);
        const auto open = previous_close;
        double daily_return = 0.0;
        if (index > 0U) {
            daily_return = index <= 100U ? 0.001 : (index % 2U == 0U ? 0.02 : -0.02);
        }
        const auto close = open * (1.0 + daily_return);
        prices.push_back({date, open, close});
        previous_close = close;
    }
    std::vector<ResearchPrediction> predictions;
    predictions.reserve(200U);
    for (std::size_t index = 0; index < 200U; ++index) {
        const auto& execution_bar = prices[index + 1U];
        predictions.push_back({prices[index].date, execution_bar.close > execution_bar.open ? 1 : 0, 0.6});
    }
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.bootstrap_block_sessions = 10U;
    config.bootstrap_samples = 100U;

    const auto report = arrakis::model::run_research_backtest(predictions, prices, config);

    EXPECT_TRUE(std::ranges::any_of(report.volatility_regimes, [](const auto& group) {
        return group.regime == "warmup" && group.classification.rows > 0U;
    }));
    EXPECT_TRUE(std::ranges::any_of(report.volatility_regimes, [](const auto& group) {
        return group.regime == "low_volatility" && group.classification.rows > 0U;
    }));
    EXPECT_TRUE(std::ranges::any_of(report.volatility_regimes, [](const auto& group) {
        return group.regime == "high_volatility" && group.classification.rows > 0U;
    }));
    EXPECT_TRUE(std::ranges::all_of(report.volatility_regimes, [](const auto& group) {
        return group.performance.sessions == group.classification.rows;
    }));
}

TEST(ResearchBacktest, ReportsBroadMarketRegimesFromPriorVixCloses) {
    std::vector<ResearchPriceBar> prices;
    std::vector<ResearchPriceBar> vix;
    prices.reserve(82U);
    vix.reserve(82U);
    auto previous_close = 100.0;
    for (std::size_t index = 0; index < 82U; ++index) {
        const auto date = "2024-" + std::to_string(100000U + index);
        const auto open = previous_close;
        const auto close = open * (index % 2U == 0U ? 1.01 : 0.99);
        prices.push_back({date, open, close});
        vix.push_back({date, 10.0 + static_cast<double>(index % 11U), 10.0 + static_cast<double>(index % 11U)});
        previous_close = close;
    }
    std::vector<ResearchPrediction> predictions;
    predictions.reserve(80U);
    for (std::size_t index = 0; index < 80U; ++index) {
        const auto& execution_bar = prices[index + 1U];
        predictions.push_back({prices[index].date, execution_bar.close > execution_bar.open ? 1 : 0, 0.6});
    }
    ResearchBacktestConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.bootstrap_samples = 50U;

    const auto report = arrakis::model::run_research_backtest(predictions, prices, config, vix);

    EXPECT_TRUE(std::ranges::any_of(report.macro_volatility_regimes, [](const auto& group) {
        return group.regime == "warmup" && group.classification.rows > 0U;
    }));
    EXPECT_TRUE(std::ranges::any_of(report.macro_volatility_regimes, [](const auto& group) {
        return group.regime == "low_vix" && group.classification.rows > 0U;
    }));
    EXPECT_TRUE(std::ranges::any_of(report.macro_volatility_regimes, [](const auto& group) {
        return group.regime == "high_vix" && group.classification.rows > 0U;
    }));
    EXPECT_TRUE(std::ranges::all_of(report.macro_volatility_regimes, [](const auto& group) {
        return group.performance.sessions == group.classification.rows;
    }));
}

TEST(ResearchPortfolioBacktest, RanksTiesDeterministicallyAndEnforcesPositionAndExposureCaps) {
    const std::vector<ResearchPortfolioPrediction> predictions{
        {"XLK", "2024-01-01", 1, 0.9},
        {"XLF", "2024-01-01", 1, 0.9},
        {"XLE", "2024-01-01", 1, 0.9},
    };
    ResearchPortfolioConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.maximum_sector_positions = 2U;
    config.maximum_portfolio_exposure = 0.9;
    config.maximum_sector_exposure = 0.4;

    const auto report = arrakis::model::run_research_portfolio_backtest(predictions, portfolio_prices(), config);

    ASSERT_EQ(report.daily_results.size(), 2U);
    const auto& day = report.daily_results.back();
    ASSERT_EQ(day.positions.size(), 2U);
    EXPECT_EQ(day.positions[0].symbol, "XLE");
    EXPECT_EQ(day.positions[1].symbol, "XLF");
    EXPECT_DOUBLE_EQ(day.positions[0].exposure, 0.4);
    EXPECT_DOUBLE_EQ(day.positions[1].exposure, 0.4);
    EXPECT_DOUBLE_EQ(day.gross_exposure, 0.8);
    EXPECT_LE(day.gross_exposure, config.maximum_portfolio_exposure);
    EXPECT_LE(day.positions[0].exposure, config.maximum_sector_exposure);
    EXPECT_DOUBLE_EQ(day.turnover, 1.6);
    EXPECT_NEAR(day.gross_return, 0.12, 1.0e-12);
    EXPECT_NEAR(day.cost_fraction, 0.0008, 1.0e-12);
    EXPECT_NEAR(day.net_return, 1.12 * (1.0 - 0.0004) * (1.0 - 0.0004) - 1.0, 1.0e-12);
    EXPECT_EQ(report.classification.rows, 3U);
    EXPECT_EQ(report.sector_count, 3U);
    EXPECT_EQ(report.strategy.closed_trades, 1U);
    EXPECT_EQ(report.monthly_folds.size(), 1U);
}

TEST(ResearchPortfolioBacktest, EnforcesTotalExposureAndChargesTwoSidedCosts) {
    const std::vector<ResearchPortfolioPrediction> predictions{
        {"XLE", "2024-01-01", 1, 0.8},
        {"XLF", "2024-01-01", 1, 0.7},
    };
    ResearchPortfolioConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    config.maximum_sector_positions = 2U;
    config.maximum_portfolio_exposure = 0.5;
    config.maximum_sector_exposure = 0.3;
    config.fee_bps = 0.0;
    config.half_spread_bps = 0.0;
    config.slippage_bps = 0.0;

    const auto report = arrakis::model::run_research_portfolio_backtest(predictions, portfolio_prices(), config);

    const auto& invested_day = report.daily_results.back();
    ASSERT_EQ(invested_day.positions.size(), 2U);
    EXPECT_DOUBLE_EQ(invested_day.positions[0].exposure, 0.25);
    EXPECT_DOUBLE_EQ(invested_day.positions[1].exposure, 0.25);
    EXPECT_DOUBLE_EQ(invested_day.gross_exposure, config.maximum_portfolio_exposure);
    EXPECT_DOUBLE_EQ(invested_day.cost_fraction, 0.0);
}

TEST(ResearchPortfolioBacktest, RejectsMismatchedLabelsDuplicateRowsAndInvalidExposureCaps) {
    const std::vector<ResearchPortfolioPrediction> predictions{{"XLE", "2024-01-01", 0, 0.9}};
    ResearchPortfolioConfig config;
    config.target_name = "forward_return_1d_open_to_close_up";
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_portfolio_backtest(
        predictions, portfolio_prices(), config)), std::invalid_argument);

    const std::vector<ResearchPortfolioPrediction> duplicates{
        {"XLE", "2024-01-01", 1, 0.9}, {"XLE", "2024-01-01", 1, 0.8}};
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_portfolio_backtest(
        duplicates, portfolio_prices(), config)), std::invalid_argument);

    config.maximum_portfolio_exposure = 1.1;
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_portfolio_backtest(
        std::vector<ResearchPortfolioPrediction>{{"XLE", "2024-01-01", 1, 0.9}},
        portfolio_prices(), config)), std::invalid_argument);
    config.maximum_portfolio_exposure = 1.0;
    config.maximum_sector_exposure = -0.1;
    EXPECT_THROW(static_cast<void>(arrakis::model::run_research_portfolio_backtest(
        std::vector<ResearchPortfolioPrediction>{{"XLE", "2024-01-01", 1, 0.9}},
        portfolio_prices(), config)), std::invalid_argument);
}

}  // namespace
