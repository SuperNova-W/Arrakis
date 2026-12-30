#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::array cutoffs{0.50, 0.52, 0.55, 0.60};
constexpr std::array cohorts{"all_sectors", "XLK"};

struct Counts {
    int available{}, accepted{}, up_calls{}, correct{}, base_correct{};
};

using Monthly = std::map<std::string, Counts>;

double fraction(int numerator, int denominator) {
    return denominator ? static_cast<double>(numerator) / denominator : std::nan("");
}

std::array<double, 2> paired_interval(const Monthly& monthly) {
    std::vector<Counts> months;
    for (const auto& [month, counts] : monthly) {
        months.push_back(counts);
    }
    std::mt19937 random(42);
    std::uniform_int_distribution<std::size_t> start(0, months.size() - 1);
    std::vector<double> samples;
    for (int trial = 0; trial < 10000; ++trial) {
        int difference = 0, accepted = 0;
        for (std::size_t offset = 0; offset < months.size(); offset += 3) {
            const auto first = start(random);
            for (std::size_t step = 0; step < std::min<std::size_t>(3, months.size() - offset); ++step) {
                const auto& block = months[(first + step) % months.size()];
                difference += block.correct - block.base_correct;
                accepted += block.accepted;
            }
        }
        if (accepted) {
            samples.push_back(fraction(difference, accepted));
        }
    }
    if (samples.empty()) {
        return {std::nan(""), std::nan("")};
    }
    std::sort(samples.begin(), samples.end());
    return {samples[samples.size() / 40], samples[samples.size() * 39 / 40]};
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc != 2) {
        throw std::runtime_error("usage: selective_direction_dev <fold_predictions.csv>");
    }
    std::ifstream input(argv[1]);
    std::string line;
    if (!std::getline(input, line) ||
        line != "set,fold,date,sector,target,probability,train_base_rate") {
        throw std::runtime_error("unexpected prediction export header");
    }
    std::set<std::pair<std::string, std::string>> seen;
    std::array<std::array<Monthly, cutoffs.size()>, cohorts.size()> results;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::array<std::string, 7> fields;
        for (auto& field : fields) {
            if (!std::getline(row, field, ',')) {
                throw std::runtime_error("incomplete prediction row");
            }
        }
        const auto& [model, fold, date, sector, label, probability, rate] = fields;
        // The final date in 2022 would have a next-close label from 2023.
        if (model != "full_minus_context_regime" || date < "2019-01-01" || date >= "2022-12-30") {
            continue;
        }
        const auto p = std::stod(probability);
        const auto base = std::stod(rate);
        if (!std::isfinite(p) || p < 0.0 || p > 1.0 || !std::isfinite(base) ||
            base < 0.0 || base > 1.0 || (label != "0" && label != "1") ||
            fold != date.substr(0, 7) || !seen.emplace(date, sector).second) {
            throw std::runtime_error("invalid or duplicate prediction at " + date + " " + sector);
        }
        const bool up = p >= 0.5;
        const bool actual = label == "1";
        const double confidence = std::max(p, 1.0 - p);
        for (std::size_t cohort = 0; cohort < cohorts.size(); ++cohort) {
            if (cohort == 1 && sector != "XLK") {
                continue;
            }
            for (std::size_t index = 0; index < cutoffs.size(); ++index) {
                auto& count = results[cohort][index][fold];
                ++count.available;
                if (confidence >= cutoffs[index]) {
                    ++count.accepted;
                    count.up_calls += up;
                    count.correct += up == actual;
                    count.base_correct += (base >= 0.5) == actual;
                }
            }
        }
    }

    std::cout << "cohort,threshold,rows,accepted,coverage,up_calls,down_calls,accuracy,"
                 "matched_base_accuracy,accuracy_delta,delta_ci_low,delta_ci_high\n"
              << std::fixed << std::setprecision(6);
    for (std::size_t cohort = 0; cohort < cohorts.size(); ++cohort) {
        for (std::size_t index = 0; index < cutoffs.size(); ++index) {
            const auto& monthly = results[cohort][index];
            if (monthly.size() != 48) {
                throw std::runtime_error("expected 48 development months");
            }
            Counts total;
            for (const auto& [month, count] : monthly) {
                total.available += count.available;
                total.accepted += count.accepted;
                total.up_calls += count.up_calls;
                total.correct += count.correct;
                total.base_correct += count.base_correct;
            }
            const auto [low, high] = paired_interval(monthly);
            std::cout << cohorts[cohort] << ',' << cutoffs[index] << ',' << total.available << ','
                      << total.accepted << ',' << fraction(total.accepted, total.available) << ','
                      << total.up_calls << ',' << total.accepted - total.up_calls << ','
                      << fraction(total.correct, total.accepted) << ','
                      << fraction(total.base_correct, total.accepted) << ','
                      << fraction(total.correct - total.base_correct, total.accepted) << ','
                      << low << ',' << high << '\n';
        }
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
