#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::vector<std::string> split(const std::string& line, char delimiter) {
    std::vector<std::string> fields;
    std::stringstream stream(line);
    std::string field;
    while (std::getline(stream, field, delimiter)) fields.push_back(field);
    return fields;
}
double number(const std::string& value, bool allow_missing = false) {
    if (allow_missing && (value.empty() || value == "null" || value == "NaN"))
        return std::numeric_limits<double>::quiet_NaN();
    double parsed{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (error != std::errc{} || end != value.data() + value.size() || !std::isfinite(parsed))
        throw std::runtime_error("invalid numeric field: " + value);
    return parsed;
}
bool date_ok(const std::string& date) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return false;
    for (std::size_t i = 0; i < date.size(); ++i)
        if (i != 4 && i != 7 && (date[i] < '0' || date[i] > '9')) return false;
    return true;
}
}

// Input is a tab-separated Yahoo chart projection: date, open, high, low,
// close, adjusted close, volume. Output keeps raw close and adjusted close
// separate; OHLC are Yahoo's split-adjusted quote values.
int main(int argc, char** argv) {
    try {
        if (argc != 3) throw std::runtime_error("usage: market_extended_normalize INPUT.tsv OUTPUT.csv");
        std::ifstream input(argv[1]);
        std::ofstream output(argv[2]);
        if (!input || !output) throw std::runtime_error("cannot open input or output");
        output << "date,open_split_adjusted,high_split_adjusted,low_split_adjusted,close_split_adjusted,adj_close,volume\n" << std::setprecision(12);
        std::string line, previous;
        std::size_t rows = 0;
        while (std::getline(input, line)) {
            if (line.empty()) continue;
            const auto f = split(line, '\t');
            if (f.size() != 7 || !date_ok(f[0])) throw std::runtime_error("malformed row at line " + std::to_string(rows + 1));
            if (!previous.empty() && f[0] <= previous) throw std::runtime_error("duplicate or out-of-order date: " + f[0]);
            const auto open = number(f[1], true), high = number(f[2], true), low = number(f[3], true);
            const auto close = number(f[4], true), adjusted = number(f[5], true), volume = number(f[6], true);
            if (!std::isfinite(close) || !std::isfinite(adjusted)) continue;
            if (close <= 0 || adjusted <= 0 || volume < 0 || high < low || high < open || high < close || low > open || low > close)
                throw std::runtime_error("invalid OHLCV at " + f[0]);
            output << f[0] << ',' << open << ',' << high << ',' << low << ',' << close << ',' << adjusted << ',' << volume << '\n';
            previous = f[0];
            ++rows;
        }
        if (rows == 0) throw std::runtime_error("no usable rows");
        std::cerr << "normalized_rows=" << rows << '\n';
    } catch (const std::exception& error) {
        std::cerr << "market_extended_normalize: " << error.what() << '\n';
        return 1;
    }
}
