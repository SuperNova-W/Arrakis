#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

constexpr std::array<std::string_view, 11> kSectors{
    "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};

struct History final {
    std::vector<std::string> dates;
    std::vector<double> opens;
    std::vector<double> closes;
    std::unordered_map<std::string, std::size_t> index;
};

struct FeatureRow final {
    std::string date;
    std::string symbol;
    std::vector<std::string> values;
};

struct Dataset final {
    std::vector<std::string> feature_names;
    std::vector<FeatureRow> rows;
};

[[nodiscard]] std::vector<std::string> csv_record(std::istream& in) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    bool saw_any = false;
    char c{};
    while (in.get(c)) {
        saw_any = true;
        if (c == '"') {
            if (quoted && in.peek() == '"') {
                in.get(c);
                field.push_back('"');
            } else {
                quoted = !quoted;
            }
        } else if (c == ',' && !quoted) {
            fields.push_back(std::move(field));
            field.clear();
        } else if ((c == '\n' || c == '\r') && !quoted) {
            if (c == '\r' && in.peek() == '\n') in.get(c);
            fields.push_back(std::move(field));
            return fields;
        } else {
            field.push_back(c);
        }
    }
    if (quoted) throw std::runtime_error{"CSV ended inside a quoted field"};
    if (!saw_any && field.empty() && fields.empty()) return {};
    fields.push_back(std::move(field));
    return fields;
}

[[nodiscard]] std::size_t column(const std::vector<std::string>& header, std::string_view name) {
    const auto found = std::ranges::find(header, name);
    if (found == header.end()) throw std::runtime_error{"Missing CSV column: " + std::string{name}};
    return static_cast<std::size_t>(std::distance(header.begin(), found));
}

[[nodiscard]] std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

[[nodiscard]] bool valid_date(std::string_view date) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return false;
    for (std::size_t i = 0; i < date.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (date[i] < '0' || date[i] > '9') return false;
    }
    return true;
}

[[nodiscard]] std::string epoch_date(const std::string& text) {
    long long timestamp{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), timestamp);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::runtime_error{"Invalid market timestamp"};
    }
    const auto seconds = static_cast<std::time_t>(timestamp);
    std::tm utc{};
    if (gmtime_r(&seconds, &utc) == nullptr) throw std::runtime_error{"Invalid market timestamp"};
    std::array<char, 11> output{};
    if (std::strftime(output.data(), output.size(), "%Y-%m-%d", &utc) == 0) {
        throw std::runtime_error{"Could not format market date"};
    }
    return output.data();
}

[[nodiscard]] double parse_close(const std::string& text) {
    std::size_t used{};
    double value{};
    try {
        value = std::stod(text, &used);
    } catch (...) {
        throw std::runtime_error{"Malformed market close"};
    }
    if (used != text.size() || !(value > 0.0) || !std::isfinite(value)) {
        throw std::runtime_error{"Market close must be finite and positive"};
    }
    return value;
}

[[nodiscard]] History load_history(const std::filesystem::path& path, const std::string& maximum_price_date) {
    std::ifstream input{path};
    if (!input) throw std::runtime_error{"Could not open market history: " + path.string()};
    const auto header = csv_record(input);
    const auto timestamp_col = column(header, "timestamp_utc");
    const auto open_col = column(header, "open");
    const auto close_col = column(header, "close");
    History history;
    for (;;) {
        const auto fields = csv_record(input);
        if (fields.empty()) break;
        if (fields.size() != header.size()) throw std::runtime_error{"Malformed market history row"};
        const auto date = epoch_date(trim(fields[timestamp_col]));
        if (!history.dates.empty() && date <= history.dates.back()) {
            throw std::runtime_error{"Market history dates must be strictly increasing: " + path.string()};
        }
        if (date > maximum_price_date) break;
        const auto [_, inserted] = history.index.emplace(date, history.dates.size());
        if (!inserted) throw std::runtime_error{"Duplicate market date: " + date};
        history.dates.push_back(date);
        history.opens.push_back(parse_close(trim(fields[open_col])));
        history.closes.push_back(parse_close(trim(fields[close_col])));
    }
    if (history.dates.empty()) throw std::runtime_error{"Market history has no rows: " + path.string()};
    return history;
}

[[nodiscard]] bool forbidden_feature(std::string_view name) {
    std::string lower{name};
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.find("target") != std::string::npos || lower.find("label") != std::string::npos ||
        lower.find("forward") != std::string::npos || lower.find("future") != std::string::npos ||
        lower.find("next_close") != std::string::npos || lower.find("close_t_plus") != std::string::npos ||
        lower.find("close[t+") != std::string::npos || lower.find("realized_return") != std::string::npos ||
        lower == "close" || lower == "close_price" || lower == "future_close";
}

