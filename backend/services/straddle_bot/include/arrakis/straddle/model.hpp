#pragma once

#include "arrakis/straddle/bot.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace arrakis::straddle {

// Inputs by name. A missing input is NaN; an input absent from the row is an error.
using Inputs = std::unordered_map<std::string, double>;

// Stage 1 (XGBoost) estimates the move; stage 2 (SVM or small neural net) estimates exit value over entry price.
class Model {
public:
    explicit Model(const std::filesystem::path& directory);
    ~Model();
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;

    struct Output {
        double relative_move = 0.0;    // expected move over the stock's normal daily move
        double predicted_ratio = 0.0;
    };
    [[nodiscard]] Output predict(const Inputs& inputs) const;
    [[nodiscard]] const std::string& id() const { return id_; }
    // Every column a row must have, in no particular order.
    [[nodiscard]] std::vector<std::string> required_inputs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string id_;
};

struct InputRow {
    Forecast forecast;  // predicted_ratio and model_id still empty
    Inputs inputs;
};
// Throws if a required column is absent, even when the file has no rows, so a quiet night still exposes a broken export.
[[nodiscard]] std::vector<InputRow> read_inputs(const std::filesystem::path& csv, const std::vector<std::string>& required = {});

// Maps a value to a normal score using training quantiles, as scikit-learn's QuantileTransformer does.
[[nodiscard]] double quantile_normal(double value, const std::vector<double>& quantiles, const std::vector<double>& references);

}  // namespace arrakis::straddle
