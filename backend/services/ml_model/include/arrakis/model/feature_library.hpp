#pragma once

#include <string>
#include <string_view>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace arrakis::model::features {

inline constexpr std::string_view kSchemaVersion{"features-v3.3"};

struct Bar final {
    std::string date;
    double open{};
    double high{};
    double low{};
    double close{};
    double volume{};
};

struct News final {
    double sentiment{};
    double sentiment_stddev{};
    double article_count{};
    double novelty{};
    double holding_sentiment{};
    double embedding[8]{};
    bool available{};
};

struct NamedValue final { std::string name; double value{}; std::string family; };

// Values at row i use bars [0,i] only. The supported information timestamp is
// after the official close on date i; news must have been published by that cutoff.
[[nodiscard]] std::vector<NamedValue> calculate(const std::vector<Bar>& bars,
                                                 std::size_t i,
                                                 const News& news = {});
[[nodiscard]] const std::vector<std::pair<std::string, std::string>>& schema();
[[nodiscard]] std::string schema_hash();
[[nodiscard]] double release_lagged_value(const std::map<std::string, double>& observations,
                                          const std::string& prediction_date,
                                          int conservative_lag_days);

} // namespace arrakis::model::features
