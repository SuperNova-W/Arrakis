#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// Development-only feature constructor. It adds a prespecified interaction
// between existing daily sentiment and abnormal news volume; it does not read
// labels when constructing features. Input is the C++-built XLK panel CSV.
int main(int argc, char** argv) {
    if (argc != 3) throw std::runtime_error("usage: H012_news_activity_sentiment_interaction input.csv output.csv");
    std::ifstream in(argv[1]);
    std::ofstream out(argv[2]);
    if (!in || !out) throw std::runtime_error("cannot open input/output");
    std::string line;
    if (!std::getline(in, line)) throw std::runtime_error("empty input");
    std::vector<std::string> header;
    std::stringstream hs(line);
    for (std::string s; std::getline(hs, s, ',');) header.push_back(s);
    auto find = [&](const std::string& name) {
        for (std::size_t i = 0; i < header.size(); ++i) if (header[i] == name) return i;
        throw std::runtime_error("required column missing: " + name);
    };
    const auto sentiment = find("time_decayed_sentiment");
    const auto activity = find("abnormal_news_volume");
    out << line << ",news_activity_sentiment_interaction\n";
    std::size_t rows = 0;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> cells;
        std::stringstream ss(line);
        for (std::string s; std::getline(ss, s, ',');) cells.push_back(s);
        if (cells.size() != header.size()) throw std::runtime_error("malformed row " + std::to_string(rows + 2));
        const double s = std::stod(cells[sentiment]);
        const double a = std::stod(cells[activity]);
        const double interaction = s * std::log1p(std::max(0.0, a));
        if (!std::isfinite(interaction)) throw std::runtime_error("non-finite interaction");
        out << line << ',' << interaction << '\n';
        ++rows;
    }
    std::cerr << "rows=" << rows << " feature=time_decayed_sentiment*log1p(max(0,abnormal_news_volume))\n";
}
