#include "arrakis/model/research_backtest.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
using arrakis::model::ResearchPortfolioBacktestReport;
using arrakis::model::ResearchPortfolioConfig;
using arrakis::model::ResearchPortfolioPrediction;
using arrakis::model::ResearchPortfolioPriceBar;
using arrakis::model::ResearchPortfolioSourceArtifact;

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

[[nodiscard]] std::string date_from_epoch_seconds(const std::int64_t timestamp) {
    const auto point = std::chrono::sys_seconds{std::chrono::seconds{timestamp}};
    const std::chrono::year_month_day calendar_date{std::chrono::floor<std::chrono::days>(point)};
    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << static_cast<int>(calendar_date.year()) << '-'
           << std::setw(2) << static_cast<unsigned>(calendar_date.month()) << '-'
           << std::setw(2) << static_cast<unsigned>(calendar_date.day());
    return output.str();
}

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

[[nodiscard]] std::set<std::string> load_sector_universe(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open ETF universe: " + path.string());
    const std::string contents{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    const auto start = contents.find("\"sector_etfs\"");
    const auto end = contents.find("\"context_etfs\"");
    if (start == std::string::npos || end == std::string::npos || end <= start) {
        throw std::runtime_error("ETF universe is missing sector_etfs or context_etfs");
    }
    std::set<std::string> symbols;
    auto cursor = start;
    while ((cursor = contents.find("\"symbol\"", cursor)) != std::string::npos && cursor < end) {
        const auto colon = contents.find(':', cursor + 8U);
        const auto quote_start = colon == std::string::npos ? colon : contents.find('"', colon + 1U);
        const auto quote_end = quote_start == std::string::npos ? quote_start : contents.find('"', quote_start + 1U);
        if (colon == std::string::npos || quote_start == std::string::npos || quote_end == std::string::npos || quote_end > end) {
            throw std::runtime_error("invalid symbol entry in ETF universe");
        }
        symbols.insert(contents.substr(quote_start + 1U, quote_end - quote_start - 1U));
        cursor = quote_end + 1U;
    }
    if (symbols.empty()) throw std::runtime_error("ETF universe contains no sector symbols");
    return symbols;
}

[[nodiscard]] std::vector<ResearchPortfolioPrediction> load_predictions(
    const std::filesystem::path& path, const std::string& symbol, const bool use_calibrated) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open OOS predictions: " + path.string());
    std::string line;
    if (!std::getline(input, line)) throw std::runtime_error("OOS predictions are empty: " + path.string());
    const auto header = header_map(csv_row(line));
    const auto date_column = column(header, "date");
    const auto label_column = column(header, "label");
    const auto probability_column = column(header, use_calibrated
        ? "calibrated_probability_positive_label" : "probability_positive_label");
    std::vector<ResearchPortfolioPrediction> predictions;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        predictions.push_back({symbol, fields.at(date_column), std::stoi(fields.at(label_column)),
                                std::stod(fields.at(probability_column))});
    }
    return predictions;
}

[[nodiscard]] std::vector<ResearchPortfolioPriceBar> load_prices(
    const std::filesystem::path& path, const std::string& symbol) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open price history: " + path.string());
    std::string line;
    if (!std::getline(input, line)) throw std::runtime_error("price history is empty: " + path.string());
    const auto header = header_map(csv_row(line));
    const auto symbol_column = column(header, "symbol");
    const auto timestamp_column = column(header, "timestamp_utc");
    const auto open_column = column(header, "open");
    const auto close_column = column(header, "close");
    std::vector<ResearchPortfolioPriceBar> prices;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        if (fields.at(symbol_column) != symbol) continue;
        const auto timestamp = std::stoll(fields.at(timestamp_column));
        prices.push_back({symbol, date_from_epoch_seconds(timestamp), std::stod(fields.at(open_column)),
                          std::stod(fields.at(close_column))});
    }
    if (prices.empty()) throw std::runtime_error("price file contains no rows for " + symbol + ": " + path.string());
    return prices;
}

[[nodiscard]] double parse_double(const std::string_view value, const std::string_view option) {
    const auto parsed = std::stod(std::string(value));
    if (!std::isfinite(parsed)) throw std::invalid_argument(std::string(option) + " must be finite");
    return parsed;
}

void usage() {
    std::cout << "Usage: arrakis-research-portfolio-backtest --predictions SYMBOL=FILE [--predictions SYMBOL=FILE ...] "
                 "--output FILE --target-name forward_return_1d_open_to_close_up [options]\n"
                 "Options:\n"
                 "  --prices-dir DIR (default data/history)\n"
                 "  --universe FILE (default config/etf_universe.json)\n"
                 "  --returns-output FILE (default <output>.returns.csv)\n"
                 "  --probability-source calibrated|raw (default calibrated)\n"
                 "  --threshold P --maximum-sector-positions N\n"
                 "  --maximum-portfolio-exposure N --maximum-sector-exposure N\n"
                 "  --fee-bps N --half-spread-bps N --slippage-bps N\n"
                 "Predictions must be chronological held-out XGBoost probabilities with verified labels.\n";
}
}  // namespace

