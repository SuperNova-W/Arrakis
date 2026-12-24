#include "arrakis/model/research_backtest.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace arrakis::model {
namespace {
constexpr double kEpsilon = 1.0e-12;
constexpr double kAnnualization = 252.0;
constexpr std::string_view kSupportedBacktestTarget{"forward_return_1d_open_to_close_up"};
constexpr std::string_view kSupportedNextCloseTarget{"target_next_close_up"};

[[nodiscard]] std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read file for SHA-256: " + path.string());
    using DigestContext = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    DigestContext context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("cannot initialize SHA-256 for: " + path.string());
    }
    std::array<char, 64U * 1024U> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) {
            throw std::runtime_error("cannot update SHA-256 for: " + path.string());
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_length) != 1) {
        throw std::runtime_error("cannot finalize SHA-256 for: " + path.string());
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

[[nodiscard]] ClassificationStats classification_stats(
    const std::vector<ResearchPrediction>& predictions, const double threshold) {
    ClassificationStats result;
    result.rows = predictions.size();
    if (predictions.empty()) return result;

    std::size_t true_positive = 0;
    std::size_t true_negative = 0;
    std::size_t positive = 0;
    std::size_t negative = 0;
    double log_loss_sum = 0.0;
    double brier_sum = 0.0;
    std::array<std::size_t, 10> bin_count{};
    std::array<double, 10> bin_probability{};
    std::array<double, 10> bin_label{};
    std::vector<std::pair<double, int>> ranked;
    ranked.reserve(predictions.size());

    for (const auto& prediction : predictions) {
        const auto classification = prediction.probability >= threshold ? 1 : 0;
        if (prediction.label == 1) {
            ++positive;
            if (classification == 1) ++true_positive;
        } else {
            ++negative;
            if (classification == 0) ++true_negative;
        }
        const auto bounded = std::clamp(prediction.probability, 1.0e-7, 1.0 - 1.0e-7);
        const auto label = static_cast<double>(prediction.label);
        log_loss_sum -= label * std::log(bounded) + (1.0 - label) * std::log(1.0 - bounded);
        brier_sum += (prediction.probability - label) * (prediction.probability - label);
        const auto bucket = std::min<std::size_t>(
            static_cast<std::size_t>(prediction.probability * 10.0), 9U);
        ++bin_count[bucket];
        bin_probability[bucket] += prediction.probability;
        bin_label[bucket] += label;
        ranked.emplace_back(prediction.probability, prediction.label);
    }

    const auto count = static_cast<double>(predictions.size());
    result.accuracy = static_cast<double>(true_positive + true_negative) / count;
    result.balanced_accuracy = positive == 0 || negative == 0
        ? std::numeric_limits<double>::quiet_NaN()
        : 0.5 * (static_cast<double>(true_positive) / static_cast<double>(positive) +
                 static_cast<double>(true_negative) / static_cast<double>(negative));
    result.log_loss = log_loss_sum / count;
    result.brier_score = brier_sum / count;

    double calibration_error = 0.0;
    for (std::size_t bin = 0; bin < bin_count.size(); ++bin) {
        if (bin_count[bin] == 0) continue;
        const auto bin_size = static_cast<double>(bin_count[bin]);
        calibration_error += (bin_size / count) * std::abs(
            bin_probability[bin] / bin_size - bin_label[bin] / bin_size);
    }
    result.expected_calibration_error = calibration_error;

    std::ranges::sort(ranked, {}, &std::pair<double, int>::first);
    double positive_rank_sum = 0.0;
    std::size_t rank = 0;
    while (rank < ranked.size()) {
        auto tie_end = rank + 1;
        while (tie_end < ranked.size() && ranked[tie_end].first == ranked[rank].first) ++tie_end;
        const auto average_rank = (static_cast<double>(rank + 1) + static_cast<double>(tie_end)) / 2.0;
        for (auto index = rank; index < tie_end; ++index) {
            if (ranked[index].second == 1) positive_rank_sum += average_rank;
        }
        rank = tie_end;
    }
    result.roc_auc = positive == 0 || negative == 0
        ? std::numeric_limits<double>::quiet_NaN()
        : (positive_rank_sum - static_cast<double>(positive) * static_cast<double>(positive + 1U) / 2.0) /
            (static_cast<double>(positive) * static_cast<double>(negative));
    return result;
}

[[nodiscard]] std::vector<DailyBacktestResult> execute(
    const std::vector<ResearchPrediction>& predictions,
    const std::vector<ResearchPriceBar>& prices,
    const std::unordered_map<std::string, std::size_t>& price_index,
    const ResearchBacktestConfig& config,
    const std::vector<double>* forced_positions = nullptr) {
    if (predictions.empty()) return {};
    std::vector<std::size_t> prediction_price_indices;
    prediction_price_indices.reserve(predictions.size());
    for (const auto& prediction : predictions) {
        const auto found = price_index.find(prediction.date);
        if (found == price_index.end()) throw std::invalid_argument("prediction date is missing from price history: " + prediction.date);
        prediction_price_indices.push_back(found->second);
    }
    const auto first_price_index = prediction_price_indices.front();
    const auto last_price_index = prediction_price_indices.back();
    if (last_price_index + config.execution_delay_sessions >= prices.size()) {
        throw std::invalid_argument("price history does not cover the configured execution delay");
    }

    std::unordered_map<std::size_t, std::size_t> signal_at_execution_index;
    for (std::size_t index = 0; index < predictions.size(); ++index) {
        const auto execution_index = prediction_price_indices[index] + config.execution_delay_sessions;
        if (!signal_at_execution_index.emplace(execution_index, index).second) {
            throw std::invalid_argument("multiple prediction orders share one execution session");
        }
    }

    const auto final_price_index = last_price_index + config.execution_delay_sessions;
    const auto unit_cost = (config.fee_bps + config.half_spread_bps + config.slippage_bps) / 10000.0;
    double position = 0.0;
    double equity = 1.0;
    bool in_trade = false;
    double trade_factor = 1.0;
    std::vector<DailyBacktestResult> output;
    output.reserve(final_price_index - first_price_index + 1U);

    for (std::size_t day = first_price_index; day <= final_price_index; ++day) {
        const auto& bar = prices[day];
        const auto old_position = position;
        const auto overnight_return = day == 0 ? 0.0 : bar.open / prices[day - 1].close - 1.0;
        double target = position;
        int label = 0;
        double probability = 0.0;
        std::string fold = bar.date.substr(0, std::min<std::size_t>(7U, bar.date.size()));
        if (const auto signal = signal_at_execution_index.find(day); signal != signal_at_execution_index.end()) {
            const auto signal_index = signal->second;
            const auto& prediction = predictions[signal_index];
            label = prediction.label;
            probability = prediction.probability;
            fold = prediction.date.substr(0, std::min<std::size_t>(7U, prediction.date.size()));
            if (forced_positions == nullptr) {
                target = probability >= config.threshold ? config.maximum_long_exposure : 0.0;
            } else {
                target = (*forced_positions)[signal_index];
            }
        }

        const auto turnover = std::abs(target - old_position);
        const auto trading_cost = turnover * unit_cost;
        const auto intraday_return = bar.close / bar.open - 1.0;
        double gross_factor = 1.0;
        double cost = trading_cost;
        double net_factor = 1.0;
        double executed_turnover = turnover;
        bool trade_closed = false;
        double closed_trade_return = 0.0;
        if (config.liquidate_at_session_close) {
            const auto exit_cost = std::abs(target) * unit_cost;
            gross_factor = 1.0 + target * intraday_return;
            net_factor = gross_factor * (1.0 - trading_cost) * (1.0 - exit_cost);
            cost += exit_cost;
            executed_turnover += std::abs(target);
            trade_closed = target > 0.0;
            closed_trade_return = trade_closed ? net_factor - 1.0 : 0.0;
            position = 0.0;
        } else {
            gross_factor = (1.0 + old_position * overnight_return) * (1.0 + target * intraday_return);
            net_factor = gross_factor * (1.0 - trading_cost);
            if (!in_trade && target > 0.0) {
                in_trade = true;
                trade_factor = 1.0;
            }
            position = target;

            if (day == final_price_index && position != 0.0) {
                const auto liquidation_cost = std::abs(position) * unit_cost;
                net_factor *= (1.0 - liquidation_cost);
                cost += liquidation_cost;
                position = 0.0;
                executed_turnover += std::abs(target);
            }

            if (in_trade) trade_factor *= net_factor;
            trade_closed = in_trade && position == 0.0;
            closed_trade_return = trade_closed ? trade_factor - 1.0 : 0.0;
            if (trade_closed) {
                in_trade = false;
                trade_factor = 1.0;
            }
        }

        const auto gross_return = gross_factor - 1.0;
        const auto net_return = net_factor - 1.0;
        equity *= net_factor;
        output.push_back({bar.date, fold, label, probability, target, executed_turnover, gross_return, cost, net_return, equity,
            trade_closed, closed_trade_return});
    }
    return output;
}

[[nodiscard]] PerformanceStats performance_stats(const std::vector<DailyBacktestResult>& rows) {
    PerformanceStats result;
    result.sessions = rows.size();
    if (rows.empty()) return result;

    double sum = 0.0;
    double square_sum = 0.0;
    double downside_square_sum = 0.0;
    double winning_trade_returns = 0.0;
    double losing_trade_returns = 0.0;
    double turnover_sum = 0.0;
    double cost_sum = 0.0;
    std::size_t positive_days = 0;
    std::size_t winning_trades = 0;
    std::size_t closed_trades = 0;
    double peak = 1.0;
    double maximum_drawdown = 0.0;
    double equity = 1.0;
    for (const auto& row : rows) {
        sum += row.net_return;
        square_sum += row.net_return * row.net_return;
        if (row.net_return < 0.0) downside_square_sum += row.net_return * row.net_return;
        if (row.net_return > 0.0) ++positive_days;
        if (row.trade_closed) {
            ++closed_trades;
            if (row.closed_trade_return > 0.0) {
                ++winning_trades;
                winning_trade_returns += row.closed_trade_return;
            } else if (row.closed_trade_return < 0.0) {
                losing_trade_returns -= row.closed_trade_return;
            }
        }
        turnover_sum += row.turnover;
        cost_sum += row.cost_fraction;
        equity *= 1.0 + row.net_return;
        peak = std::max(peak, equity);
        if (peak > 0.0) maximum_drawdown = std::min(maximum_drawdown, equity / peak - 1.0);
    }

    const auto count = static_cast<double>(rows.size());
    const auto mean = sum / count;
    const auto variance = std::max(0.0, square_sum / count - mean * mean);
    const auto standard_deviation = std::sqrt(variance);
    const auto downside_deviation = std::sqrt(downside_square_sum / count);
    result.total_return = equity - 1.0;
    result.cagr = equity <= 0.0 ? std::numeric_limits<double>::quiet_NaN()
        : std::pow(equity, kAnnualization / count) - 1.0;
    result.sharpe = standard_deviation <= kEpsilon ? std::numeric_limits<double>::quiet_NaN()
        : mean / standard_deviation * std::sqrt(kAnnualization);
    result.sortino = downside_deviation <= kEpsilon ? std::numeric_limits<double>::quiet_NaN()
        : mean / downside_deviation * std::sqrt(kAnnualization);
    result.maximum_drawdown = maximum_drawdown;
    result.turnover = turnover_sum;
    result.average_daily_turnover = turnover_sum / count;
    result.hit_rate = closed_trades == 0U ? std::numeric_limits<double>::quiet_NaN()
        : static_cast<double>(winning_trades) / static_cast<double>(closed_trades);
    result.positive_session_rate = static_cast<double>(positive_days) / count;
    result.closed_trades = closed_trades;
    result.profit_factor = losing_trade_returns <= kEpsilon ? std::numeric_limits<double>::quiet_NaN()
        : winning_trade_returns / losing_trade_returns;
    result.transaction_cost_fraction = cost_sum;
    return result;
}

[[nodiscard]] std::uint64_t splitmix64(std::uint64_t& state) {
    auto value = (state += 0x9e3779b97f4a7c15ULL);
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}

[[nodiscard]] double sample_sharpe(const std::vector<double>& returns) {
    if (returns.empty()) return std::numeric_limits<double>::quiet_NaN();
    const auto count = static_cast<double>(returns.size());
    const auto mean = std::accumulate(returns.begin(), returns.end(), 0.0) / count;
    double squared_deviation = 0.0;
    for (const auto value : returns) {
        const auto difference = value - mean;
        squared_deviation += difference * difference;
    }
    const auto standard_deviation = std::sqrt(squared_deviation / count);
    return standard_deviation <= kEpsilon ? std::numeric_limits<double>::quiet_NaN()
        : mean / standard_deviation * std::sqrt(kAnnualization);
}

[[nodiscard]] double percentile(std::vector<double>& sorted_values, const double fraction) {
    if (sorted_values.empty()) return std::numeric_limits<double>::quiet_NaN();
    std::ranges::sort(sorted_values);
    const auto position = fraction * static_cast<double>(sorted_values.size() - 1U);
    const auto lower = static_cast<std::size_t>(std::floor(position));
    const auto upper = static_cast<std::size_t>(std::ceil(position));
    const auto interpolation = position - static_cast<double>(lower);
    return sorted_values[lower] * (1.0 - interpolation) + sorted_values[upper] * interpolation;
}

[[nodiscard]] DependenceAwareStats moving_block_bootstrap(
    const std::vector<DailyBacktestResult>& strategy,
    const std::vector<DailyBacktestResult>& baseline,
    const std::size_t requested_block_sessions,
    const std::size_t samples,
    const std::uint64_t seed) {
    if (strategy.size() != baseline.size() || strategy.empty()) {
        throw std::invalid_argument("strategy and baseline return series must be nonempty and aligned");
    }
    if (requested_block_sessions == 0U || samples == 0U || samples > 1000000U) {
        throw std::invalid_argument("bootstrap block length must be positive and samples must be in [1,1000000]");
    }

    DependenceAwareStats result;
    result.requested_block_sessions = requested_block_sessions;
    result.block_sessions = std::min(requested_block_sessions, strategy.size());
    result.requested_samples = samples;
    result.seed = seed;
    std::vector<double> strategy_returns;
    std::vector<double> excess_returns;
    strategy_returns.reserve(strategy.size());
    excess_returns.reserve(strategy.size());
    double observed_excess_sum = 0.0;
    for (std::size_t index = 0; index < strategy.size(); ++index) {
        strategy_returns.push_back(strategy[index].net_return);
        const auto excess = strategy[index].net_return - baseline[index].net_return;
        excess_returns.push_back(excess);
        observed_excess_sum += excess;
    }
    result.annualized_excess_return_point_estimate =
        observed_excess_sum / static_cast<double>(strategy.size()) * kAnnualization;

    std::vector<double> sharpe_samples;
    std::vector<double> excess_samples;
    sharpe_samples.reserve(samples);
    excess_samples.reserve(samples);
    std::vector<double> sampled_strategy;
    sampled_strategy.reserve(strategy.size());
    std::vector<double> sampled_excess;
    sampled_excess.reserve(strategy.size());
    auto random_state = seed;
    for (std::size_t sample = 0; sample < samples; ++sample) {
        sampled_strategy.clear();
        sampled_excess.clear();
        while (sampled_strategy.size() < strategy.size()) {
            const auto block_start = static_cast<std::size_t>(splitmix64(random_state) % strategy.size());
            for (std::size_t offset = 0; offset < result.block_sessions &&
                 sampled_strategy.size() < strategy.size(); ++offset) {
                const auto index = (block_start + offset) % strategy.size();
                sampled_strategy.push_back(strategy_returns[index]);
                sampled_excess.push_back(excess_returns[index]);
            }
        }
        const auto sharpe = sample_sharpe(sampled_strategy);
        if (std::isfinite(sharpe)) sharpe_samples.push_back(sharpe);
        const auto mean_excess = std::accumulate(sampled_excess.begin(), sampled_excess.end(), 0.0) /
            static_cast<double>(sampled_excess.size());
        excess_samples.push_back(mean_excess * kAnnualization);
    }
    result.finite_sharpe_samples = sharpe_samples.size();
    result.strategy_sharpe_ci_low = percentile(sharpe_samples, 0.025);
    result.strategy_sharpe_ci_high = percentile(sharpe_samples, 0.975);
    result.annualized_excess_return_ci_low = percentile(excess_samples, 0.025);
    result.annualized_excess_return_ci_high = percentile(excess_samples, 0.975);
    return result;
}

[[nodiscard]] std::string month_key(std::string_view date) {
    return std::string(date.substr(0, std::min<std::size_t>(7U, date.size())));
}

[[nodiscard]] std::vector<std::string> classify_volatility_regimes(
    const std::vector<ResearchPrediction>& predictions,
    const std::vector<ResearchPriceBar>& prices,
    const std::unordered_map<std::string, std::size_t>& price_index) {
    constexpr std::size_t kVolatilityWindow = 20U;
    constexpr std::size_t kMinimumPriorObservations = 60U;
    const auto unavailable = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> rolling_volatility(prices.size(), unavailable);
    for (std::size_t end = kVolatilityWindow; end < prices.size(); ++end) {
        std::array<double, kVolatilityWindow> returns{};
        double sum = 0.0;
        for (std::size_t offset = 0; offset < kVolatilityWindow; ++offset) {
            const auto return_index = end - kVolatilityWindow + 1U + offset;
            const auto daily_return = std::log(prices[return_index].close / prices[return_index - 1U].close);
            returns[offset] = daily_return;
            sum += daily_return;
        }
        const auto mean = sum / static_cast<double>(kVolatilityWindow);
        double squared_deviation = 0.0;
        for (const auto daily_return : returns) {
            const auto difference = daily_return - mean;
            squared_deviation += difference * difference;
        }
        rolling_volatility[end] = std::sqrt(squared_deviation / static_cast<double>(kVolatilityWindow)) *
            std::sqrt(kAnnualization);
    }

    std::vector<std::string> regimes;
    regimes.reserve(predictions.size());
    for (const auto& prediction : predictions) {
        const auto prediction_index = price_index.at(prediction.date);
        if (prediction_index == 0U) {
            regimes.emplace_back("warmup");
            continue;
        }
        const auto reference_index = prediction_index - 1U;
        if (!std::isfinite(rolling_volatility[reference_index]) ||
            reference_index < kVolatilityWindow + kMinimumPriorObservations) {
            regimes.emplace_back("warmup");
            continue;
        }
        std::vector<double> prior_volatility;
        prior_volatility.reserve(reference_index - kVolatilityWindow);
        for (std::size_t index = kVolatilityWindow; index < reference_index; ++index) {
            if (std::isfinite(rolling_volatility[index])) prior_volatility.push_back(rolling_volatility[index]);
        }
        if (prior_volatility.size() < kMinimumPriorObservations) {
            regimes.emplace_back("warmup");
            continue;
        }
        std::ranges::sort(prior_volatility);
        const auto middle = prior_volatility.size() / 2U;
        const auto median = prior_volatility.size() % 2U == 0U
            ? (prior_volatility[middle - 1U] + prior_volatility[middle]) / 2.0
            : prior_volatility[middle];
        regimes.emplace_back(rolling_volatility[reference_index] > median
            ? "high_volatility" : "low_volatility");
    }
    return regimes;
}

[[nodiscard]] std::vector<std::string> classify_macro_volatility_regimes(
    const std::vector<ResearchPrediction>& predictions,
    const std::vector<ResearchPriceBar>& prices,
    const std::unordered_map<std::string, std::size_t>& price_index,
    const std::vector<ResearchPriceBar>& macro_prices) {
    constexpr std::size_t kMinimumPriorObservations = 60U;
    std::unordered_map<std::string, std::size_t> macro_index;
    macro_index.reserve(macro_prices.size());
    for (std::size_t index = 0; index < macro_prices.size(); ++index) {
        macro_index.emplace(macro_prices[index].date, index);
    }

    std::vector<std::string> regimes;
    regimes.reserve(predictions.size());
    std::multiset<double> lower_half;
    std::multiset<double> upper_half;
    const auto add_prior_level = [&](const double level) {
        if (lower_half.empty() || level <= *lower_half.rbegin()) lower_half.insert(level);
        else upper_half.insert(level);
        if (lower_half.size() > upper_half.size() + 1U) {
            const auto transfer = *lower_half.rbegin();
            lower_half.erase(std::prev(lower_half.end()));
            upper_half.insert(transfer);
        } else if (upper_half.size() > lower_half.size()) {
            const auto transfer = *upper_half.begin();
            upper_half.erase(upper_half.begin());
            lower_half.insert(transfer);
        }
    };
    std::size_t macro_cursor = 0U;
    for (const auto& prediction : predictions) {
        const auto prediction_index = price_index.at(prediction.date);
        if (prediction_index == 0U) {
            regimes.emplace_back("warmup");
            continue;
        }
        const auto& as_of_date = prices[prediction_index - 1U].date;
        while (macro_cursor < macro_prices.size() && macro_prices[macro_cursor].date < as_of_date) {
            add_prior_level(macro_prices[macro_cursor].close);
            ++macro_cursor;
        }
        const auto current = macro_index.find(as_of_date);
        if (current == macro_index.end()) {
            regimes.emplace_back("unavailable");
            continue;
        }
        if (lower_half.size() + upper_half.size() < kMinimumPriorObservations) {
            regimes.emplace_back("warmup");
            continue;
        }
        const auto median = lower_half.size() == upper_half.size()
            ? (*lower_half.rbegin() + *upper_half.begin()) / 2.0
            : *lower_half.rbegin();
        regimes.emplace_back(macro_prices[current->second].close > median ? "high_vix" : "low_vix");
    }
    return regimes;
}

}  // namespace

