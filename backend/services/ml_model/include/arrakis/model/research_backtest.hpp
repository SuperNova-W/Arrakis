#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace arrakis::model {

struct ResearchPriceBar {
    std::string date;
    double open{};
    double close{};
};

struct ResearchPrediction {
    std::string date;
    int label{};
    double probability{};
};

struct ResearchBacktestConfig {
    double threshold{0.5};
    double fee_bps{1.0};
    double half_spread_bps{2.0};
    double slippage_bps{2.0};
    std::size_t execution_delay_sessions{1};
    double maximum_long_exposure{1.0};
    bool use_calibrated_probabilities{true};
    bool liquidate_at_session_close{true};
    std::string target_name;
    std::size_t bootstrap_block_sessions{20};
    std::size_t bootstrap_samples{1000};
    std::uint64_t bootstrap_seed{42};
    std::vector<std::size_t> bootstrap_sensitivity_block_sessions{5, 10, 20, 40};
};

struct ClassificationStats {
    std::size_t rows{};
    double accuracy{};
    double balanced_accuracy{};
    double roc_auc{};
    double log_loss{};
    double brier_score{};
    double expected_calibration_error{};
};

struct PerformanceStats {
    std::size_t sessions{};
    double total_return{};
    double cagr{};
    double sharpe{};
    double sortino{};
    double maximum_drawdown{};
    double turnover{};
    double average_daily_turnover{};
    double hit_rate{};
    double positive_session_rate{};
    std::size_t closed_trades{};
    double profit_factor{};
    double transaction_cost_fraction{};
};

struct DailyBacktestResult {
    std::string date;
    std::string fold;
    int label{};
    double probability{};
    double position{};
    double turnover{};
    double gross_return{};
    double cost_fraction{};
    double net_return{};
    double equity{};
    bool trade_closed{};
    double closed_trade_return{};
};

struct FoldBacktestResult {
    std::string fold;
    ClassificationStats classification;
    PerformanceStats performance;
};

struct CostSensitivityResult {
    double cost_multiplier{};
    double fee_bps{};
    double half_spread_bps{};
    double slippage_bps{};
    PerformanceStats performance;
};

struct RegimeBacktestResult {
    std::string regime;
    ClassificationStats classification;
    PerformanceStats performance;
};

struct DependenceAwareStats {
    std::size_t block_sessions{};
    std::size_t requested_block_sessions{};
    std::size_t requested_samples{};
    std::size_t finite_sharpe_samples{};
    std::uint64_t seed{};
    double strategy_sharpe_ci_low{};
    double strategy_sharpe_ci_high{};
    double annualized_excess_return_point_estimate{};
    double annualized_excess_return_ci_low{};
    double annualized_excess_return_ci_high{};
};

struct ResearchBacktestReport {
    std::size_t prediction_rows{};
    std::string first_prediction_date;
    std::string last_prediction_date;
    ClassificationStats classification;
    PerformanceStats strategy;
    PerformanceStats buy_and_hold;
    PerformanceStats momentum_20;
    PerformanceStats moving_average_20_50;
    std::vector<CostSensitivityResult> cost_sensitivity;
    std::vector<RegimeBacktestResult> volatility_regimes;
    std::vector<RegimeBacktestResult> macro_volatility_regimes;
    DependenceAwareStats dependence_aware;
    std::vector<DependenceAwareStats> block_length_sensitivity;
    std::vector<FoldBacktestResult> monthly_folds;
    std::vector<DailyBacktestResult> daily_results;
};

struct ResearchPortfolioPrediction {
    std::string symbol;
    std::string date;
    int label{};
    double probability{};
};

struct ResearchPortfolioPriceBar {
    std::string symbol;
    std::string date;
    double open{};
    double close{};
};

struct ResearchPortfolioConfig {
    double threshold{0.5};
    double fee_bps{1.0};
    double half_spread_bps{2.0};
    double slippage_bps{2.0};
    std::size_t execution_delay_sessions{1};
    std::size_t maximum_sector_positions{11};
    double maximum_portfolio_exposure{1.0};
    double maximum_sector_exposure{1.0};
    bool use_calibrated_probabilities{true};
    std::string target_name;
};

struct ResearchPortfolioPosition {
    std::string symbol;
    double probability{};
    double exposure{};
};

struct ResearchPortfolioDailyResult {
    std::string date;
    std::string fold;
    std::size_t active_sector_positions{};
    double gross_exposure{};
    double turnover{};
    double gross_return{};
    double cost_fraction{};
    double net_return{};
    double equity{};
    std::vector<ResearchPortfolioPosition> positions;
};

struct ResearchPortfolioFoldResult {
    std::string fold;
    std::string first_execution_date;
    std::string last_execution_date;
    ClassificationStats classification;
    PerformanceStats performance;
};

struct ResearchPortfolioBacktestReport {
    std::size_t prediction_rows{};
    std::size_t sector_count{};
    std::string first_prediction_date;
    std::string last_prediction_date;
    std::string first_execution_date;
    std::string last_execution_date;
    ClassificationStats classification;
    PerformanceStats strategy;
    std::vector<ResearchPortfolioFoldResult> monthly_folds;
    std::vector<ResearchPortfolioDailyResult> daily_results;
};

struct ResearchPortfolioSourceArtifact {
    std::string symbol;
    std::filesystem::path prediction_path;
    std::string prediction_sha256;
    std::filesystem::path price_path;
    std::string price_sha256;
};

[[nodiscard]] ResearchBacktestReport run_research_backtest(
    const std::vector<ResearchPrediction>& predictions,
    const std::vector<ResearchPriceBar>& prices,
    const ResearchBacktestConfig& config,
    const std::vector<ResearchPriceBar>& macro_regime_prices = {});

[[nodiscard]] ResearchPortfolioBacktestReport run_research_portfolio_backtest(
    const std::vector<ResearchPortfolioPrediction>& predictions,
    const std::vector<ResearchPortfolioPriceBar>& prices,
    const ResearchPortfolioConfig& config);

void write_research_portfolio_backtest_report(
    const std::filesystem::path& report_path,
    const std::filesystem::path& returns_path,
    const ResearchPortfolioConfig& config,
    const ResearchPortfolioBacktestReport& report,
    const std::vector<ResearchPortfolioSourceArtifact>& sources);

void write_research_backtest_report(
    const std::filesystem::path& report_path,
    const std::filesystem::path& returns_path,
    const std::filesystem::path& prediction_path,
    const std::filesystem::path& price_path,
    const ResearchBacktestConfig& config,
    const ResearchBacktestReport& report,
    const std::filesystem::path& dataset_path = {},
    const std::filesystem::path& training_report_path = {},
    const std::filesystem::path& macro_regime_price_path = {});

}  // namespace arrakis::model
