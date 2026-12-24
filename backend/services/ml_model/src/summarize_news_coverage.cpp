#include "arrakis/model/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct Prediction final { std::string date; float label{}, probability{}; };
using Rows = std::vector<Prediction>;

[[nodiscard]] std::vector<std::string> split(std::string_view line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    for (std::size_t index = 0; index <= line.size(); ++index) {
        if (index == line.size() || line[index] == ',') {
            fields.emplace_back(line.substr(start, index - start));
            start = index + 1;
        }
    }
    return fields;
}

[[nodiscard]] Rows load(const std::string& path) {
    std::ifstream input{path};
    if (!input) throw std::runtime_error{"Cannot open predictions: " + path};
    std::string line;
    if (!std::getline(input, line) || line != "date,label,probability_positive_label") {
        throw std::runtime_error{"Unexpected prediction CSV header: " + path};
    }
    Rows result;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto fields = split(line);
        if (fields.size() != 3) throw std::runtime_error{"Malformed prediction row"};
        Prediction row{fields[0], std::stof(fields[1]), std::stof(fields[2])};
        if ((row.label != 0.0F && row.label != 1.0F) || !std::isfinite(row.probability) ||
            row.probability < 0.0F || row.probability > 1.0F) {
            throw std::runtime_error{"Invalid binary label or probability"};
        }
        result.push_back(std::move(row));
    }
    if (result.empty()) throw std::runtime_error{"Prediction CSV has no rows"};
    return result;
}

struct Summary final {
    arrakis::model::BinaryMetrics metrics{};
    double balanced_accuracy{}, brier{}, base_log_loss{}, base_brier{};
};

[[nodiscard]] Summary summarize(const Rows& rows, const double base_rate) {
    if (!(base_rate > 0.0 && base_rate < 1.0)) {
        throw std::invalid_argument{"training base rate must be strictly between zero and one"};
    }
    std::vector<float> labels, probabilities;
    labels.reserve(rows.size()); probabilities.reserve(rows.size());
    double brier = 0.0, baseline_brier = 0.0;
    std::size_t positive = 0, negative = 0, true_positive = 0, true_negative = 0;
    for (const auto& row : rows) {
        labels.push_back(row.label); probabilities.push_back(row.probability);
        const double error = static_cast<double>(row.probability - row.label);
        brier += error * error;
        const double baseline_error = base_rate - static_cast<double>(row.label);
        baseline_brier += baseline_error * baseline_error;
        if (row.label == 1.0F) {
            ++positive;
            if (row.probability >= 0.5F) ++true_positive;
        } else {
            ++negative;
            if (row.probability < 0.5F) ++true_negative;
        }
    }
    if (positive == 0 || negative == 0) throw std::runtime_error{"Both labels are required"};
    const auto metrics = arrakis::model::evaluate_binary_classifier(labels, probabilities);
    const auto count = static_cast<double>(rows.size());
    const auto baseline_log_loss = -(base_rate * std::log(base_rate) +
        (1.0 - base_rate) * std::log(1.0 - base_rate));
    return Summary{metrics,
        0.5 * (static_cast<double>(true_positive) / static_cast<double>(positive) +
               static_cast<double>(true_negative) / static_cast<double>(negative)),
        brier / count, baseline_log_loss, baseline_brier / count};
}

[[nodiscard]] double percentile(std::vector<double>& values, const double p) {
    std::ranges::sort(values);
    const auto index = static_cast<std::size_t>(std::floor(p * static_cast<double>(values.size() - 1)));
    return values[index];
}

[[nodiscard]] std::vector<double> bootstrap_delta(
    const std::map<std::string, Rows>& full,
    const std::map<std::string, Rows>& capped,
    const double full_rate,
    const double capped_rate,
    const std::size_t metric,
    const std::size_t draws = 10000,
    const unsigned seed = 20261224
) {
    if (full.size() != capped.size() || full.empty()) throw std::invalid_argument{"Unpaired months"};
    std::vector<std::string> months;
    for (const auto& [month, rows] : full) {
        if (!capped.contains(month) || rows.size() != capped.at(month).size()) {
            throw std::invalid_argument{"Full and capped month blocks differ"};
        }
        months.push_back(month);
    }
    std::mt19937 generator{seed};
    std::uniform_int_distribution<std::size_t> pick{0, months.size() - 1};
    std::vector<double> samples;
    samples.reserve(draws);
    for (std::size_t draw = 0; draw < draws; ++draw) {
        Rows full_sample, capped_sample;
        for (std::size_t block = 0; block < months.size(); ++block) {
            const auto& month = months[pick(generator)];
            full_sample.insert(full_sample.end(), full.at(month).begin(), full.at(month).end());
            capped_sample.insert(capped_sample.end(), capped.at(month).begin(), capped.at(month).end());
        }
        try {
            const auto a = summarize(full_sample, full_rate);
            const auto b = summarize(capped_sample, capped_rate);
            const auto value = [metric](const Summary& x) {
                if (metric == 0) return x.metrics.roc_auc;
                if (metric == 1) return x.metrics.log_loss;
                if (metric == 2) return x.brier;
                return x.balanced_accuracy;
            };
            samples.push_back(value(a) - value(b));
        } catch (const std::runtime_error&) {
            // A resample containing one class has undefined AUC and is discarded.
        }
    }
    if (samples.size() < draws * 9 / 10) throw std::runtime_error{"Too many single-class bootstrap draws"};
    return samples;
}