ResearchBacktestReport run_research_backtest(
    const std::vector<ResearchPrediction>& predictions,
    const std::vector<ResearchPriceBar>& prices,
    const ResearchBacktestConfig& config,
    const std::vector<ResearchPriceBar>& macro_regime_prices) {
    if (predictions.empty() || prices.size() < 2U) throw std::invalid_argument("backtest inputs are empty or too short");
    const bool next_close_target = config.target_name == kSupportedNextCloseTarget;
    if ((config.target_name != kSupportedBacktestTarget && !next_close_target) ||
        config.execution_delay_sessions != 1U ||
        !config.liquidate_at_session_close) {
        throw std::invalid_argument(
            "this backtest requires target forward_return_1d_open_to_close_up or target_next_close_up, "
            "one-session execution delay, and same-session close liquidation");
    }
    if (!(config.threshold > 0.0 && config.threshold < 1.0) ||
        config.execution_delay_sessions == 0U || config.maximum_long_exposure < 0.0 ||
        config.maximum_long_exposure > 1.0 || !std::isfinite(config.maximum_long_exposure) ||
        !std::isfinite(config.fee_bps) || config.fee_bps < 0.0 ||
        !std::isfinite(config.half_spread_bps) || config.half_spread_bps < 0.0 ||
        !std::isfinite(config.slippage_bps) || config.slippage_bps < 0.0 ||
        config.fee_bps + config.half_spread_bps + config.slippage_bps >= 5000.0 ||
        config.bootstrap_block_sessions == 0U || config.bootstrap_samples == 0U ||
        config.bootstrap_samples > 1000000U) {
        throw std::invalid_argument("invalid research backtest configuration");
    }
    auto sensitivity_blocks = config.bootstrap_sensitivity_block_sessions;
    std::ranges::sort(sensitivity_blocks);
    if (std::ranges::any_of(sensitivity_blocks, [](const auto block) {
            return block == 0U || block > 1000000U;
        }) || std::ranges::adjacent_find(sensitivity_blocks) != sensitivity_blocks.end()) {
        throw std::invalid_argument("bootstrap sensitivity block lengths must be unique and in [1,1000000]");
    }

    std::unordered_map<std::string, std::size_t> price_index;
    price_index.reserve(prices.size());
    for (std::size_t index = 0; index < prices.size(); ++index) {
        const auto& bar = prices[index];
        if (bar.date.empty() || !std::isfinite(bar.open) || !std::isfinite(bar.close) ||
            bar.open <= 0.0 || bar.close <= 0.0 ||
            (index > 0U && prices[index - 1U].date >= bar.date) ||
            !price_index.emplace(bar.date, index).second) {
            throw std::invalid_argument("price bars must have unique, increasing dates and positive prices");
        }
    }
    for (std::size_t index = 0; index < macro_regime_prices.size(); ++index) {
        const auto& bar = macro_regime_prices[index];
        if (bar.date.empty() || !std::isfinite(bar.close) || bar.close <= 0.0 ||
            !std::isfinite(bar.open) || bar.open <= 0.0 ||
            (index > 0U && macro_regime_prices[index - 1U].date >= bar.date)) {
            throw std::invalid_argument("macro regime bars must have unique, increasing dates and positive prices");
        }
    }
    for (std::size_t index = 0; index < predictions.size(); ++index) {
        const auto& prediction = predictions[index];
        if (prediction.label != 0 && prediction.label != 1) throw std::invalid_argument("prediction labels must be binary");
        if (!std::isfinite(prediction.probability) || prediction.probability < 0.0 || prediction.probability > 1.0) {
            throw std::invalid_argument("prediction probability must be in [0,1]");
        }
        if ((index > 0U && predictions[index - 1U].date >= prediction.date) || !price_index.contains(prediction.date)) {
            throw std::invalid_argument("predictions must be unique, increasing, and join to market prices");
        }
        const auto execution_index = price_index.at(prediction.date) + 1U;
        if (execution_index >= prices.size()) {
            throw std::invalid_argument("price history does not cover the next-session open-to-close target");
        }
        const auto& execution_bar = prices[execution_index];
        const auto expected_label = next_close_target
            ? (execution_bar.close > prices[price_index.at(prediction.date)].close ? 1 : 0)
            : (execution_bar.close > execution_bar.open ? 1 : 0);
        if (prediction.label != expected_label) {
            throw std::invalid_argument(
                std::string("held-out label does not match the ") +
                (next_close_target ? "next-close direction" : "next-session open-to-close price outcome") +
                " for " + prediction.date);
        }
    }

    ResearchBacktestReport report;
    report.prediction_rows = predictions.size();
    report.first_prediction_date = predictions.front().date;
    report.last_prediction_date = predictions.back().date;
    report.classification = classification_stats(predictions, config.threshold);
    report.daily_results = execute(predictions, prices, price_index, config);
    report.strategy = performance_stats(report.daily_results);
    constexpr std::array<double, 4> cost_multipliers{0.5, 1.0, 1.5, 2.0};
    report.cost_sensitivity.reserve(cost_multipliers.size());
    for (const auto multiplier : cost_multipliers) {
        auto sensitivity_config = config;
        sensitivity_config.fee_bps *= multiplier;
        sensitivity_config.half_spread_bps *= multiplier;
        sensitivity_config.slippage_bps *= multiplier;
        const auto rows = execute(predictions, prices, price_index, sensitivity_config);
        report.cost_sensitivity.push_back({multiplier, sensitivity_config.fee_bps,
            sensitivity_config.half_spread_bps, sensitivity_config.slippage_bps, performance_stats(rows)});
    }

    std::vector<double> buy_hold_positions(predictions.size(), config.maximum_long_exposure);
    std::vector<double> momentum_positions;
    std::vector<double> moving_average_positions;
    momentum_positions.reserve(predictions.size());
    moving_average_positions.reserve(predictions.size());
    for (const auto& prediction : predictions) {
        const auto index = price_index.at(prediction.date);
        const auto momentum = index >= 20U && prices[index].close > prices[index - 20U].close;
        double moving_average_20 = 0.0;
        double moving_average_50 = 0.0;
        if (index >= 50U) {
            for (std::size_t step = index - 19U; step <= index; ++step) moving_average_20 += prices[step].close;
            for (std::size_t step = index - 49U; step <= index; ++step) moving_average_50 += prices[step].close;
            moving_average_20 /= 20.0;
            moving_average_50 /= 50.0;
        }
        momentum_positions.push_back(momentum ? config.maximum_long_exposure : 0.0);
        moving_average_positions.push_back(index >= 50U && moving_average_20 > moving_average_50
            ? config.maximum_long_exposure : 0.0);
    }
    auto buy_and_hold_config = config;
    buy_and_hold_config.liquidate_at_session_close = false;
    const auto buy_and_hold_rows = execute(predictions, prices, price_index, buy_and_hold_config, &buy_hold_positions);
    report.buy_and_hold = performance_stats(buy_and_hold_rows);
    report.dependence_aware = moving_block_bootstrap(
        report.daily_results, buy_and_hold_rows, config.bootstrap_block_sessions,
        config.bootstrap_samples, config.bootstrap_seed);
    report.block_length_sensitivity.reserve(sensitivity_blocks.size());
    for (const auto block_sessions : sensitivity_blocks) {
        report.block_length_sensitivity.push_back(moving_block_bootstrap(
            report.daily_results, buy_and_hold_rows, block_sessions,
            config.bootstrap_samples, config.bootstrap_seed));
    }
    report.momentum_20 = performance_stats(execute(predictions, prices, price_index, config, &momentum_positions));
    report.moving_average_20_50 = performance_stats(execute(predictions, prices, price_index, config, &moving_average_positions));

    const auto regimes = classify_volatility_regimes(predictions, prices, price_index);
    std::map<std::string, std::vector<ResearchPrediction>> predictions_by_regime;
    for (std::size_t index = 0; index < predictions.size(); ++index) {
        predictions_by_regime[regimes[index]].push_back(predictions[index]);
    }
    for (const auto& [regime, regime_predictions] : predictions_by_regime) {
        const auto all_rows = execute(regime_predictions, prices, price_index, config);
        std::unordered_map<std::size_t, bool> execution_sessions;
        execution_sessions.reserve(regime_predictions.size());
        for (const auto& prediction : regime_predictions) {
            execution_sessions.emplace(price_index.at(prediction.date) + config.execution_delay_sessions, true);
        }
        std::vector<DailyBacktestResult> regime_rows;
        regime_rows.reserve(regime_predictions.size());
        for (const auto& row : all_rows) {
            const auto found = price_index.find(row.date);
            if (found != price_index.end() && execution_sessions.contains(found->second)) regime_rows.push_back(row);
        }
        report.volatility_regimes.push_back({regime, classification_stats(regime_predictions, config.threshold),
                                             performance_stats(regime_rows)});
    }

    if (!macro_regime_prices.empty()) {
        const auto macro_regimes = classify_macro_volatility_regimes(
            predictions, prices, price_index, macro_regime_prices);
        std::map<std::string, std::vector<ResearchPrediction>> predictions_by_macro_regime;
        for (std::size_t index = 0; index < predictions.size(); ++index) {
            predictions_by_macro_regime[macro_regimes[index]].push_back(predictions[index]);
        }
        for (const auto& [regime, regime_predictions] : predictions_by_macro_regime) {
            const auto all_rows = execute(regime_predictions, prices, price_index, config);
            std::unordered_map<std::size_t, bool> execution_sessions;
            execution_sessions.reserve(regime_predictions.size());
            for (const auto& prediction : regime_predictions) {
                execution_sessions.emplace(price_index.at(prediction.date) + config.execution_delay_sessions, true);
            }
            std::vector<DailyBacktestResult> regime_rows;
            regime_rows.reserve(regime_predictions.size());
            for (const auto& row : all_rows) {
                const auto found = price_index.find(row.date);
                if (found != price_index.end() && execution_sessions.contains(found->second)) regime_rows.push_back(row);
            }
            report.macro_volatility_regimes.push_back({
                regime, classification_stats(regime_predictions, config.threshold), performance_stats(regime_rows)});
        }
    }

    std::map<std::string, std::vector<ResearchPrediction>> folds;
    for (const auto& prediction : predictions) folds[month_key(prediction.date)].push_back(prediction);
    for (const auto& [fold, fold_predictions] : folds) {
        const auto fold_rows = execute(fold_predictions, prices, price_index, config);
        report.monthly_folds.push_back({fold, classification_stats(fold_predictions, config.threshold), performance_stats(fold_rows)});
    }
    return report;
}