[[nodiscard]] Dataset load_features(const std::filesystem::path& path, const std::string& maximum_date) {
    std::ifstream input{path};
    if (!input) throw std::runtime_error{"Could not open feature CSV: " + path.string()};
    const auto header = csv_record(input);
    const auto date_col = column(header, "date");
    const auto symbol_col = column(header, "sector_id");
    std::vector<std::size_t> feature_cols;
    Dataset dataset;
    for (std::size_t i = 0; i < header.size(); ++i) {
        if (i == date_col || i == symbol_col || forbidden_feature(header[i])) continue;
        feature_cols.push_back(i);
        dataset.feature_names.push_back(header[i]);
    }
    if (feature_cols.empty()) throw std::runtime_error{"Feature CSV has no safe named features"};
    std::unordered_set<std::string> configured;
    for (const auto symbol : kSectors) configured.emplace(symbol);
    std::unordered_set<std::string> keys;
    std::unordered_map<std::string, std::string> last_date_by_symbol;
    for (;;) {
        const auto fields = csv_record(input);
        if (fields.empty()) break;
        if (fields.size() != header.size()) throw std::runtime_error{"Malformed feature CSV row"};
        const auto date = trim(fields[date_col]);
        const auto symbol = trim(fields[symbol_col]);
        if (!valid_date(date)) throw std::runtime_error{"Invalid feature date: " + date};
        if (!configured.contains(symbol)) continue;
        const auto previous = last_date_by_symbol.find(symbol);
        if (previous != last_date_by_symbol.end() && date < previous->second) {
            throw std::runtime_error{"Feature dates are not monotone for " + symbol};
        }
        last_date_by_symbol[symbol] = date;
        if (date > maximum_date) continue;
        if (!keys.emplace(date + "|" + symbol).second) throw std::runtime_error{"Duplicate feature symbol/date key"};
        FeatureRow row{.date = date, .symbol = symbol};
        for (const auto index : feature_cols) row.values.push_back(fields[index]);
        dataset.rows.push_back(std::move(row));
    }
    return dataset;
}

struct OutputRow final {
    const FeatureRow* feature{};
    double forward_return{};
    double ranking_value{};
    double relevance{};
};

[[nodiscard]] double trailing_volatility(const History& history, const std::size_t index,
                                         const std::size_t window = 20) {
    if (window == 0 || index < window) throw std::invalid_argument{"Insufficient trailing-volatility history"};
    std::vector<double> returns;
    returns.reserve(window);
    for (std::size_t row = index - window + 1; row <= index; ++row) {
        returns.push_back(std::log(history.closes[row] / history.closes[row - 1]));
    }
    const auto mean = std::accumulate(returns.begin(), returns.end(), 0.0) / static_cast<double>(returns.size());
    double squared = 0.0;
    for (const auto value : returns) squared += (value - mean) * (value - mean);
    return std::sqrt(squared / static_cast<double>(returns.size()));
}

[[nodiscard]] double ranking_target(const double forward_return, const History& history,
                                    const std::size_t feature_index, const std::size_t horizon,
                                    const bool volatility_scaled) {
    if (!volatility_scaled) return forward_return;
    const auto scale = trailing_volatility(history, feature_index) * std::sqrt(static_cast<double>(horizon));
    return forward_return / std::max(scale, 1.0e-6);
}

