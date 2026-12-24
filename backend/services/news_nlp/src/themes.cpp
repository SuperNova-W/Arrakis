#include "arrakis/news/themes.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace arrakis::news {
namespace {

struct ThemeDefinition final {
    std::string_view key;
    std::string_view label;
    std::vector<std::string_view> terms;
};

const std::array<ThemeDefinition, 10>& definitions() {
    static const std::array<ThemeDefinition, 10> value{{
        {"artificial_intelligence", "Artificial intelligence",
         {"artificial intelligence", "generative ai", "machine learning", "large language model",
          "large language models", "llm", "llms", "ai"}},
        {"semiconductors", "Semiconductors",
         {"semiconductor", "semiconductors", "chip", "chips", "foundry", "wafer", "gpu", "gpus"}},
        {"cloud_computing", "Cloud computing",
         {"cloud", "hyperscaler", "hyperscalers", "data center", "data centers", "datacenter"}},
        {"cybersecurity", "Cybersecurity",
         {"cybersecurity", "cyber attack", "cyberattack", "ransomware", "data breach"}},
        {"software_services", "Software and services",
         {"software", "saas", "subscription", "subscriptions"}},
        {"consumer_demand", "Consumer demand",
         {"consumer spending", "retail sales", "ecommerce", "e-commerce", "same store sales"}},
        {"digital_payments", "Digital payments",
         {"digital payment", "digital payments", "payment volume", "card spending", "transaction volume"}},
        {"regulation_legal", "Regulation and legal",
         {"regulation", "regulatory", "antitrust", "lawsuit", "legislation", "compliance"}},
        {"rates_inflation", "Rates and inflation",
         {"inflation", "interest rate", "interest rates", "federal reserve", "fed rate", "treasury yield"}},
        {"energy_transition", "Energy transition",
         {"renewable energy", "solar power", "wind power", "electric vehicle", "electric vehicles",
          "battery storage"}},
    }};
    return value;
}

std::vector<std::string> tokens(std::string_view text) {
    std::vector<std::string> output;
    std::string current;
    bool in_tag = false;
    for (const char input_character : text) {
        const auto raw = static_cast<unsigned char>(input_character);
        const auto character = input_character;
        if (character == '<') {
            in_tag = true;
            if (!current.empty()) {
                output.push_back(std::move(current));
                current.clear();
            }
            continue;
        }
        if (character == '>' && in_tag) {
            in_tag = false;
            continue;
        }
        if (in_tag) continue;
        if (std::isalnum(raw) != 0) {
            current.push_back(static_cast<char>(std::tolower(raw)));
        } else if (!current.empty()) {
            output.push_back(std::move(current));
            current.clear();
        }
    }
    if (!current.empty()) output.push_back(std::move(current));
    return output;
}

std::vector<std::string> tokens(const std::string_view first, const std::string_view second) {
    auto output = tokens(first);
    auto suffix = tokens(second);
    output.insert(output.end(), std::make_move_iterator(suffix.begin()), std::make_move_iterator(suffix.end()));
    return output;
}

bool contains_phrase(const std::vector<std::string>& text, const std::string_view phrase) {
    const auto phrase_tokens = tokens(phrase);
    if (phrase_tokens.empty() || phrase_tokens.size() > text.size()) return false;
    return std::search(text.begin(), text.end(), phrase_tokens.begin(), phrase_tokens.end()) != text.end();
}

}  // namespace

std::vector<ArticleTheme> extract_article_themes(const std::string_view headline, const std::string_view body) {
    const auto text_tokens = tokens(headline, body);
    std::vector<ArticleTheme> output;
    for (const auto& definition : definitions()) {
        ArticleTheme theme{std::string{definition.key}, std::string{definition.label}, {}};
        for (const auto term : definition.terms) {
            if (contains_phrase(text_tokens, term)) theme.matched_terms.emplace_back(term);
        }
        if (!theme.matched_terms.empty()) {
            std::sort(theme.matched_terms.begin(), theme.matched_terms.end());
            output.push_back(std::move(theme));
        }
    }
    return output;
}

std::vector<AggregatedNewsTheme> aggregate_news_themes(const std::vector<NewsThemeArticle>& articles) {
    struct Accumulator final {
        std::string label;
        std::set<std::string, std::less<>> article_ids;
        std::set<std::string, std::less<>> terms;
        double sentiment_total{};
    };
    std::map<std::string, Accumulator, std::less<>> accumulated;
    for (const auto& article : articles) {
        for (const auto& theme : article.themes) {
            auto& entry = accumulated[theme.theme];
            entry.label = theme.label;
            entry.article_ids.insert(article.article_id);
            entry.terms.insert(theme.matched_terms.begin(), theme.matched_terms.end());
            entry.sentiment_total += article.sentiment_score;
        }
    }

    std::vector<AggregatedNewsTheme> output;
    output.reserve(accumulated.size());
    for (auto& [key, entry] : accumulated) {
        AggregatedNewsTheme theme;
        theme.theme = key;
        theme.label = std::move(entry.label);
        theme.article_ids.assign(entry.article_ids.begin(), entry.article_ids.end());
        theme.matched_terms.assign(entry.terms.begin(), entry.terms.end());
        theme.mean_sentiment_score = entry.article_ids.empty()
            ? 0.0
            : entry.sentiment_total / static_cast<double>(entry.article_ids.size());
        output.push_back(std::move(theme));
    }
    std::sort(output.begin(), output.end(), [](const AggregatedNewsTheme& left, const AggregatedNewsTheme& right) {
        if (left.article_ids.size() != right.article_ids.size()) return left.article_ids.size() > right.article_ids.size();
        return left.theme < right.theme;
    });
    return output;
}

}  // namespace arrakis::news
