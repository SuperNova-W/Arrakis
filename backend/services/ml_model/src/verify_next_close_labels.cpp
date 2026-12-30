#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
std::vector<std::string> csv_row(std::string_view line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (quoted) {
            if (ch == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else if (ch == '"') {
                quoted = false;
            } else {
                field.push_back(ch);
            }
        } else if (ch == '"') {
            quoted = true;
        } else if (ch == ',') {
            fields.push_back(std::move(field));
            field.clear();
        } else {
            field.push_back(ch);
        }
    }
    if (quoted) throw std::runtime_error("unterminated quoted CSV field");
    fields.push_back(std::move(field));
    return fields;
}

std::unordered_map<std::string, std::size_t> header_map(const std::vector<std::string>& fields) {
    std::unordered_map<std::string, std::size_t> result;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (!result.emplace(fields[i], i).second) throw std::runtime_error("duplicate CSV column: " + fields[i]);
    }
    return result;
}

std::string date_from_epoch(const long long timestamp) {
    using namespace std::chrono;
    const auto point = sys_seconds{seconds{timestamp}};
    const year_month_day date{floor<days>(point)};
    std::ostringstream out;
    out << std::setfill('0') << std::setw(4) << static_cast<int>(date.year()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.month()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.day());
    return out.str();
}

std::size_t column(const std::unordered_map<std::string, std::size_t>& header, const std::string& name) {
    const auto found = header.find(name);
    if (found == header.end()) throw std::runtime_error("missing CSV column: " + name);
    return found->second;
}

struct Bar { double close{}; };
struct FeatureRow { std::string date; int label{}; };

int run(const std::filesystem::path& dataset_path, const std::filesystem::path& prices_path) {
    std::ifstream price_input(prices_path);
    if (!price_input) throw std::runtime_error("cannot open price history: " + prices_path.string());
    std::string line;
    if (!std::getline(price_input, line)) throw std::runtime_error("price history is empty");
    const auto price_header = header_map(csv_row(line));
    const auto symbol_col = column(price_header, "symbol");
    const auto timestamp_col = column(price_header, "timestamp_utc");
    const auto close_col = column(price_header, "close");
    std::map<std::string, Bar> bars;
    while (std::getline(price_input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        if (fields.at(symbol_col) != "XLK") continue;
        const auto date = date_from_epoch(std::stoll(fields.at(timestamp_col)));
        const auto close = std::stod(fields.at(close_col));
        if (!std::isfinite(close) || close <= 0.0 || !bars.emplace(date, Bar{close}).second) {
            throw std::runtime_error("invalid or duplicate XLK price date: " + date);
        }
    }

    std::ifstream dataset_input(dataset_path);
    if (!dataset_input) throw std::runtime_error("cannot open feature dataset: " + dataset_path.string());
    if (!std::getline(dataset_input, line)) throw std::runtime_error("feature dataset is empty");
    const auto dataset_header = header_map(csv_row(line));
    const auto date_col = column(dataset_header, "date");
    const auto label_col = column(dataset_header, "target_next_close_up");
    std::vector<FeatureRow> rows;
    while (std::getline(dataset_input, line)) {
        if (line.empty()) continue;
        const auto fields = csv_row(line);
        const auto raw_label = std::stod(fields.at(label_col));
        if ((raw_label != 0.0 && raw_label != 1.0) || !std::isfinite(raw_label)) {
            throw std::runtime_error("non-binary target_next_close_up at " + fields.at(date_col));
        }
        const auto date = fields.at(date_col);
        if (!rows.empty() && rows.back().date >= date) throw std::runtime_error("feature dates must be unique and increasing");
        rows.push_back({date, static_cast<int>(raw_label)});
    }
    if (rows.empty()) throw std::runtime_error("feature dataset contains no rows");

    std::size_t verified = 0;
    for (const auto& row : rows) {
        const auto current = bars.find(row.date);
        if (current == bars.end()) throw std::runtime_error("feature date absent from XLK history: " + row.date);
        const auto next = std::next(current);
        if (next == bars.end()) throw std::runtime_error("XLK history lacks next close for: " + row.date);
        const auto expected = next->second.close > current->second.close ? 1 : 0;
        if (row.label != expected) {
            throw std::runtime_error("next-close label mismatch at " + row.date + ": dataset=" +
                                     std::to_string(row.label) + " price-derived=" + std::to_string(expected));
        }
        ++verified;
    }
    std::cout << "{\"target\":\"target_next_close_up\",\"price_symbol\":\"XLK\",\"verified_rows\":"
              << verified << ",\"first_date\":\"" << rows.front().date << "\",\"last_date\":\""
              << rows.back().date << "\",\"mismatches\":0}\n";
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3) {
            std::cerr << "Usage: arrakis-verify-next-close-labels FEATURE_DATASET.csv XLK_HISTORY.csv\n";
            return 2;
        }
        return run(argv[1], argv[2]);
    } catch (const std::exception& error) {
        std::cerr << "Label verification failed: " << error.what() << '\n';
        return 1;
    }
}
