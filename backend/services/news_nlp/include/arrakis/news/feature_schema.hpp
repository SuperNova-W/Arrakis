#pragma once

#include <array>
#include <cstddef>
#include <iomanip>
#include <openssl/evp.h>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace arrakis::news {

inline constexpr std::string_view kCombinedFeatureSchemaHash{"xlk-combined-features-v2"};
inline constexpr std::string_view kNewsFeatureSchemaHash{"xlk-news-features-v1"};
inline constexpr std::string_view kFinbertDailyAggregationVersion{"finbert-daily-news-aggregation-v1"};
inline constexpr std::string_view kLogitsOnlyNewsFeatureSchemaHash{
    "xlk-news-logits-only-features-v3"
};
inline constexpr std::string_view kLogitsOnlyCombinedFeatureSchemaHash{
    "xlk-logits-only-combined-features-v3"
};

inline constexpr std::array<std::string_view, 9> kMarketFeatureNames{
    "ret_1", "ret_3", "ret_6", "volatility_6", "volume_mean_6", "rel_volume",
    "rsi_14", "spy_ret_1", "sector_spy_diff"};

inline constexpr std::array<std::string_view, 27> kNewsFeatureNames{
    "article_count", "positive_proportion", "neutral_proportion", "negative_proportion",
    "average_sentiment", "max_positive_sentiment", "max_negative_sentiment", "sentiment_stddev",
    "time_decayed_sentiment", "entity_weighted_sentiment", "holding_sentiment", "abnormal_news_volume",
    "article_novelty", "source_weighted_sentiment", "cross_article_disagreement", "sector_breadth",
    "macro_news_count", "news_coverage", "news_freshness_hours", "embedding_0", "embedding_1",
    "embedding_2", "embedding_3", "embedding_4", "embedding_5", "embedding_6", "embedding_7"};

inline constexpr std::size_t kMarketFeatureCount = kMarketFeatureNames.size();
inline constexpr std::size_t kNewsFeatureCount = kNewsFeatureNames.size();
inline constexpr std::size_t kCombinedFeatureCount = kMarketFeatureCount + kNewsFeatureCount;

// Combined news features include eight dimensions from the pooled FinBERT
// output. Keep the logits-only shape separate so legacy data cannot masquerade
// as an embedding-backed feature vector.
inline constexpr std::array<std::string_view, 19> kLogitsOnlyNewsFeatureNames{
    "article_count", "positive_proportion", "neutral_proportion", "negative_proportion",
    "average_sentiment", "max_positive_sentiment", "max_negative_sentiment", "sentiment_stddev",
    "time_decayed_sentiment", "entity_weighted_sentiment", "holding_sentiment", "abnormal_news_volume",
    "article_novelty", "source_weighted_sentiment", "cross_article_disagreement", "sector_breadth",
    "macro_news_count", "news_coverage", "news_freshness_hours"};

inline constexpr std::size_t kLogitsOnlyNewsFeatureCount = kLogitsOnlyNewsFeatureNames.size();
inline constexpr std::size_t kLogitsOnlyCombinedFeatureCount =
    kMarketFeatureCount + kLogitsOnlyNewsFeatureCount;

[[nodiscard]] inline std::vector<std::string> combined_feature_names() {
    std::vector<std::string> names;
    names.reserve(kCombinedFeatureCount);
    for (const auto name : kMarketFeatureNames) names.emplace_back(name);
    for (const auto name : kNewsFeatureNames) names.emplace_back(name);
    return names;
}

[[nodiscard]] inline std::string feature_names_sha256(const std::vector<std::string>& names) {
    std::string canonical_order;
    for (const auto& name : names) {
        canonical_order += name;
        canonical_order.push_back('\n');
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_Digest(canonical_order.data(), canonical_order.size(), digest.data(), &digest_length,
                   EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error{"Could not hash ordered feature names"};
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

[[nodiscard]] inline const std::string& combined_feature_names_sha256() {
    static const auto hash = feature_names_sha256(combined_feature_names());
    return hash;
}

[[nodiscard]] inline std::vector<std::string> logits_only_combined_feature_names() {
    std::vector<std::string> names;
    names.reserve(kLogitsOnlyCombinedFeatureCount);
    for (const auto name : kMarketFeatureNames) names.emplace_back(name);
    for (const auto name : kLogitsOnlyNewsFeatureNames) names.emplace_back(name);
    return names;
}

[[nodiscard]] inline std::vector<double> combine_feature_values(
    std::span<const double> market_values, std::span<const double> news_values) {
    if (market_values.size() != kMarketFeatureCount || news_values.size() != kNewsFeatureCount) {
        throw std::invalid_argument{"XLK combined feature vector has an invalid component length"};
    }
    std::vector<double> values;
    values.reserve(kCombinedFeatureCount);
    values.insert(values.end(), market_values.begin(), market_values.end());
    values.insert(values.end(), news_values.begin(), news_values.end());
    return values;
}

}  // namespace arrakis::news
