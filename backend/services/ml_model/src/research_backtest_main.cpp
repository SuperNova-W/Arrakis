#include "arrakis/model/research_backtest.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
using arrakis::model::ResearchBacktestConfig;
using arrakis::model::ResearchPrediction;
using arrakis::model::ResearchPriceBar;

[[nodiscard]] std::vector<std::string> csv_row(std::string_view line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t index = 0; index < line.size(); ++index) {
        const auto character = line[index];
        if (character == '"') {
            if (quoted && index + 1U < line.size() && line[index + 1U] == '"') {
                field.push_back('"');
                ++index;
            } else {
                quoted = !quoted;
            }
        } else if (character == ',' && !quoted) {
            fields.push_back(std::move(field));
            field.clear();
        } else {
            field.push_back(character);
        }
    }
    if (quoted) throw std::runtime_error("unterminated quote in CSV row");
    fields.push_back(std::move(field));
    return fields;
}

[[nodiscard]] std::unordered_map<std::string, std::size_t> header_map(
    const std::vector<std::string>& fields) {
    std::unordered_map<std::string, std::size_t> result;
    for (std::size_t index = 0; index < fields.size(); ++index) result.emplace(fields[index], index);
    return result;
}

[[nodiscard]] std::size_t column(
    const std::unordered_map<std::string, std::size_t>& header, std::string_view name) {
    const auto found = header.find(std::string(name));
    if (found == header.end()) throw std::runtime_error("CSV is missing required column: " + std::string(name));
    return found->second;
}

[[nodiscard]] std::string date_from_epoch_seconds(std::int64_t timestamp) {
    const auto point = std::chrono::sys_seconds{std::chrono::seconds{timestamp}};
    const std::chrono::year_month_day calendar_date{std::chrono::floor<std::chrono::days>(point)};
    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << static_cast<int>(calendar_date.year()) << '-'
           << std::setw(2) << static_cast<unsigned>(calendar_date.month()) << '-'
           << std::setw(2) << static_cast<unsigned>(calendar_date.day());
    return output.str();
}

[[nodiscard]] std::vector<ResearchPriceBar> load_prices(
    const std::filesystem::path& path, const std::string_view requested_symbol = "XLK") {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open price history: " + path.string());
    std::string line;
    if (!std::getline(input, line)) throw std::runtime_error("price history is empty");
    const auto header = header_map(csv_row(line));
    const auto symbol_column = header.find("symbol");
    const auto timestamp_column = column(header, "timestamp_utc");
    const auto open_column = column(header, "open");
    const auto close_column = column(header, "close");

    std::vector<ResearchPriceBar> prices;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        if (symbol_column != header.end() && fields.at(symbol_column->second) != requested_symbol) continue;
        const auto timestamp = std::stoll(fields.at(timestamp_column));
        prices.push_back({date_from_epoch_seconds(timestamp), std::stod(fields.at(open_column)),
                          std::stod(fields.at(close_column))});
    }
    std::ranges::sort(prices, {}, &ResearchPriceBar::date);
    return prices;
}

[[nodiscard]] std::vector<ResearchPriceBar> load_vix_levels(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open VIX history: " + path.string());
    std::string line;
    if (!std::getline(input, line)) throw std::runtime_error("VIX history is empty");
    const auto header = header_map(csv_row(line));
    const auto date_column = column(header, "observation_date");
    const auto level_column = column(header, "VIXCLS");
    std::vector<ResearchPriceBar> levels;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        if (fields.at(level_column).empty()) continue;
        const auto level = std::stod(fields.at(level_column));
        levels.push_back({fields.at(date_column), level, level});
    }
    std::ranges::sort(levels, {}, &ResearchPriceBar::date);
    return levels;
}