void build(const std::filesystem::path& feature_path, const std::filesystem::path& history_dir,
           const std::filesystem::path& output_path, std::size_t horizon, const std::string& maximum_date,
           const std::string& maximum_price_date, const bool volatility_scaled = false) {
    if (horizon != 5 && horizon != 20) throw std::invalid_argument{"Horizon must be 5 or 20 sessions"};
    if (!valid_date(maximum_date)) throw std::invalid_argument{"Maximum feature date must be YYYY-MM-DD"};
    if (!valid_date(maximum_price_date) || maximum_price_date < maximum_date) {
        throw std::invalid_argument{"Maximum price date must be a valid date on or after maximum feature date"};
    }
    auto features = load_features(feature_path, maximum_date);
    std::map<std::string, History> histories;
    for (const auto symbol : kSectors) {
        histories.emplace(std::string{symbol}, load_history(history_dir / (std::string{symbol} + ".csv"), maximum_price_date));
    }

    std::map<std::string, std::map<std::string, const FeatureRow*>> sessions;
    for (const auto& row : features.rows) sessions[row.date].emplace(row.symbol, &row);
    std::vector<OutputRow> output_rows;
    std::size_t incomplete_sessions = 0;
    std::size_t unavailable_sessions = 0;
    std::string first_incomplete;
    for (const auto& [date, by_symbol] : sessions) {
        if (by_symbol.size() != kSectors.size()) {
            ++incomplete_sessions;
            if (first_incomplete.empty()) {
                first_incomplete = date + " has " + std::to_string(by_symbol.size()) + " symbols";
            }
            continue;
        }
        std::array<OutputRow, kSectors.size()> session{};
        bool available = true;
        for (std::size_t i = 0; i < kSectors.size(); ++i) {
            const std::string symbol{kSectors[i]};
            const auto feature = by_symbol.find(symbol);
            if (feature == by_symbol.end()) throw std::runtime_error{"Incomplete 11-ETF feature session: " + date};
            const auto& history = histories.at(symbol);
            const auto at = history.index.find(date);
            if (at == history.index.end() || at->second + horizon >= history.closes.size()) {
                available = false;
                break;
            }
            if (volatility_scaled && at->second < 20) {
                available = false;
                break;
            }
            const auto current = history.closes[at->second];
            const auto future = history.closes[at->second + horizon];
            if (!(current > 0.0) || !(future > 0.0) || !std::isfinite(current) || !std::isfinite(future)) {
                throw std::runtime_error{"Invalid close in forward-return calculation"};
            }
            if (at->second + 1 >= history.opens.size()) {
                available = false;
                break;
            }
            const auto next_session_open = history.opens[at->second + 1];
            const auto forward_return = future / next_session_open - 1.0;
            const auto rank_value = ranking_target(forward_return, history, at->second, horizon, volatility_scaled);
            if (!std::isfinite(rank_value)) throw std::runtime_error{"Risk-scaled rank target is non-finite"};
            session[i] = OutputRow{.feature = feature->second, .forward_return = forward_return,
                                   .ranking_value = rank_value};
        }
        if (!available) {
            ++unavailable_sessions;
            continue;
        }
        std::vector<std::size_t> order(kSectors.size());
        std::iota(order.begin(), order.end(), 0);
        std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
            if (session[a].ranking_value != session[b].ranking_value)
                return session[a].ranking_value < session[b].ranking_value;
            return session[a].feature->symbol < session[b].feature->symbol;
        });
        for (std::size_t begin = 0; begin < order.size();) {
            std::size_t end = begin + 1;
            while (end < order.size() && session[order[end]].ranking_value == session[order[begin]].ranking_value) ++end;
            const double average_rank = (static_cast<double>(begin + 1) + static_cast<double>(end)) / 2.0;
            for (std::size_t i = begin; i < end; ++i) session[order[i]].relevance = average_rank;
            begin = end;
        }
        for (auto& row : session) output_rows.push_back(std::move(row));
    }
    if (output_rows.empty()) {
        throw std::runtime_error{
            "No complete sessions have forward labels (sessions=" + std::to_string(sessions.size()) +
            ", incomplete=" + std::to_string(incomplete_sessions) +
            ", unavailable=" + std::to_string(unavailable_sessions) + ", first=" + first_incomplete + ")"};
    }
    if (!output_path.parent_path().empty()) std::filesystem::create_directories(output_path.parent_path());
    std::ofstream output{output_path};
    if (!output) throw std::runtime_error{"Could not create output CSV: " + output_path.string()};
    output << std::setprecision(17) << "date,sector_id,target_forward_return,target_rank";
    if (volatility_scaled) output << ",target_rank_value";
    for (const auto& name : features.feature_names) output << ',' << name;
    output << '\n';
    for (const auto& row : output_rows) {
        output << row.feature->date << '|' << row.feature->symbol << ',' << row.feature->symbol << ','
               << row.forward_return << ',' << row.relevance;
        if (volatility_scaled) output << ',' << row.ranking_value;
        for (const auto& value : row.feature->values) output << ',' << value;
        output << '\n';
    }
    if (!output) throw std::runtime_error{"Failed while writing rank dataset"};
    if (incomplete_sessions != 0) {
        std::cerr << "Skipped incomplete cross-sections: " << incomplete_sessions << '\n';
    }
}

}  // namespace

#ifndef ARRAKIS_FORWARD_RETURN_RANK_DATASET_NO_MAIN
int main(int argc, char** argv) {
    try {
        if (argc != 7 && argc != 8) {
            std::cerr << "Usage: arrakis-build-forward-return-rank-dataset <features.csv> <history_dir> "
                         "<output.csv> <horizon:5|20> <maximum-feature-date YYYY-MM-DD> "
                         "<maximum-price-date YYYY-MM-DD> [raw_return|volatility_scaled_return]\n";
            return 2;
        }
        std::size_t horizon{};
        const std::string horizon_text{argv[4]};
        const auto [end, error] = std::from_chars(horizon_text.data(), horizon_text.data() + horizon_text.size(), horizon);
        if (error != std::errc{} || end != horizon_text.data() + horizon_text.size()) {
            throw std::invalid_argument{"Horizon must be 5 or 20 sessions"};
        }
        bool volatility_scaled = false;
        if (argc == 8) {
            const std::string_view objective{argv[7]};
            if (objective == "volatility_scaled_return") volatility_scaled = true;
            else if (objective != "raw_return") throw std::invalid_argument{"Unknown ranking target objective"};
        }
        build(argv[1], argv[2], argv[3], horizon, argv[5], argv[6], volatility_scaled);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-build-forward-return-rank-dataset: " << error.what() << '\n';
        return 1;
    }
}
#endif