ResearchPortfolioBacktestReport run_research_portfolio_backtest(
    const std::vector<ResearchPortfolioPrediction>& predictions,
    const std::vector<ResearchPortfolioPriceBar>& prices,
    const ResearchPortfolioConfig& config) {
    if (predictions.empty() || prices.empty()) {
        throw std::invalid_argument("portfolio backtest inputs are empty");
    }
    if (config.target_name != kSupportedBacktestTarget || config.execution_delay_sessions != 1U) {
        throw std::invalid_argument(
            "portfolio backtest requires target forward_return_1d_open_to_close_up and one-session execution delay");
    }
    if (!(config.threshold > 0.0 && config.threshold < 1.0) ||
        config.maximum_sector_positions == 0U || config.maximum_sector_positions > 1000U ||
        !std::isfinite(config.maximum_portfolio_exposure) ||
        config.maximum_portfolio_exposure < 0.0 || config.maximum_portfolio_exposure > 1.0 ||
        !std::isfinite(config.maximum_sector_exposure) ||
        config.maximum_sector_exposure < 0.0 || config.maximum_sector_exposure > 1.0 ||
        !std::isfinite(config.fee_bps) || config.fee_bps < 0.0 ||
        !std::isfinite(config.half_spread_bps) || config.half_spread_bps < 0.0 ||
        !std::isfinite(config.slippage_bps) || config.slippage_bps < 0.0 ||
        config.fee_bps + config.half_spread_bps + config.slippage_bps >= 5000.0) {
        throw std::invalid_argument("invalid portfolio backtest configuration");
    }

    std::map<std::string, std::vector<ResearchPortfolioPriceBar>> bars_by_symbol;
    std::set<std::string> market_dates;
    for (const auto& bar : prices) {
        if (bar.symbol.empty() || bar.date.empty() || !std::isfinite(bar.open) ||
            !std::isfinite(bar.close) || bar.open <= 0.0 || bar.close <= 0.0) {
            throw std::invalid_argument("portfolio prices require symbols, dates, and positive finite prices");
        }
        bars_by_symbol[bar.symbol].push_back(bar);
        market_dates.insert(bar.date);
    }
    std::map<std::string, std::map<std::string, std::size_t>> bar_index_by_symbol;
    for (auto& [symbol, bars] : bars_by_symbol) {
        std::ranges::sort(bars, {}, &ResearchPortfolioPriceBar::date);
        auto& index = bar_index_by_symbol[symbol];
        for (std::size_t position = 0; position < bars.size(); ++position) {
            if (position > 0U && bars[position - 1U].date == bars[position].date) {
                throw std::invalid_argument("portfolio price bars must be unique by symbol and date");
            }
            index.emplace(bars[position].date, position);
        }
    }

    struct Candidate {
        std::string symbol;
        double probability{};
        double session_return{};
    };
    std::map<std::string, std::vector<Candidate>> candidates_by_execution_date;
    std::set<std::pair<std::string, std::string>> seen_predictions;
    std::set<std::string> prediction_symbols;
    std::vector<ResearchPrediction> classification_input;
    classification_input.reserve(predictions.size());
    auto first_prediction_date = predictions.front().date;
    auto last_prediction_date = predictions.front().date;

    for (const auto& prediction : predictions) {
        if (prediction.symbol.empty() || prediction.date.empty() ||
            (prediction.label != 0 && prediction.label != 1) ||
            !std::isfinite(prediction.probability) || prediction.probability < 0.0 ||
            prediction.probability > 1.0) {
            throw std::invalid_argument("portfolio predictions require a symbol, binary label, and probability in [0,1]");
        }
        if (!seen_predictions.emplace(prediction.symbol, prediction.date).second) {
            throw std::invalid_argument("portfolio predictions must be unique by symbol and date");
        }
        const auto symbol_bars = bars_by_symbol.find(prediction.symbol);
        const auto symbol_index = bar_index_by_symbol.find(prediction.symbol);
        if (symbol_bars == bars_by_symbol.end() || symbol_index == bar_index_by_symbol.end()) {
            throw std::invalid_argument("prediction symbol is missing from price history: " + prediction.symbol);
        }
        const auto prediction_bar = symbol_index->second.find(prediction.date);
        if (prediction_bar == symbol_index->second.end()) {
            throw std::invalid_argument("prediction date is missing from symbol price history: " + prediction.date);
        }
        const auto execution_index = prediction_bar->second + config.execution_delay_sessions;
        if (execution_index >= symbol_bars->second.size()) {
            throw std::invalid_argument("price history does not cover the next-session target for " + prediction.symbol);
        }
        const auto& execution_bar = symbol_bars->second[execution_index];
        const auto expected_label = execution_bar.close > execution_bar.open ? 1 : 0;
        if (prediction.label != expected_label) {
            throw std::invalid_argument(
                "held-out label does not match the next-session open-to-close price outcome for " +
                prediction.symbol + " on " + prediction.date);
        }
        candidates_by_execution_date[execution_bar.date].push_back({
            prediction.symbol, prediction.probability, execution_bar.close / execution_bar.open - 1.0});
        prediction_symbols.insert(prediction.symbol);
        first_prediction_date = std::min(first_prediction_date, prediction.date);
        last_prediction_date = std::max(last_prediction_date, prediction.date);
        classification_input.push_back({prediction.date, prediction.label, prediction.probability});
    }

    std::map<std::string, std::vector<ResearchPrediction>> predictions_by_fold;
    std::map<std::string, std::pair<std::string, std::string>> fold_execution_bounds;
    for (const auto& prediction : predictions) {
        const auto& symbol_bars = bars_by_symbol.at(prediction.symbol);
        const auto prediction_index = bar_index_by_symbol.at(prediction.symbol).at(prediction.date);
        const auto execution_date = symbol_bars[prediction_index + config.execution_delay_sessions].date;
        const auto fold = month_key(execution_date);
        predictions_by_fold[fold].push_back(
            {execution_date, prediction.label, prediction.probability});
        auto& bounds = fold_execution_bounds[fold];
        if (bounds.first.empty() || execution_date < bounds.first) bounds.first = execution_date;
        if (bounds.second.empty() || execution_date > bounds.second) bounds.second = execution_date;
    }

    std::string last_execution_date = candidates_by_execution_date.rbegin()->first;
    std::vector<ResearchPortfolioDailyResult> daily_results;
    std::vector<DailyBacktestResult> performance_input;
    double equity = 1.0;
    const auto unit_cost = (config.fee_bps + config.half_spread_bps + config.slippage_bps) / 10000.0;
    for (const auto& date : market_dates) {
        if (date < first_prediction_date || date > last_execution_date) continue;
        ResearchPortfolioDailyResult daily;
        daily.date = date;
        daily.fold = month_key(date);
        std::vector<Candidate> candidates;
        if (const auto found = candidates_by_execution_date.find(date);
            found != candidates_by_execution_date.end()) {
            candidates = found->second;
        }
        std::ranges::sort(candidates, [](const Candidate& left, const Candidate& right) {
            if (left.probability != right.probability) return left.probability > right.probability;
            return left.symbol < right.symbol;
        });
        std::erase_if(candidates, [&](const Candidate& candidate) {
            return candidate.probability < config.threshold;
        });
        if (candidates.size() > config.maximum_sector_positions) {
            candidates.resize(config.maximum_sector_positions);
        }

        double equal_weight = 0.0;
        if (!candidates.empty()) {
            equal_weight = std::min(config.maximum_sector_exposure,
                config.maximum_portfolio_exposure / static_cast<double>(candidates.size()));
        }
        double entry_exposure = 0.0;
        for (const auto& candidate : candidates) {
            daily.positions.push_back({candidate.symbol, candidate.probability, equal_weight});
            entry_exposure += equal_weight;
            daily.gross_return += equal_weight * candidate.session_return;
        }
        daily.active_sector_positions = daily.positions.size();
        daily.gross_exposure = entry_exposure;
        daily.turnover = 2.0 * entry_exposure;
        const auto entry_cost = entry_exposure * unit_cost;
        const auto exit_cost = entry_exposure * unit_cost;
        daily.cost_fraction = entry_cost + exit_cost;
        const auto net_factor = (1.0 + daily.gross_return) * (1.0 - entry_cost) * (1.0 - exit_cost);
        daily.net_return = net_factor - 1.0;
        equity *= net_factor;
        daily.equity = equity;
        daily_results.push_back(daily);
        performance_input.push_back({date, daily.fold, 0, 0.0, daily.gross_exposure,
            daily.turnover, daily.gross_return, daily.cost_fraction, daily.net_return, daily.equity,
            daily.gross_exposure > 0.0, daily.gross_exposure > 0.0 ? daily.net_return : 0.0});
    }

    ResearchPortfolioBacktestReport report;
    report.prediction_rows = predictions.size();
    report.sector_count = prediction_symbols.size();
    report.first_prediction_date = first_prediction_date;
    report.last_prediction_date = last_prediction_date;
    report.first_execution_date = candidates_by_execution_date.begin()->first;
    report.last_execution_date = last_execution_date;
    report.classification = classification_stats(classification_input, config.threshold);
    report.strategy = performance_stats(performance_input);
    report.daily_results = std::move(daily_results);
    std::map<std::string, std::vector<DailyBacktestResult>> daily_by_fold;
    for (const auto& row : performance_input) daily_by_fold[row.fold].push_back(row);
    for (const auto& [fold, fold_predictions] : predictions_by_fold) {
        const auto& bounds = fold_execution_bounds.at(fold);
        report.monthly_folds.push_back({fold, bounds.first, bounds.second,
            classification_stats(fold_predictions, config.threshold), performance_stats(daily_by_fold[fold])});
    }
    return report;
}

