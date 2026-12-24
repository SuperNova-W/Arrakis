#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace arrakis::news {

inline constexpr std::string_view kNewsThemeMethodologyVersion{"headline-body-keyword-themes-v1"};

struct ArticleTheme final {
    std::string theme;
    std::string label;
    std::vector<std::string> matched_terms;
};

struct NewsThemeArticle final {
    std::string article_id;
    double sentiment_score{};
    std::vector<ArticleTheme> themes;
};

struct AggregatedNewsTheme final {
    std::string theme;
    std::string label;
    std::vector<std::string> article_ids;
    std::vector<std::string> matched_terms;
    double mean_sentiment_score{};
};

[[nodiscard]] std::vector<ArticleTheme> extract_article_themes(
    std::string_view headline, std::string_view body);

[[nodiscard]] std::vector<AggregatedNewsTheme> aggregate_news_themes(
    const std::vector<NewsThemeArticle>& articles);

}  // namespace arrakis::news