[[nodiscard]] std::vector<ResearchPrediction> load_predictions(
    const std::filesystem::path& path, const bool use_calibrated_probabilities) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open OOS predictions: " + path.string());
    std::string line;
    if (!std::getline(input, line)) throw std::runtime_error("OOS predictions are empty");
    const auto header = header_map(csv_row(line));
    const auto date_column = column(header, "date");
    const auto label_column = column(header, "label");
    const auto requested_column = use_calibrated_probabilities
        ? std::string_view{"calibrated_probability_positive_label"}
        : std::string_view{"probability_positive_label"};
    if (use_calibrated_probabilities && !header.contains(std::string(requested_column))) {
        throw std::runtime_error("OOS predictions do not contain calibrated probabilities; use --probability-source raw");
    }
    const auto probability_column = column(header, requested_column);

    std::vector<ResearchPrediction> predictions;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        predictions.push_back({fields.at(date_column), std::stoi(fields.at(label_column)),
                                std::stod(fields.at(probability_column))});
    }
    std::ranges::sort(predictions, {}, &ResearchPrediction::date);
    return predictions;
}

[[nodiscard]] double parse_double(std::string_view value, std::string_view option) {
    const auto parsed = std::stod(std::string(value));
    if (!std::isfinite(parsed)) throw std::invalid_argument(std::string(option) + " must be finite");
    return parsed;
}

[[nodiscard]] std::vector<std::size_t> parse_size_list(
    const std::string_view value, const std::string_view option) {
    if (value.empty()) {
        throw std::invalid_argument(std::string(option) + " must be a comma-separated list of positive integers");
    }
    std::vector<std::size_t> parsed_values;
    std::stringstream input{std::string(value)};
    std::string field;
    while (std::getline(input, field, ',')) {
        if (field.empty()) throw std::invalid_argument(std::string(option) + " must be a comma-separated list of positive integers");
        std::size_t consumed = 0;
        const auto parsed = std::stoull(field, &consumed);
        if (consumed != field.size() || parsed == 0U) {
            throw std::invalid_argument(std::string(option) + " must be a comma-separated list of positive integers");
        }
        parsed_values.push_back(static_cast<std::size_t>(parsed));
    }
    if (parsed_values.empty() || value.back() == ',') {
        throw std::invalid_argument(std::string(option) + " must be a comma-separated list of positive integers");
    }
    return parsed_values;
}

void usage() {
    std::cout << "Usage: arrakis-research-backtest --predictions FILE --prices FILE --output FILE [options]\n"
                 "Options:\n"
                 "  --symbol ETF (default XLK)\n"
                 "  --dataset FILE --training-report FILE\n"
                 "  --returns-output FILE\n"
                 "  --threshold P\n"
                 "  --fee-bps N --half-spread-bps N --slippage-bps N\n"
                 "  --execution-delay-sessions N --maximum-long-exposure N\n"
                 "  --bootstrap-block-sessions N --bootstrap-samples N --bootstrap-seed N\n"
                 "  --bootstrap-sensitivity-block-sessions N,N,... (default 5,10,20,40)\n"
                 "  --macro-regime-prices FILE (optional; VIX close series for broad-market volatility strata)\n"
                 "  --probability-source calibrated|raw\n"
                 "  --target-name forward_return_1d_open_to_close_up or target_next_close_up (required)\n"
                 "  --position-hold intraday (required; execution return is next-open to next-close)\n"
                 "The input predictions must be chronological held-out XGBoost probabilities.\n";
}
}