void write_research_portfolio_backtest_report(
    const std::filesystem::path& report_path,
    const std::filesystem::path& returns_path,
    const ResearchPortfolioConfig& config,
    const ResearchPortfolioBacktestReport& report,
    const std::vector<ResearchPortfolioSourceArtifact>& sources) {
    if (report_path.has_parent_path()) std::filesystem::create_directories(report_path.parent_path());
    if (returns_path.has_parent_path()) std::filesystem::create_directories(returns_path.parent_path());
    const auto number = [](const double value) {
        if (!std::isfinite(value)) return std::string("null");
        std::ostringstream output;
        output << std::setprecision(17) << value;
        return output.str();
    };
    const auto escape = [](std::string_view value) {
        std::string output;
        for (const auto character : value) {
            if (character == '"' || character == '\\') output.push_back('\\');
            if (character == '\n') { output += "\\n"; continue; }
            if (character == '\r') { output += "\\r"; continue; }
            output.push_back(character);
        }
        return output;
    };
    const auto write_classification = [&](std::ostream& output, const ClassificationStats& stats) {
        output << "{\"rows\":" << stats.rows << ",\"accuracy\":" << number(stats.accuracy)
               << ",\"balanced_accuracy\":" << number(stats.balanced_accuracy)
               << ",\"roc_auc\":" << number(stats.roc_auc) << ",\"log_loss\":" << number(stats.log_loss)
               << ",\"brier_score\":" << number(stats.brier_score)
               << ",\"expected_calibration_error_10_bins\":" << number(stats.expected_calibration_error) << '}';
    };
    const auto write_performance = [&](std::ostream& output, const PerformanceStats& stats) {
        output << "{\"sessions\":" << stats.sessions << ",\"total_return\":" << number(stats.total_return)
               << ",\"cagr\":" << number(stats.cagr) << ",\"sharpe\":" << number(stats.sharpe)
               << ",\"sortino\":" << number(stats.sortino) << ",\"maximum_drawdown\":" << number(stats.maximum_drawdown)
               << ",\"turnover\":" << number(stats.turnover)
               << ",\"average_daily_turnover\":" << number(stats.average_daily_turnover)
               << ",\"hit_rate\":" << number(stats.hit_rate)
               << ",\"positive_session_rate\":" << number(stats.positive_session_rate)
               << ",\"invested_portfolio_sessions\":" << stats.closed_trades
               << ",\"profit_factor\":" << number(stats.profit_factor)
               << ",\"transaction_cost_fraction\":" << number(stats.transaction_cost_fraction) << '}';
    };

    std::ofstream output(report_path);
    if (!output) throw std::runtime_error("cannot create portfolio report: " + report_path.string());
    output << std::setprecision(17);
    output << "{\n  \"status\": \"experimental_research_only\",\n"
           << "  \"target_name\": \"" << escape(config.target_name) << "\",\n"
           << "  \"target_alignment_verified\": true,\n"
           << "  \"execution_delay_sessions\": " << config.execution_delay_sessions << ",\n"
           << "  \"position_hold\": \"intraday_open_to_close\",\n"
           << "  \"probability_source\": \"" << (config.use_calibrated_probabilities ? "calibrated" : "raw") << "\",\n"
           << "  \"threshold\": " << number(config.threshold) << ",\n"
           << "  \"maximum_sector_positions\": " << config.maximum_sector_positions << ",\n"
           << "  \"maximum_portfolio_exposure\": " << number(config.maximum_portfolio_exposure) << ",\n"
           << "  \"maximum_sector_exposure\": " << number(config.maximum_sector_exposure) << ",\n"
           << "  \"fee_bps\": " << number(config.fee_bps) << ",\n"
           << "  \"half_spread_bps\": " << number(config.half_spread_bps) << ",\n"
           << "  \"slippage_bps\": " << number(config.slippage_bps) << ",\n"
           << "  \"prediction_rows\": " << report.prediction_rows << ",\n"
           << "  \"sector_count\": " << report.sector_count << ",\n"
           << "  \"first_prediction_date\": \"" << escape(report.first_prediction_date) << "\",\n"
           << "  \"last_prediction_date\": \"" << escape(report.last_prediction_date) << "\",\n"
           << "  \"first_execution_date\": \"" << escape(report.first_execution_date) << "\",\n"
           << "  \"last_execution_date\": \"" << escape(report.last_execution_date) << "\",\n"
           << "  \"classification\": ";
    write_classification(output, report.classification);
    output << ",\n  \"strategy\": ";
    write_performance(output, report.strategy);
    output << ",\n  \"metric_definitions\": {\"hit_rate\": \"profitable invested portfolio sessions / invested portfolio sessions\", "
              "\"profit_factor\": \"sum of positive net invested-session returns / absolute sum of negative net invested-session returns\", "
              "\"turnover\": \"sum of entry and same-session exit exposure\"},\n"
           << "  \"monthly_folds\": [";
    for (std::size_t index = 0; index < report.monthly_folds.size(); ++index) {
        const auto& fold = report.monthly_folds[index];
        if (index != 0U) output << ',';
        output << "\n    {\"fold\":\"" << escape(fold.fold)
               << "\",\"first_execution_date\":\"" << escape(fold.first_execution_date)
               << "\",\"last_execution_date\":\"" << escape(fold.last_execution_date)
               << "\",\"classification\":";
        write_classification(output, fold.classification);
        output << ",\"performance\":";
        write_performance(output, fold.performance);
        output << '}';
    }
    if (!report.monthly_folds.empty()) output << '\n' << "  ";
    output << "],\n  \"source_artifacts\": [";
    for (std::size_t index = 0; index < sources.size(); ++index) {
        const auto& source = sources[index];
        const auto prediction_hash = sha256_file(source.prediction_path);
        const auto price_hash = sha256_file(source.price_path);
        if (prediction_hash != source.prediction_sha256 || price_hash != source.price_sha256) {
            throw std::runtime_error("portfolio input changed after it was loaded: " + source.symbol);
        }
        if (index != 0U) output << ',';
        output << "\n    {\"symbol\":\"" << escape(source.symbol)
               << "\",\"predictions_path\":\"" << escape(source.prediction_path.string())
               << "\",\"predictions_sha256\":\"" << source.prediction_sha256
               << "\",\"prices_path\":\"" << escape(source.price_path.string())
               << "\",\"prices_sha256\":\"" << source.price_sha256 << "\"}";
    }
    if (!sources.empty()) output << '\n' << "  ";
    output << "]\n}\n";
    if (!output) throw std::runtime_error("failed writing portfolio report: " + report_path.string());

    std::ofstream returns(returns_path);
    if (!returns) throw std::runtime_error("cannot create portfolio returns file: " + returns_path.string());
    returns << "date,fold,active_sector_positions,gross_exposure,turnover,gross_return,cost_fraction,net_return,equity,positions\n";
    for (const auto& row : report.daily_results) {
        returns << row.date << ',' << row.fold << ',' << row.active_sector_positions << ','
                << number(row.gross_exposure) << ',' << number(row.turnover) << ','
                << number(row.gross_return) << ',' << number(row.cost_fraction) << ','
                << number(row.net_return) << ',' << number(row.equity) << ",\"";
        for (std::size_t index = 0; index < row.positions.size(); ++index) {
            if (index != 0U) returns << ';';
            const auto& position = row.positions[index];
            returns << position.symbol << ':' << number(position.probability) << ':' << number(position.exposure);
        }
        returns << "\"\n";
    }
    if (!returns) throw std::runtime_error("failed writing portfolio returns: " + returns_path.string());
}

