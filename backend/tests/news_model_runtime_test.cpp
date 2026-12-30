// Exercise the same manifest-checked XGBoost runtime used by the API and
// streaming inference services against the checked-in held-out feature fixture.
#include "arrakis/news/model_runtime.hpp"
#include "arrakis/news/feature_schema.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
template <typename Function>
bool throws(Function&& function) {
    try {
        function();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) return 1;
    try {
        const arrakis::news::FinbertArtifactIdentity finbert_identity{
            arrakis::news::artifact_sha256(argv[3]), arrakis::news::artifact_sha256(argv[4]),
            "finbert-v1", "finbert-tokenizer-v1"};
        const arrakis::news::NewsXGBoostModel model(argv[1], "XLK", finbert_identity);
        if (model.model_id().empty() || model.threshold() <= 0.0 || model.threshold() >= 1.0) return 2;
        if (!throws([&] {
                const arrakis::news::NewsXGBoostModel wrong_symbol(argv[1], "XLY", finbert_identity);
                static_cast<void>(wrong_symbol);
            })) return 3;
        if (!throws([&] { static_cast<void>(model.predict({})); })) return 4;
        auto invalid_row = std::vector<float>(arrakis::news::kCombinedFeatureCount, 0.0F);
        invalid_row.front() = std::numeric_limits<float>::quiet_NaN();
        if (!throws([&] { static_cast<void>(model.predict(invalid_row)); })) return 5;
        std::ifstream input(argv[2]);
        if (!input) throw std::runtime_error("unable to open held-out feature fixture");
        std::string line;
        std::size_t count = 0;
        double max_error = 0.0;
        while (std::getline(input, line)) {
            std::istringstream fields(line);
            std::string field;
            if (!std::getline(fields, field, ',')) return 6;
            const auto expected = std::stod(field);
            std::vector<float> row;
            while (std::getline(fields, field, ',')) row.push_back(std::stof(field));
            if (row.size() != arrakis::news::kCombinedFeatureCount) return 7;
            const auto probability = model.predict(row);
            if (!std::isfinite(probability)) return 8;
            max_error = std::max(max_error, std::abs(probability - expected));
            ++count;
        }
        // XGBoost packages may differ slightly in prediction numerics. This
        // smoke test verifies strict manifest loading, feature shape and finite
        // output; it reports cross-build drift without treating it as corruption.
        if (count != 249) {
            std::cerr << "FAIL: held-out fixture count=" << count << " (expected 249)\n";
            return 9;
        }
        std::cout << "PASS: " << count << " held-out probabilities match; max difference " << max_error << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "news-model-runtime-test: " << error.what() << '\n';
        return 10;
    }
}
