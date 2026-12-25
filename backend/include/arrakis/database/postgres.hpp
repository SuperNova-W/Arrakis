#pragma once

#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/database/daily_bars.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace arrakis::database {

struct DatabaseConfig {
    std::string connection_string;
    std::size_t pool_size{4};
    int connect_timeout_seconds{5};
    std::string synchronous_commit{"on"};
    std::optional<int> commit_delay_us;
    std::optional<int> commit_siblings;
};

struct PostgresDurabilitySettings final {
    std::string server_version;
    std::string fsync;
    std::string synchronous_commit;
    std::string full_page_writes;
    std::string wal_level;
    std::string statement_timeout;
    std::string lock_timeout;
    std::string idle_in_transaction_session_timeout;
    std::string commit_delay;
    std::string commit_siblings;
};

struct EtfMetadata {
    std::string symbol;
    std::string name;
    std::string category;
    bool active{true};
};

struct NewsArticle final {
    std::string article_id;
    std::string canonical_url;
    std::string source_id;
    std::string headline;
    std::string body;
    std::chrono::sys_time<std::chrono::milliseconds> published_at{};
    std::chrono::sys_time<std::chrono::milliseconds> retrieved_at{};
    double novelty_score{1.0};
    double positive_probability{};
    double neutral_probability{};
    double negative_probability{};
    double sentiment_score{};
    std::vector<std::string> entities;
};

struct StoredNewsEnrichment final {
    NewsArticle article;
    std::string normalized_content_hash;
    std::string model_version;
    std::string tokenizer_version;
    std::string feature_schema_hash;
    std::vector<double> pooled_embedding;
};

struct StoredNewsArticle final {
    NewsArticle article;
    std::string normalized_content_hash;
};

struct NewsFeatureSnapshot final {
    std::string symbol;
    std::string trading_date;
    std::string cutoff_timestamp;
    std::string latest_eligible_article_at;
    std::string coverage_status;
    std::string feature_schema_hash;
    std::string features_json;
    std::string missing_source_warnings_json;
    std::vector<NewsArticle> articles;
};

struct StoredResearchSignal final {
    std::string source_event_id;
    std::string symbol;
    std::string trading_date;
    std::string generated_at;
    std::string run_kind;
    std::string cutoff_timestamp;
    std::string coverage_status;
    int article_count{};
    bool model_validated{};
    std::string feature_schema_hash;
    std::string document_json;
};

enum class AdmissionDisposition {
  admitted_to_bar,
  late_side_output,
  exact_duplicate,
  rejected_malformed
};

struct BarOutput final {
    std::string event_id;
    std::string topic;
    std::string key;
    std::vector<std::byte> payload;
};

struct AggregationOutput final {
    BarOutput output;
    std::int64_t through_offset{};
};

struct AggregationCheckpointBatchRecord final {
    std::int64_t source_offset{};
    std::optional<market::NormalizedTrade> trade;
    std::vector<std::byte> normalized_trade_payload;
    std::string semantic_payload_sha256;
    bool retain_unfinalized_trade{};
    AdmissionDisposition disposition{AdmissionDisposition::admitted_to_bar};
    std::string disposition_reason;
    std::string occurrence_id;
    std::optional<BarOutput> auxiliary_output;
};

struct AggregationCheckpointBatch final {
    std::vector<AggregationCheckpointBatchRecord> records;
    std::vector<bar_aggregator::MarketBar> one_minute;
    std::vector<bar_aggregator::MarketBar> five_minute;
    std::vector<AggregationOutput> outputs;
    std::vector<std::string> finalized_occurrence_ids;
    std::vector<bar_aggregator::BarAggregatorSymbolState> all_symbol_states;
    std::string watermark_candidate_state{"{}"};
};

struct ProcessedFeatureBarId final {
    std::string event_id;
    std::int64_t event_time_unix_ms{};
};

struct AggregationCheckpointKey final {
    std::string stream_id;
    std::string consumer_group;
    std::string input_topic;
    std::int32_t partition{};
    std::int64_t initial_next_offset{};
    std::string owner_token;
    std::int64_t owner_epoch{};
    std::int32_t checkpoint_version{1};
    std::string config_fingerprint;
};

struct AggregationCheckpoint final {
    AggregationCheckpointKey key;
    std::int64_t processed_next_offset{};
    std::vector<bar_aggregator::BarAggregatorSymbolState> symbols;
    std::vector<std::vector<std::byte>> unfinalized_trade_payloads;
    std::vector<std::int64_t> unfinalized_source_offsets;
    std::string watermark_candidate_state;
};