void write_research_backtest_report(
    const std::filesystem::path& report_path,
    const std::filesystem::path& returns_path,
    const std::filesystem::path& prediction_path,
    const std::filesystem::path& price_path,
    const ResearchBacktestConfig& config,
    const ResearchBacktestReport& report,
    const std::filesystem::path& dataset_path,
    const std::filesystem::path& training_report_path,
    const std::filesystem::path& macro_regime_price_path) {
    if (report_path.has_parent_path()) std::filesystem::create_directories(report_path.parent_path());
    if (returns_path.has_parent_path()) std::filesystem::create_directories(returns_path.parent_path());
    std::string feature_limit = "embedding inclusion is not recorded; inspect the selected feature schema";
    if (!training_report_path.empty()) {
        std::ifstream training_report{training_report_path};
        if (!training_report) throw std::runtime_error("cannot read XGBoost training report: " + training_report_path.string());
        const std::string training_report_text{
            std::istreambuf_iterator<char>{training_report}, std::istreambuf_iterator<char>{}};
        if (training_report_text.find("\"embedding_features_included\": true") != std::string::npos) {
            feature_limit = "selected numeric feature schema includes aggregated pooled FinBERT embeddings";
        } else if (training_report_text.find("\"embedding_features_included\": false") != std::string::npos) {
            feature_limit = "pooled FinBERT embedding features are excluded from the selected numeric schema";
        } else {
            throw std::runtime_error("XGBoost training report does not record embedding feature inclusion");
        }
    }
    const auto number = [](double value) {
        if (!std::isfinite(value)) return std::string("null");
        return std::to_string(value);
    };
    const auto escape = [](std::string_view value) {
        std::string output;
        for (const auto character : value) {
            if (character == '"' || character == '\\') output.push_back('\\');
            if (character == '\n') { output += "\\n"; continue; }
            output.push_back(character);
        }
        return output;
    };
    const auto write_classification = [&](std::ostream& output, const ClassificationStats& value, std::string_view indent) {
        output << indent << "\"rows\": " << value.rows << ",\n"
               << indent << "\"accuracy\": " << number(value.accuracy) << ",\n"
               << indent << "\"balanced_accuracy\": " << number(value.balanced_accuracy) << ",\n"
               << indent << "\"roc_auc\": " << number(value.roc_auc) << ",\n"
               << indent << "\"log_loss\": " << number(value.log_loss) << ",\n"
               << indent << "\"brier_score\": " << number(value.brier_score) << ",\n"
               << indent << "\"expected_calibration_error_10_bins\": " << number(value.expected_calibration_error) << '\n';
    };
    const auto write_performance = [&](std::ostream& output, const PerformanceStats& value, std::string_view indent) {
        output << indent << "\"sessions\": " << value.sessions << ",\n"
               << indent << "\"total_return\": " << number(value.total_return) << ",\n"
               << indent << "\"cagr\": " << number(value.cagr) << ",\n"
               << indent << "\"sharpe\": " << number(value.sharpe) << ",\n"
               << indent << "\"sortino\": " << number(value.sortino) << ",\n"
               << indent << "\"maximum_drawdown\": " << number(value.maximum_drawdown) << ",\n"
               << indent << "\"turnover\": " << number(value.turnover) << ",\n"
               << indent << "\"average_daily_turnover\": " << number(value.average_daily_turnover) << ",\n"
               << indent << "\"hit_rate\": " << number(value.hit_rate) << ",\n"
               << indent << "\"positive_session_rate\": " << number(value.positive_session_rate) << ",\n"
               << indent << "\"closed_trades\": " << value.closed_trades << ",\n"
               << indent << "\"profit_factor\": " << number(value.profit_factor) << ",\n"
               << indent << "\"transaction_cost_fraction\": " << number(value.transaction_cost_fraction) << '\n';
    };
    std::vector<double> monthly_sharpes;
    std::size_t positive_sharpe_folds = 0;
    for (const auto& fold : report.monthly_folds) {
        if (!std::isfinite(fold.performance.sharpe)) continue;
        monthly_sharpes.push_back(fold.performance.sharpe);
        if (fold.performance.sharpe > 0.0) ++positive_sharpe_folds;
    }
    std::ranges::sort(monthly_sharpes);
    double monthly_sharpe_mean = std::numeric_limits<double>::quiet_NaN();
    double monthly_sharpe_stddev = std::numeric_limits<double>::quiet_NaN();
    double monthly_sharpe_median = std::numeric_limits<double>::quiet_NaN();
    double monthly_sharpe_ci_low = std::numeric_limits<double>::quiet_NaN();
    double monthly_sharpe_ci_high = std::numeric_limits<double>::quiet_NaN();
    if (!monthly_sharpes.empty()) {
        monthly_sharpe_mean = std::accumulate(monthly_sharpes.begin(), monthly_sharpes.end(), 0.0) /
            static_cast<double>(monthly_sharpes.size());
        const auto middle = monthly_sharpes.size() / 2U;
        monthly_sharpe_median = monthly_sharpes.size() % 2U == 0U
            ? (monthly_sharpes[middle - 1U] + monthly_sharpes[middle]) / 2.0
            : monthly_sharpes[middle];
        if (monthly_sharpes.size() > 1U) {
            double squared_deviation = 0.0;
            for (const auto sharpe : monthly_sharpes) {
                const auto difference = sharpe - monthly_sharpe_mean;
                squared_deviation += difference * difference;
            }
            monthly_sharpe_stddev = std::sqrt(squared_deviation /
                static_cast<double>(monthly_sharpes.size() - 1U));
            const auto standard_error = monthly_sharpe_stddev /
                std::sqrt(static_cast<double>(monthly_sharpes.size()));
            monthly_sharpe_ci_low = monthly_sharpe_mean - 1.96 * standard_error;
            monthly_sharpe_ci_high = monthly_sharpe_mean + 1.96 * standard_error;
        }
    }

    std::ofstream output(report_path);
    if (!output) throw std::runtime_error("cannot create backtest report: " + report_path.string());
    output << "{\n  \"protocol\": {\n"
           << "    \"predictions\": \"" << escape(prediction_path.string()) << "\",\n"
           << "    \"predictions_sha256\": \"" << sha256_file(prediction_path) << "\",\n"
           << "    \"prices\": \"" << escape(price_path.string()) << "\",\n"
           << "    \"prices_sha256\": \"" << sha256_file(price_path) << "\",\n"
           << "    \"macro_regime_proxy\": ";
    if (macro_regime_price_path.empty()) output << "null,\n";
    else output << "{\"symbol\": \"VIX\", \"path\": \"" << escape(macro_regime_price_path.string())
                << "\", \"sha256\": \"" << sha256_file(macro_regime_price_path) << "\"},\n";
    output << "    \"dataset\": ";
    if (dataset_path.empty()) output << "null,\n";
    else output << "{\"path\": \"" << escape(dataset_path.string()) << "\", \"sha256\": \""
                << sha256_file(dataset_path) << "\"},\n";
    auto dataset_manifest_path = dataset_path;
    dataset_manifest_path += ".manifest.json";
    output << "    \"dataset_manifest\": ";
    if (dataset_path.empty() || !std::filesystem::exists(dataset_manifest_path)) output << "null,\n";
    else output << "{\"path\": \"" << escape(dataset_manifest_path.string()) << "\", \"sha256\": \""
                << sha256_file(dataset_manifest_path) << "\"},\n";
    output << "    \"training_report\": ";
    if (training_report_path.empty()) output << "null,\n";
    else output << "{\"path\": \"" << escape(training_report_path.string()) << "\", \"sha256\": \""
                << sha256_file(training_report_path) << "\"},\n";
    output << "    \"model_type\": \"XGBoost\",\n"
           << "    \"probability_source\": \""
           << (config.use_calibrated_probabilities ? "fold-local calibrated" : "raw") << "\",\n"
           << "    \"calibration_status\": \"fold-local Platt fit on prior six-month validation windows; pooled held-out calibration is reported separately\",\n"
           << "    \"research_status\": \"experimental; not promoted\",\n"
           << "    \"target\": \"" << escape(config.target_name) << "\",\n"
           << "    \"target_definition\": \""
           << (config.target_name == kSupportedNextCloseTarget
                   ? "label is 1 iff close[t+1] exceeds close[t]"
                   : "label is 1 iff the next session close exceeds its open")
           << "; execution enters at next-session open and exits at that session close; strategy returns therefore use the open-to-close interval\",\n"
           << "    \"label_alignment_check\": \"every held-out label was recomputed from the selected target's market bars and required to match; execution return is recorded separately\",\n"
           << "    \"feature_limit\": \"" << escape(feature_limit) << "\",\n"
           << "    \"research_only\": true,\n"
           << "    \"strategy\": \"long-or-cash from "
           << (config.use_calibrated_probabilities ? "fold-local calibrated" : "raw")
           << (config.liquidate_at_session_close
                   ? " probability; enter at next-session open and liquidate at that session close"
                   : " probability; enter at next-session open and carry until the next signal" )
           << "\",\n"
           << "    \"annualization_sessions\": 252,\n"
           << "    \"classification_threshold\": " << number(config.threshold) << ",\n"
           << "    \"execution_delay_sessions\": " << config.execution_delay_sessions << ",\n"
           << "    \"maximum_long_exposure\": " << number(config.maximum_long_exposure) << ",\n"
           << "    \"fee_bps_per_unit_turnover\": " << number(config.fee_bps) << ",\n"
           << "    \"half_spread_bps_per_unit_turnover\": " << number(config.half_spread_bps) << ",\n"
           << "    \"slippage_bps_per_unit_turnover\": " << number(config.slippage_bps) << ",\n"
           << "    \"uncertainty_bootstrap\": {\"method\": \"circular moving block on aligned daily held-out returns\", \"requested_block_sessions\": "
           << config.bootstrap_block_sessions << ", \"samples\": " << config.bootstrap_samples
           << ", \"seed\": " << config.bootstrap_seed << ", \"sensitivity_block_sessions\": [";
    for (std::size_t index = 0; index < config.bootstrap_sensitivity_block_sessions.size(); ++index) {
        if (index > 0U) output << ", ";
        output << config.bootstrap_sensitivity_block_sessions[index];
    }
    output << "]},\n"
           << "    \"cost_status\": \"explicit research assumptions; not measured broker quotes\",\n"
           << "    \"profit_factor_definition\": \"sum of positive net closed-trade returns divided by the absolute sum of negative net closed-trade returns\",\n"
           << "    \"limitations\": \"strategy P&L and target horizon use the recorded definition; review the linked dataset manifest for news timestamp quality, point-in-time membership, and feature cutoff provenance\"\n"
           << "  },\n  \"out_of_sample\": {\n"
           << "    \"rows\": " << report.prediction_rows << ",\n"
           << "    \"start\": \"" << escape(report.first_prediction_date) << "\",\n"
           << "    \"end\": \"" << escape(report.last_prediction_date) << "\",\n"
           << "    \"classification\": {\n";
    write_classification(output, report.classification, "      ");
    output << "    },\n    \"strategy\": {\n";
    write_performance(output, report.strategy, "      ");
    output << "    },\n    \"baselines\": {\n      \"buy_and_hold\": {\n";
    write_performance(output, report.buy_and_hold, "        ");
    output << "      },\n      \"momentum_20\": {\n";
    write_performance(output, report.momentum_20, "        ");
    output << "      },\n      \"moving_average_20_50\": {\n";
    write_performance(output, report.moving_average_20_50, "        ");
    output << "      }\n    },\n    \"cost_sensitivity\": {\n"
           << "      \"method\": \"uniform multiplier applied to fee, half-spread, and slippage assumptions\",\n"
           << "      \"scenarios\": [\n";
    for (std::size_t index = 0; index < report.cost_sensitivity.size(); ++index) {
        const auto& scenario = report.cost_sensitivity[index];
        output << "        {\n"
               << "          \"cost_multiplier\": " << number(scenario.cost_multiplier) << ",\n"
               << "          \"fee_bps_per_unit_turnover\": " << number(scenario.fee_bps) << ",\n"
               << "          \"half_spread_bps_per_unit_turnover\": " << number(scenario.half_spread_bps) << ",\n"
               << "          \"slippage_bps_per_unit_turnover\": " << number(scenario.slippage_bps) << ",\n"
               << "          \"strategy\": {\n";
        write_performance(output, scenario.performance, "            ");
        output << "          }\n        }" << (index + 1U == report.cost_sensitivity.size() ? "\n" : ",\n");
    }
    output << "      ]\n    },\n    \"volatility_regimes\": {\n"
           << "      \"method\": \"20-session annualized close-to-close log-return volatility as of the prior session close, split against its expanding historical median; requires 60 prior volatility estimates\",\n"
           << "      \"scope\": \"ETF-local volatility proxy; not an independent broad-market or macro regime label\",\n"
           << "      \"performance_scope\": \"only held-out execution sessions assigned to each regime are included\",\n"
           << "      \"groups\": [\n";
    for (std::size_t index = 0; index < report.volatility_regimes.size(); ++index) {
        const auto& regime = report.volatility_regimes[index];
        output << "        {\n"
               << "          \"regime\": \"" << escape(regime.regime) << "\",\n"
               << "          \"classification\": {\n";
        write_classification(output, regime.classification, "            ");
        output << "          },\n          \"strategy\": {\n";
        write_performance(output, regime.performance, "            ");
        output << "          }\n        }" << (index + 1U == report.volatility_regimes.size() ? "\n" : ",\n");
    }
    output << "      ]\n    },\n";
    if (report.macro_volatility_regimes.empty()) {
        output << "    \"macro_volatility_regimes\": null,\n";
    } else {
        output << "    \"macro_volatility_regimes\": {\n"
               << "      \"method\": \"VIX close on the preceding ETF session versus the expanding median of earlier VIX closes; requires 60 prior observations\",\n"
               << "      \"performance_scope\": \"only held-out execution sessions assigned to each regime are included\",\n"
               << "      \"groups\": [\n";
        for (std::size_t index = 0; index < report.macro_volatility_regimes.size(); ++index) {
            const auto& regime = report.macro_volatility_regimes[index];
            output << "        {\n"
                   << "          \"regime\": \"" << escape(regime.regime) << "\",\n"
                   << "          \"classification\": {\n";
            write_classification(output, regime.classification, "            ");
            output << "          },\n          \"strategy\": {\n";
            write_performance(output, regime.performance, "            ");
            output << "          }\n        }"
                   << (index + 1U == report.macro_volatility_regimes.size() ? "\n" : ",\n");
        }
        output << "      ]\n    },\n";
    }
    output << "    \"monthly_folds\": [\n";
    for (std::size_t index = 0; index < report.monthly_folds.size(); ++index) {
        const auto& fold = report.monthly_folds[index];
        output << "      {\n        \"period\": \"" << escape(fold.fold) << "\",\n        \"classification\": {\n";
        write_classification(output, fold.classification, "          ");
        output << "        },\n        \"strategy\": {\n";
        write_performance(output, fold.performance, "          ");
        output << "        }\n      }" << (index + 1U == report.monthly_folds.size() ? "\n" : ",\n");
    }
    output << "    ]\n  },\n  \"monthly_fold_sharpe_summary\": {\n"
           << "    \"folds_total\": " << report.monthly_folds.size() << ",\n"
           << "    \"finite_sharpe_folds\": " << monthly_sharpes.size() << ",\n"
           << "    \"positive_sharpe_folds\": " << positive_sharpe_folds << ",\n"
           << "    \"mean_monthly_sharpe\": " << number(monthly_sharpe_mean) << ",\n"
           << "    \"median_monthly_sharpe\": " << number(monthly_sharpe_median) << ",\n"
           << "    \"sample_standard_deviation\": " << number(monthly_sharpe_stddev) << ",\n"
           << "    \"naive_95_percent_interval_for_mean\": ["
           << number(monthly_sharpe_ci_low) << ", " << number(monthly_sharpe_ci_high) << "],\n"
           << "    \"interval_assumption\": \"normal interval treating monthly folds as independent; descriptive only\"\n"
           << "  },\n  \"dependence_aware_uncertainty\": {\n"
           << "    \"method\": \"circular moving block bootstrap over aligned daily out-of-sample net returns\",\n"
           << "    \"block_sessions\": " << report.dependence_aware.block_sessions << ",\n"
           << "    \"requested_block_sessions\": " << report.dependence_aware.requested_block_sessions << ",\n"
           << "    \"requested_samples\": " << report.dependence_aware.requested_samples << ",\n"
           << "    \"finite_sharpe_samples\": " << report.dependence_aware.finite_sharpe_samples << ",\n"
           << "    \"seed\": " << report.dependence_aware.seed << ",\n"
           << "    \"strategy_annualized_sharpe_95_percentile_interval\": ["
           << number(report.dependence_aware.strategy_sharpe_ci_low) << ", "
           << number(report.dependence_aware.strategy_sharpe_ci_high) << "],\n"
           << "    \"annualized_arithmetic_excess_return_vs_buy_and_hold_point_estimate\": "
           << number(report.dependence_aware.annualized_excess_return_point_estimate) << ",\n"
           << "    \"annualized_arithmetic_excess_return_vs_buy_and_hold_95_percentile_interval\": ["
           << number(report.dependence_aware.annualized_excess_return_ci_low) << ", "
           << number(report.dependence_aware.annualized_excess_return_ci_high) << "],\n"
           << "    \"block_length_sensitivity\": [\n";
    for (std::size_t index = 0; index < report.block_length_sensitivity.size(); ++index) {
        const auto& sensitivity = report.block_length_sensitivity[index];
        output << "      {\"requested_block_sessions\": " << sensitivity.requested_block_sessions
               << ", \"applied_block_sessions\": " << sensitivity.block_sessions
               << ", \"samples\": " << sensitivity.requested_samples
               << ", \"finite_sharpe_samples\": " << sensitivity.finite_sharpe_samples
               << ", \"seed\": " << sensitivity.seed
               << ", \"strategy_annualized_sharpe_95_percentile_interval\": ["
               << number(sensitivity.strategy_sharpe_ci_low) << ", "
               << number(sensitivity.strategy_sharpe_ci_high)
               << "], \"annualized_excess_return_vs_buy_and_hold_95_percentile_interval\": ["
               << number(sensitivity.annualized_excess_return_ci_low) << ", "
               << number(sensitivity.annualized_excess_return_ci_high) << "]}"
               << (index + 1U == report.block_length_sensitivity.size() ? "\n" : ",\n");
    }
    output << "    ],\n"
           << "    \"limitations\": \"intervals are conditional on this held-out return series, block length, strategy, and cost assumptions; they do not account for model-selection uncertainty\"\n"
           << "  }\n}\n";

    std::ofstream returns(returns_path);
    if (!returns) throw std::runtime_error("cannot create backtest returns file: " + returns_path.string());
    returns << "date,fold,label,probability,position,turnover,gross_return,cost_fraction,net_return,equity,trade_closed,closed_trade_return\n";
    for (const auto& row : report.daily_results) {
        returns << row.date << ',' << row.fold << ',' << row.label << ',' << number(row.probability) << ','
                << number(row.position) << ',' << number(row.turnover) << ',' << number(row.gross_return) << ','
                << number(row.cost_fraction) << ',' << number(row.net_return) << ',' << number(row.equity) << ','
                << (row.trade_closed ? "true" : "false") << ',' << number(row.closed_trade_return) << '\n';
    }
}

}  // namespace arrakis::model
