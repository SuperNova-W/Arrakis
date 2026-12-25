#include "arrakis/database/postgres.hpp"
#include "arrakis/news/aggregation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace std::chrono;

std::int64_t unix_ms(const sys_days day, const hours offset = hours{0}) {
    return duration_cast<milliseconds>((day + offset).time_since_epoch()).count();
}

void require(const bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool close(const double actual, const double expected) {
    return std::abs(actual - expected) < 1.0e-9;
}

bool has_company(const std::vector<std::string>& entities) {
    for (const auto& entity : entities) if (entity.starts_with("company:")) return true;
    return false;
}
}  // namespace

int main() {
    try {
        arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
        const auto durability = database.durability_settings();
        require(!durability.server_version.empty() && !durability.wal_level.empty() &&
                    !durability.statement_timeout.empty() && !durability.lock_timeout.empty() &&
                    !durability.idle_in_transaction_session_timeout.empty(),
                "PostgreSQL effective durability/timeout settings were not captured");
        require(durability.fsync == "on" && durability.synchronous_commit == "on" &&
                    durability.full_page_writes == "on",
                "isolated PostgreSQL fixture did not expose durable effective settings");
        const year_month_day date{year{2026}, month{9}, day{8}};
        const auto start = unix_ms(sys_days{date}, hours{4});
        const auto cutoff = unix_ms(sys_days{date}, hours{20});
        const auto restored = database.news_enrichment_history("XLK", start, cutoff);
        require(restored.size() == 2U, "recovery query included out-of-window or incomplete articles");
        require(restored[0].article.article_id == "opening-boundary" &&
                    restored[1].article.article_id == "eligible",
                "recovery query did not preserve deterministic publication order");
        require(restored[1].normalized_content_hash == "hash1", "recovery omitted the content hash");
        require(restored[1].feature_schema_hash == arrakis::news::kNewsFeatureSchemaHash,
                "recovery omitted the FinBERT feature schema version");
        require(restored[1].article.entities == std::vector<std::string>{"company:MSFT", "company:NVDA", "XLK"},
                "recovery did not reconstruct typed article entities");
        require(restored[1].pooled_embedding.size() == 8U && restored[1].pooled_embedding[0] == 1.0 &&
                    restored[1].pooled_embedding[7] == 8.0,
                "recovery did not load the eight trained embedding dimensions");
        const auto within_selected_payload_budget = database.news_enrichment_history(
            "XLK", start, cutoff, 10U, 4096U);
        require(within_selected_payload_budget.size() == restored.size(),
                "recovery rejected data that fits the selected bounded transfer representation");
        bool row_bound_rejected = false;
        try { static_cast<void>(database.news_enrichment_history("XLK", start, cutoff, 1U, 1024U * 1024U)); }
        catch (const std::runtime_error&) { row_bound_rejected = true; }
        require(row_bound_rejected, "news recovery did not enforce its row bound before materialization");
        bool byte_bound_rejected = false;
        try { static_cast<void>(database.news_enrichment_history("XLK", start, cutoff, 10U, 1U)); }
        catch (const std::runtime_error&) { byte_bound_rejected = true; }
        require(byte_bound_rejected, "news recovery did not enforce its payload byte bound before materialization");

        auto changed_story = restored[1].article;
        changed_story.article_id = "eligible-revision";
        changed_story.headline = "Revised eligible story";
        changed_story.body = "changed text";
        bool changed_story_rejected = false;
        try {
            static_cast<void>(database.persist_news_article(
                changed_story, "hash1-revised", {"XLK"}, "{}"));
        } catch (const arrakis::database::NewsArticleRevised&) { changed_story_rejected = true; }
        require(changed_story_rejected, "same-URL revised story did not fail closed");

        auto syndication = restored[1].article;
        syndication.article_id = "eligible-syndicated-next-day";
        syndication.canonical_url = "https://example.com/syndicated-next-day";
        syndication.published_at = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{unix_ms(sys_days{year{2026}/month{9}/9}, hours{15})}};
        const auto canonical = database.persist_news_article(syndication, "hash1", {"XLK"}, "{}");
        require(canonical.article.article_id == "eligible" && canonical.normalized_content_hash == "hash1" &&
                    canonical.article.canonical_url == "https://example.com/eligible" &&
                    canonical.article.published_at == restored[1].article.published_at,
                "syndicated content did not return immutable canonical metadata: id=" + canonical.article.article_id +
                    " hash=" + canonical.normalized_content_hash + " url=" + canonical.article.canonical_url +
                    " pub=" + std::to_string(canonical.article.published_at.time_since_epoch().count()) +
                    " expected_pub=" + std::to_string(restored[1].article.published_at.time_since_epoch().count()));
        require(database.news_enrichment_history("XLK", unix_ms(sys_days{year{2026}/month{9}/9}, hours{4}),
                    unix_ms(sys_days{year{2026}/month{9}/9}, hours{20})).empty(),
                "next-day syndicated content became eligible using its noncanonical publication time");

        // The enricher keeps each delivery's own sector, so a shared story must retain all of them.
        const auto shared = database.persist_news_article(syndication, "hash1", {"XLF"}, "{}");
        require(shared.article.article_id == "eligible" &&
                    std::ranges::find(shared.article.entities, "XLF") != shared.article.entities.end() &&
                    std::ranges::find(shared.article.entities, "XLK") != shared.article.entities.end(),
                "a story shared by two sectors did not keep both");

        const auto citations = database.news_articles_at_cutoff("XLK", start, cutoff, 20);
        require(citations.size() == 2U && citations[0].article_id == "eligible" &&
                    citations[1].article_id == "opening-boundary",
                "citation query did not apply the exact event-time window or deterministic ordering");
        require(citations[0].entities == std::vector<std::string>{"company:MSFT", "company:NVDA"},
                "citation query did not preserve the point-in-time company entity list");

        std::vector<arrakis::news::EnrichedArticle> aggregate_input;
        aggregate_input.reserve(restored.size());
        for (const auto& item : restored) {
            arrakis::news::Article article{
                item.article.article_id, item.article.canonical_url, item.normalized_content_hash,
                item.article.source_id, item.article.headline, item.article.body,
                item.article.published_at.time_since_epoch().count(),
                item.article.retrieved_at.time_since_epoch().count(), "en", item.article.entities};
            arrakis::news::EnrichedFeature feature{
                item.article.article_id, item.model_version, item.tokenizer_version,
                item.article.positive_probability, item.article.neutral_probability,
                item.article.negative_probability, item.article.sentiment_score,
                item.pooled_embedding, 1.0, cutoff};
            aggregate_input.push_back({article, feature, 1.0, has_company(article.entity_ids), false, true});
        }
        const auto aggregate = arrakis::news::aggregate_daily("2026-09-08", cutoff, std::move(aggregate_input), start);
        require(aggregate.values.size() == arrakis::news::kNewsFeatureCount, "restored aggregate has the wrong schema size");
        require(close(aggregate.values[0], 2.0) && close(aggregate.values[4], 0.55) &&
                    close(aggregate.values[19], 1.5) && close(aggregate.values[20], 2.5),
                "restored articles did not reproduce the persisted daily aggregation inputs");
        std::cout << "PASS: persisted FinBERT inputs restore an equivalent daily news aggregate\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "news-enricher-recovery-test: " << error.what() << '\n';
        return 1;
    }
}