[[nodiscard]] std::map<std::string, Rows> group_months(const Rows& rows) {
    std::map<std::string, Rows> grouped;
    for (const auto& row : rows) {
        if (row.date.size() < 7) throw std::runtime_error{"Date must use YYYY-MM-DD"};
        grouped[row.date.substr(0, 7)].push_back(row);
    }
    return grouped;
}

void require_paired_rows(const Rows& full, const Rows& capped) {
    if (full.size() != capped.size()) throw std::runtime_error{"Full and capped prediction row counts differ"};
    for (std::size_t index = 0; index < full.size(); ++index) {
        if (full[index].date != capped[index].date || full[index].label != capped[index].label) {
            throw std::runtime_error{"Full and capped predictions do not share identical dates and labels"};
        }
    }
}

void require_twelve_month_blocks(const std::map<std::string, Rows>& full,
                                 const std::map<std::string, Rows>& capped) {
    if (full.size() != 12 || capped.size() != 12) {
        throw std::runtime_error{"The registered holdout protocol requires all twelve 2023 month blocks"};
    }
}

}  // namespace

#ifndef ARRAKIS_SUMMARIZE_NEWS_COVERAGE_NO_MAIN
int main(int argc, char** argv) {
    try {
        if (argc != 6) {
            throw std::invalid_argument{"Usage: arrakis-summarize-news-coverage <full.csv> <capped.csv> <full-training-base-rate> <capped-training-base-rate> <output.tsv>"};
        }
        const auto full = load(argv[1]);
        const auto capped = load(argv[2]);
        require_paired_rows(full, capped);
        const auto full_rate = std::stod(argv[3]);
        const auto capped_rate = std::stod(argv[4]);
        const auto full_summary = summarize(full, full_rate);
        const auto capped_summary = summarize(capped, capped_rate);
        const auto full_months = group_months(full);
        const auto capped_months = group_months(capped);
        require_twelve_month_blocks(full_months, capped_months);
        auto auc_ci = bootstrap_delta(full_months, capped_months, full_rate, capped_rate, 0);
        auto loss_ci = bootstrap_delta(full_months, capped_months, full_rate, capped_rate, 1, 10000, 20261225);
        auto brier_ci = bootstrap_delta(full_months, capped_months, full_rate, capped_rate, 2, 10000, 20261226);
        auto balanced_ci = bootstrap_delta(full_months, capped_months, full_rate, capped_rate, 3, 10000, 20261227);
        std::ofstream output{argv[5]};
        if (!output) throw std::runtime_error{"Cannot write coverage summary"};
        output << std::fixed << std::setprecision(9)
               << "panel\trows\ttrain_base_rate\troc_auc\tbase_rate_roc_auc\tbalanced_accuracy\tbase_rate_balanced_accuracy\tlog_loss\tbase_rate_log_loss\tbrier\tbase_rate_brier\n"
               << "full\t" << full.size() << '\t' << full_rate << '\t' << full_summary.metrics.roc_auc << '\t'
               << 0.5 << '\t' << full_summary.balanced_accuracy << '\t' << 0.5 << '\t'
               << full_summary.metrics.log_loss << '\t' << full_summary.base_log_loss << '\t'
               << full_summary.brier << '\t' << full_summary.base_brier << '\n'
               << "capped\t" << capped.size() << '\t' << capped_rate << '\t' << capped_summary.metrics.roc_auc << '\t'
               << 0.5 << '\t' << capped_summary.balanced_accuracy << '\t' << 0.5 << '\t'
               << capped_summary.metrics.log_loss << '\t' << capped_summary.base_log_loss << '\t'
               << capped_summary.brier << '\t' << capped_summary.base_brier << '\n'
               << "paired_full_minus_capped\tNA\tNA\t" << full_summary.metrics.roc_auc - capped_summary.metrics.roc_auc
               << "\tNA\t" << full_summary.balanced_accuracy - capped_summary.balanced_accuracy
               << "\tNA\t" << full_summary.metrics.log_loss - capped_summary.metrics.log_loss << "\tNA\t"
               << full_summary.brier - capped_summary.brier << "\tNA\n"
               << "month_block_ci95_full_minus_capped\tNA\tNA\t[" << percentile(auc_ci, 0.025)
               << ',' << percentile(auc_ci, 0.975) << "]\tNA\t["
               << percentile(balanced_ci, 0.025) << ',' << percentile(balanced_ci, 0.975) << "]\tNA\t["
               << percentile(loss_ci, 0.025) << ',' << percentile(loss_ci, 0.975) << "]\tNA\t["
               << percentile(brier_ci, 0.025) << ',' << percentile(brier_ci, 0.975) << "]\tNA\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-summarize-news-coverage: " << error.what() << '\n';
        return 1;
    }
}
#endif