int main(int argc, char** argv) {
    try {
        std::map<std::string, std::filesystem::path> prediction_paths;
        std::filesystem::path prices_dir{"data/history"};
        std::filesystem::path universe_path{"config/etf_universe.json"};
        std::filesystem::path output_path;
        std::filesystem::path returns_path;
        ResearchPortfolioConfig config;
        for (int index = 1; index < argc; ++index) {
            const std::string_view option(argv[index]);
            const auto value = [&]() -> std::string_view {
                if (index + 1 >= argc) throw std::invalid_argument("missing value after " + std::string(option));
                return argv[++index];
            };
            if (option == "--help" || option == "-h") { usage(); return 0; }
            if (option == "--predictions") {
                const std::string item(value());
                const auto separator = item.find('=');
                if (separator == std::string::npos || separator == 0U || separator + 1U == item.size()) {
                    throw std::invalid_argument("--predictions expects SYMBOL=FILE");
                }
                const auto symbol = item.substr(0, separator);
                if (!prediction_paths.emplace(symbol, item.substr(separator + 1U)).second) {
                    throw std::invalid_argument("duplicate prediction source for symbol: " + symbol);
                }
            } else if (option == "--prices-dir") prices_dir = value();
            else if (option == "--universe") universe_path = value();
            else if (option == "--output") output_path = value();
            else if (option == "--returns-output") returns_path = value();
            else if (option == "--target-name") config.target_name = value();
            else if (option == "--probability-source") {
                const auto source = value();
                if (source == "calibrated") config.use_calibrated_probabilities = true;
                else if (source == "raw") config.use_calibrated_probabilities = false;
                else throw std::invalid_argument("--probability-source must be calibrated or raw");
            } else if (option == "--threshold") config.threshold = parse_double(value(), option);
            else if (option == "--maximum-sector-positions") {
                config.maximum_sector_positions = static_cast<std::size_t>(std::stoull(std::string(value())));
            } else if (option == "--maximum-portfolio-exposure") {
                config.maximum_portfolio_exposure = parse_double(value(), option);
            } else if (option == "--maximum-sector-exposure") {
                config.maximum_sector_exposure = parse_double(value(), option);
            } else if (option == "--fee-bps") config.fee_bps = parse_double(value(), option);
            else if (option == "--half-spread-bps") config.half_spread_bps = parse_double(value(), option);
            else if (option == "--slippage-bps") config.slippage_bps = parse_double(value(), option);
            else throw std::invalid_argument("unknown option: " + std::string(option));
        }
        if (prediction_paths.empty() || output_path.empty()) {
            usage();
            throw std::invalid_argument("at least one prediction source and an output path are required");
        }
        if (config.target_name.empty()) {
            throw std::invalid_argument("--target-name is required; the evaluator verifies it against next-session prices");
        }
        if (returns_path.empty()) returns_path = output_path.string() + ".returns.csv";

        const auto allowed_symbols = load_sector_universe(universe_path);
        if (config.maximum_sector_positions > allowed_symbols.size()) {
            throw std::invalid_argument("--maximum-sector-positions cannot exceed the configured sector ETF count");
        }
        std::vector<ResearchPortfolioPrediction> predictions;
        std::vector<ResearchPortfolioPriceBar> prices;
        std::vector<ResearchPortfolioSourceArtifact> sources;
        for (const auto& [symbol, prediction_path] : prediction_paths) {
            if (!allowed_symbols.contains(symbol)) {
                throw std::invalid_argument("prediction symbol is not a sector ETF in the configured universe: " + symbol);
            }
            const auto price_path = prices_dir / (symbol + ".csv");
            auto sector_predictions = load_predictions(prediction_path, symbol, config.use_calibrated_probabilities);
            auto sector_prices = load_prices(price_path, symbol);
            predictions.insert(predictions.end(), sector_predictions.begin(), sector_predictions.end());
            prices.insert(prices.end(), sector_prices.begin(), sector_prices.end());
            sources.push_back({symbol, prediction_path, sha256_file(prediction_path), price_path, sha256_file(price_path)});
        }
        const auto report = arrakis::model::run_research_portfolio_backtest(predictions, prices, config);
        arrakis::model::write_research_portfolio_backtest_report(output_path, returns_path, config, report, sources);
        std::cout << "Held-out prediction rows: " << report.prediction_rows << '\n'
                  << "Sector ETFs: " << report.sector_count << '\n'
                  << "Monthly folds: " << report.monthly_folds.size() << '\n'
                  << "Net Sharpe: " << report.strategy.sharpe << '\n'
                  << "Net Sortino: " << report.strategy.sortino << '\n'
                  << "Net CAGR: " << report.strategy.cagr << '\n'
                  << "Report: " << output_path << '\n'
                  << "Daily returns: " << returns_path << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-research-portfolio-backtest: " << error.what() << '\n';
        return 1;
    }
}