struct AggregationAdmission final {
  std::int64_t source_offset{};
  std::string occurrence_id;
  AdmissionDisposition disposition{AdmissionDisposition::admitted_to_bar};
  std::string reason;
};

class ExistingAggregationOccurrence final : public std::runtime_error {
public:
    ExistingAggregationOccurrence()
        : std::runtime_error("capture occurrence already exists in the durable aggregation ledger") {}
};

// A provider changed a story at a URL whose original text already has immutable features.
class NewsArticleRevised final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class PostgresPool final {
public:
    explicit PostgresPool(DatabaseConfig config);
    ~PostgresPool();
    PostgresPool(const PostgresPool&) = delete;
    PostgresPool& operator=(const PostgresPool&) = delete;

    [[nodiscard]] bool healthy() const;
    [[nodiscard]] bool schema_ready() const;
    [[nodiscard]] PostgresDurabilitySettings durability_settings() const;
    void persist_bars(const std::vector<bar_aggregator::MarketBar>& one_minute,
                      const std::vector<bar_aggregator::MarketBar>& five_minute,
                      const std::vector<BarOutput>& outputs = {});
    [[nodiscard]] bool persist_late_trade_intent(
        const bar_aggregator::DeduplicationEntry& occurrence, const BarOutput& output);
    void prune_stream_recovery_state(std::size_t trade_id_window_minutes) const;
    [[nodiscard]] std::vector<bar_aggregator::DeduplicationEntry> recent_trade_event_ids(
        std::size_t window_minutes, std::size_t maximum_entries) const;
    [[nodiscard]] std::unordered_map<std::string, std::uint64_t> finalized_bar_frontiers() const;
    [[nodiscard]] std::vector<bar_aggregator::MarketBar> incomplete_five_minute_seed_bars() const;
    [[nodiscard]] std::vector<bar_aggregator::MarketBar> incomplete_five_minute_seed_bars(
        const AggregationCheckpointKey& key) const;
    [[nodiscard]] std::int64_t claim_aggregation_partition(
        AggregationCheckpointKey& key);
    [[nodiscard]] AggregationCheckpoint load_aggregation_checkpoint(
        const AggregationCheckpointKey& key, std::size_t maximum_unfinalized_records,
        std::size_t maximum_unfinalized_payload_bytes) const;
    [[nodiscard]] bool aggregation_occurrence_exists(
        const AggregationCheckpointKey &key, std::string_view occurrence_id,
        std::string_view symbol,
        std::string_view semantic_payload_sha256) const;
    void persist_aggregation_transition(
        const AggregationCheckpointKey &key, std::int64_t processed_next_offset,
        std::int64_t expected_prior_next_offset,
        const bar_aggregator::BarAggregatorSymbolState &symbol_state,
        const market::NormalizedTrade &trade,
        std::span<const std::byte> normalized_trade_payload,
        std::string_view semantic_payload_sha256, std::int64_t source_offset,
        bool retain_unfinalized_trade,
        const std::vector<bar_aggregator::MarketBar> &one_minute,
        const std::vector<bar_aggregator::MarketBar> &five_minute,
        const std::vector<BarOutput> &outputs,
        const std::vector<std::string> &finalized_occurrence_ids,
        const std::vector<bar_aggregator::BarAggregatorSymbolState>
            &all_symbol_states = {},
        std::string_view watermark_candidate_state = "{}",
        AdmissionDisposition disposition =
            AdmissionDisposition::admitted_to_bar,
        std::string_view disposition_reason =
            "accepted into event-time aggregation");
    void persist_aggregation_batch_transition(
        const AggregationCheckpointKey &key, std::int64_t processed_next_offset,
        std::int64_t expected_prior_next_offset,
        const AggregationCheckpointBatch &batch);
    void persist_aggregation_auxiliary_transition(
        const AggregationCheckpointKey &key, std::int64_t processed_next_offset,
        std::int64_t expected_prior_next_offset, const BarOutput &output,
        AdmissionDisposition disposition =
            AdmissionDisposition::rejected_malformed,
        std::string_view disposition_reason = "malformed or unsupported input",
        std::string_view occurrence_id = {});
    void advance_duplicate_aggregation_checkpoint(
        const AggregationCheckpointKey &key, std::int64_t processed_next_offset,
        std::int64_t expected_prior_next_offset,
        const market::NormalizedTrade &trade,
        std::string_view semantic_payload_sha256, std::int64_t source_offset);
    [[nodiscard]] std::vector<AggregationAdmission>
    aggregation_admissions(const AggregationCheckpointKey &key,
                           std::int64_t through_offset) const;
    [[nodiscard]] std::vector<BarOutput>
    pending_bar_outputs(std::size_t limit) const;
    void mark_bar_outputs_published(const std::vector<std::string>& event_ids);
    void mark_aggregation_outputs_published(const AggregationCheckpointKey& key,
                                            const std::vector<std::string>& event_ids);
    [[nodiscard]] std::vector<AggregationOutput> pending_aggregation_outputs(
        const AggregationCheckpointKey& key, std::int64_t max_through_offset, std::size_t limit) const;
    [[nodiscard]] std::vector<ProcessedFeatureBarId> feature_processed_bar_ids(
        std::string_view symbol, std::int64_t from_unix_ms) const;
    void mark_feature_bars_processed(const std::vector<bar_aggregator::MarketBar>& bars);
    void prune_feature_processed_bars(std::size_t retention_days = 30);
    [[nodiscard]] std::vector<EtfMetadata> list_etfs() const;
    [[nodiscard]] std::optional<bar_aggregator::MarketBar> latest_bar(
        std::string_view symbol, std::string_view interval) const;
    [[nodiscard]] std::vector<bar_aggregator::MarketBar> bars(
        std::string_view symbol,
        std::string_view interval,
        std::optional<std::chrono::sys_time<std::chrono::milliseconds>> from,
        std::optional<std::chrono::sys_time<std::chrono::milliseconds>> to,
        std::size_t limit) const;
    [[nodiscard]] std::vector<DailyMarketBar> daily_market_bars(
        std::string_view symbol, std::int64_t cutoff_unix_ms, std::size_t lookback_days = 45) const;
    // Idempotent backfill of true end-of-day OHLCV bars (see src/daily_bar_loader.cpp).
    // Returns the number of rows sent to the database.
    std::size_t upsert_daily_bars(const std::vector<DailyBarRecord>& bars, std::string_view source);
    // Returns the article_id of the stored row, which differs from
    // article.article_id when the URL or content hash already exists.
    [[nodiscard]] StoredNewsArticle persist_news_article(
        const NewsArticle& article, std::string_view normalized_content_hash,
        const std::vector<std::string>& entities, std::string_view provenance_json);
    void persist_news_entities(std::string_view article_id, const std::vector<std::string>& entities);
    void persist_news_features(std::string_view article_id, std::string_view model_version,
                               std::string_view tokenizer_version, double positive_probability,
                               double neutral_probability, double negative_probability, double sentiment_score,
                               std::string_view embedding_json, std::string_view feature_schema_hash,
                               double inference_latency_ms);
    [[nodiscard]] std::vector<StoredNewsEnrichment> news_enrichment_history(
        std::string_view symbol, std::int64_t window_start_unix_ms,
        std::int64_t cutoff_unix_ms,
        std::size_t maximum_records = 100000U,
        std::size_t maximum_payload_bytes = 256U * 1024U * 1024U) const;
    [[nodiscard]] std::vector<NewsArticle> news_articles_at_cutoff(
        std::string_view symbol, std::int64_t window_start_unix_ms,
        std::int64_t cutoff_unix_ms, std::size_t limit) const;
    void persist_daily_news_features(std::string_view symbol, std::string_view trading_date,
                                     std::string_view cutoff_timestamp, std::string_view latest_article_timestamp,
                                     std::string_view feature_schema_hash, std::string_view features_json,
                                     int article_count, std::string_view coverage_status,
                                     std::string_view missing_warnings_json);
    void persist_research_signal(std::string_view source_event_id, std::string_view symbol,
                                 std::string_view trading_date, std::string_view run_kind,
                                 std::string_view cutoff_timestamp, std::string_view window_start_timestamp,
                                 std::string_view coverage_status, int article_count, bool model_validated,
                                 std::string_view feature_schema_hash, std::string_view document_json);
    [[nodiscard]] NewsFeatureSnapshot news_snapshot(std::string_view symbol, std::string_view trading_date,
                                                    std::size_t article_limit = 20,
                                                    bool latest_on_or_before = false) const;
    [[nodiscard]] std::optional<StoredResearchSignal> research_signal(
        std::string_view symbol, std::string_view trading_date,
        bool latest_on_or_before = false) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] DatabaseConfig database_config_from_environment();

}  // namespace arrakis::database