int main(int argc, char** argv) {
    try {
        std::filesystem::path predictions_path;
        std::filesystem::path prices_path;
        std::filesystem::path output_path;
        std::filesystem::path returns_path;
        std::filesystem::path dataset_path;
        std::filesystem::path training_report_path;
        std::filesystem::path macro_regime_prices_path;
        std::string symbol{"XLK"};
        ResearchBacktestConfig config;
        for (int index = 1; index < argc; ++index) {
            const std::string_view option(argv[index]);
            const auto value = [&]() -> std::string_view {
                if (index + 1 >= argc) throw std::invalid_argument("missing value after " + std::string(option));
                return argv[++index];
            };
            if (option == "--help" || option == "-h") { usage(); return 0; }
            else if (option == "--symbol") symbol = value();
            else if (option == "--predictions") predictions_path = value();
            else if (option == "--prices") prices_path = value();
            else if (option == "--output") output_path = value();
            else if (option == "--dataset") dataset_path = value();
            else if (option == "--training-report") training_report_path = value();
            else if (option == "--macro-regime-prices") macro_regime_prices_path = value();
            else if (option == "--target-name") config.target_name = value();
            else if (option == "--returns-output") returns_path = value();
            else if (option == "--threshold") config.threshold = parse_double(value(), option);
            else if (option == "--probability-source") {
                const auto source = value();
                if (source == "calibrated") config.use_calibrated_probabilities = true;
                else if (source == "raw") config.use_calibrated_probabilities = false;
                else throw std::invalid_argument("--probability-source must be calibrated or raw");
            }
            else if (option == "--fee-bps") config.fee_bps = parse_double(value(), option);
            else if (option == "--half-spread-bps") config.half_spread_bps = parse_double(value(), option);
            else if (option == "--slippage-bps") config.slippage_bps = parse_double(value(), option);
            else if (option == "--execution-delay-sessions") config.execution_delay_sessions = static_cast<std::size_t>(std::stoull(std::string(value())));
            else if (option == "--maximum-long-exposure") config.maximum_long_exposure = parse_double(value(), option);
            else if (option == "--bootstrap-block-sessions") config.bootstrap_block_sessions = static_cast<std::size_t>(std::stoull(std::string(value())));
            else if (option == "--bootstrap-samples") config.bootstrap_samples = static_cast<std::size_t>(std::stoull(std::string(value())));
            else if (option == "--bootstrap-seed") config.bootstrap_seed = std::stoull(std::string(value()));
            else if (option == "--bootstrap-sensitivity-block-sessions") {
                config.bootstrap_sensitivity_block_sessions = parse_size_list(value(), option);
            }
            else if (option == "--position-hold") {
                const auto hold = value();
                if (hold == "intraday") config.liquidate_at_session_close = true;
                else if (hold == "overnight") config.liquidate_at_session_close = false;
                else throw std::invalid_argument("--position-hold must be intraday");
            }
            else throw std::invalid_argument("unknown option: " + std::string(option));
        }
        if (predictions_path.empty() || prices_path.empty() || output_path.empty()) {
            usage();
            throw std::invalid_argument("predictions, prices, and output paths are required");
        }
        if (config.target_name.empty()) {
            throw std::invalid_argument("--target-name is required; the evaluator will verify it against held-out price bars");
        }
        if (returns_path.empty()) returns_path = output_path.string() + ".returns.csv";
        const auto predictions = load_predictions(predictions_path, config.use_calibrated_probabilities);
        const auto prices = load_prices(prices_path, symbol);
        const auto macro_regime_prices = macro_regime_prices_path.empty()
            ? std::vector<ResearchPriceBar>{}
            : load_vix_levels(macro_regime_prices_path);
        const auto report = arrakis::model::run_research_backtest(
            predictions, prices, config, macro_regime_prices);
        arrakis::model::write_research_backtest_report(
            output_path, returns_path, predictions_path, prices_path, config, report,
            dataset_path, training_report_path, macro_regime_prices_path);
        std::cout << "OOS rows: " << report.prediction_rows << "\n"
                  << "Monthly folds: " << report.monthly_folds.size() << "\n"
                  << "After-cost Sharpe: " << report.strategy.sharpe << "\n"
                  << "Block-bootstrap Sharpe 95% interval: ["
                  << report.dependence_aware.strategy_sharpe_ci_low << ", "
                  << report.dependence_aware.strategy_sharpe_ci_high << "]\n"
                  << "After-cost CAGR: " << report.strategy.cagr << "\n"
                  << "Report: " << output_path << "\n"
                  << "Daily returns: " << returns_path << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-research-backtest: " << error.what() << '\n';
        return 1;
    }
}
