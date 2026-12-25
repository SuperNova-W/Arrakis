#include "arrakis/database/postgres.hpp"
#include "arrakis/news/aggregation.hpp"
#include "arrakis/news/finbert.hpp"
#include "arrakis/news/market_window.hpp"
#include "arrakis/news/market_features.hpp"
#include "arrakis/serialization/news_serialization.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "arrakis/runtime/metrics.hpp"
#include "arrakis/observability/stage_trace.hpp"
#include "news_daily_features.pb.h"

#include <boost/json.hpp>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <csignal>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
volatile std::sig_atomic_t running = 1;
void stop(int) { running = 0; }
std::string env(const char* name, std::string fallback = {}) { const char* value = std::getenv(name); return value == nullptr ? std::move(fallback) : std::string(value); }
std::int64_t env_int(const char* name, std::int64_t fallback) { const auto value = env(name); return value.empty() ? fallback : std::stoll(value); }
bool contains(const std::vector<std::string>& values, std::string_view target) { for (const auto& value : values) if (value == target) return true; return false; }
// Train/serve parity: build_xlk_combined_dataset marks every training article
// entity_weight=1.0, holding_related=true, sector_related=true, macro_related=false,
// because each one is by construction a point-in-time XLK constituent article.
// The live path must classify the same way, so an article counts as holding-related
// exactly when news-ingestion tagged it with a resolved constituent.
bool has_company_entity(const std::vector<std::string>& values) {
    for (const auto& value : values) if (value.starts_with("company:")) return true;
    return false;
}

struct TrainingFeatureStats final {
  std::vector<std::string> names;
  std::vector<double> means;
  std::vector<double> standard_deviations;
  std::size_t rows{};
};

std::vector<std::string> split_csv(const std::string& line) {
  std::vector<std::string> cells;
  std::size_t begin = 0;
  for (;;) {
    const auto comma = line.find(',', begin);
    cells.push_back(line.substr(begin, comma == std::string::npos ? comma : comma - begin));
    if (comma == std::string::npos) return cells;
    begin = comma + 1;
  }
}

TrainingFeatureStats load_training_stats(const std::filesystem::path& path) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("cannot open sector training features: " + path.string());
  std::string line;
  if (!std::getline(input, line)) throw std::runtime_error("empty sector training features: " + path.string());
  const auto header = split_csv(line);
  const auto expected_names = arrakis::news::combined_feature_names();
  std::vector<std::size_t> columns;
  columns.reserve(expected_names.size());
  for (const auto& name : expected_names) {
    const auto found = std::find(header.begin(), header.end(), name);
    if (found == header.end()) throw std::runtime_error("training features missing column " + name + " in " + path.string());
    columns.push_back(static_cast<std::size_t>(std::distance(header.begin(), found)));
  }
  TrainingFeatureStats stats;
  stats.names = expected_names;
  stats.means.assign(expected_names.size(), 0.0);
  std::vector<double> m2(expected_names.size(), 0.0);
  while (std::getline(input, line)) {
    if (line.empty()) continue;
    const auto cells = split_csv(line);
    if (cells.size() < header.size()) throw std::runtime_error("short row in sector training features: " + path.string());
    ++stats.rows;
    for (std::size_t index = 0; index < columns.size(); ++index) {
      const double value = std::stod(cells[columns[index]]);
      const double delta = value - stats.means[index];
      stats.means[index] += delta / static_cast<double>(stats.rows);
      m2[index] += delta * (value - stats.means[index]);
    }
  }
  if (stats.rows == 0) throw std::runtime_error("no training rows in " + path.string());
  stats.standard_deviations.resize(expected_names.size());
  for (std::size_t index = 0; index < expected_names.size(); ++index)
    stats.standard_deviations[index] = std::sqrt(m2[index] / static_cast<double>(stats.rows));
  return stats;
}

std::string json_string(std::string_view value) {
  std::string escaped;
  for (const char character : value) {
    if (character == '"' || character == '\\') escaped.push_back('\\');
    if (static_cast<unsigned char>(character) >= 0x20) escaped.push_back(character);
  }
  return escaped;
}
std::size_t retained_article_payload_bytes(
    const arrakis::news::Article& article, const arrakis::news::EnrichedFeature& feature) {
    std::size_t bytes = sizeof(arrakis::news::EnrichedArticle) + sizeof(arrakis::news::Article) +
        sizeof(arrakis::news::EnrichedFeature);
    const auto add = [&](const std::size_t value) {
        if (value > std::numeric_limits<std::size_t>::max() - bytes)
            throw std::overflow_error("news aggregate retained-byte estimate overflow");
        bytes += value;
    };
    add(article.article_id.capacity());
    add(article.canonical_url.capacity());
    add(article.normalized_content_hash.capacity());
    add(article.source_id.capacity());
    add(article.headline.capacity());
    add(article.body.capacity());
    add(article.language.capacity());
    if (article.entity_ids.capacity() > std::numeric_limits<std::size_t>::max() / sizeof(std::string))
        throw std::overflow_error("news aggregate entity-vector byte estimate overflow");
    add(article.entity_ids.capacity() * sizeof(std::string));
    for (const auto& entity : article.entity_ids) add(entity.capacity());
    add(feature.article_id.capacity());
    add(feature.model_version.capacity());
    add(feature.tokenizer_version.capacity());
    if (feature.pooled_embedding.capacity() > std::numeric_limits<std::size_t>::max() / sizeof(double))
        throw std::overflow_error("news aggregate embedding byte estimate overflow");
    add(feature.pooled_embedding.capacity() * sizeof(double));
    return bytes;
}
void commit_or_log(arrakis::streaming::KafkaConsumer& consumer,
                   const arrakis::streaming::KafkaRecord& record,
                   arrakis::runtime::Metrics& metrics) {
    arrakis::runtime::ScopedMetricsTimer timer(metrics, "news_enricher_offset_commit_seconds");
    if (!consumer.commit(record)) {
        std::cerr << "{\"service\":\"news-enricher\",\"event\":\"offset_commit_deferred\",\"partition\":"
                  << record.partition << ",\"offset\":" << record.offset << "}\n";
        metrics.increment("news_enricher_offset_commit_deferred_total");
    } else {
        metrics.increment("news_enricher_input_offsets_committed_total");
    }
}
std::string embedding_json(const std::vector<double>& values) { boost::json::array output; for (const auto value : values) output.push_back(value); return boost::json::serialize(output); }
using PredictionWindow = arrakis::news::MarketWindow;

PredictionWindow current_window() {
    const auto now = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
    return arrakis::news::market_window_at(now);
}

std::string iso_from_ms(std::int64_t value) {
    const auto time = std::chrono::time_point_cast<std::chrono::seconds>(
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{value}});
    const std::time_t raw_time = std::chrono::system_clock::to_time_t(time);
    std::tm utc_time{};
#if defined(_WIN32)
    gmtime_s(&utc_time, &raw_time);
#else
    gmtime_r(&raw_time, &utc_time);
#endif
    std::ostringstream output;
    output << std::put_time(&utc_time, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}
}

int main() {
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try {
        std::vector<std::string> target_symbols;
        const auto configured_symbols = env("NEWS_TARGET_SYMBOLS", env("NEWS_TARGET_SYMBOL", "XLK"));
        std::string configured_symbol;
        for (const auto character : configured_symbols) {
            if (character == ',' || character == ' ' || character == '\t') {
                if (!configured_symbol.empty()) { target_symbols.push_back(configured_symbol); configured_symbol.clear(); }
            } else {
                configured_symbol.push_back(character);
            }
        }
        if (!configured_symbol.empty()) target_symbols.push_back(configured_symbol);
        if (target_symbols.empty()) throw std::invalid_argument("NEWS_TARGET_SYMBOLS must contain at least one ETF");
        const auto is_target = [&](const std::string& symbol) {
            return contains(target_symbols, symbol);
        };
        arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
        arrakis::news::FinbertSession finbert(env("ARRAKIS_FINBERT_ONNX_PATH"), env("ARRAKIS_FINBERT_VOCAB_PATH"), env("ARRAKIS_FINBERT_VERSION", "finbert-v1"), env("ARRAKIS_FINBERT_TOKENIZER_VERSION", "finbert-tokenizer-v1"), static_cast<std::size_t>(std::stoul(env("ARRAKIS_FINBERT_MAX_TOKENS", "128"))), true);
        arrakis::streaming::KafkaConsumer consumer(env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092"), env("NEWS_CONSUMER_GROUP", "news-enricher-all-sectors"), env("NEWS_RAW_TOPIC", "news.raw.articles"));
        arrakis::streaming::KafkaProducer producer(env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092"), "news-enricher-v1");
        const auto metrics_port = env_int("NEWS_ENRICHER_METRICS_PORT", 9106);
        if (metrics_port <= 0 || metrics_port > 65535)
            throw std::invalid_argument("NEWS_ENRICHER_METRICS_PORT must be between 1 and 65535");
        arrakis::runtime::Metrics metrics;
        arrakis::runtime::MetricsServer metrics_server(metrics, static_cast<std::uint16_t>(metrics_port));
        metrics.set("arrakis_service_ready", 0);
        metrics.set("news_enricher_consumer_lag_available", 0);
        const auto aggregate_capacity_value = env_int("NEWS_ENRICHER_MAX_AGGREGATE_ARTICLES", 100000);
        if (aggregate_capacity_value <= 0)
            throw std::invalid_argument("NEWS_ENRICHER_MAX_AGGREGATE_ARTICLES must be positive");
        if (aggregate_capacity_value > std::numeric_limits<std::int32_t>::max())
            throw std::invalid_argument("NEWS_ENRICHER_MAX_AGGREGATE_ARTICLES exceeds the event article-count field");
        const auto aggregate_capacity = static_cast<std::size_t>(aggregate_capacity_value);
        metrics.set("news_enricher_aggregate_article_capacity", aggregate_capacity_value);
        const auto aggregate_bytes_value = env_int("NEWS_ENRICHER_MAX_AGGREGATE_BYTES_PER_SYMBOL", 268435456);
        if (aggregate_bytes_value <= 0)
            throw std::invalid_argument("NEWS_ENRICHER_MAX_AGGREGATE_BYTES_PER_SYMBOL must be positive");
        const auto aggregate_bytes_capacity = static_cast<std::size_t>(aggregate_bytes_value);
        metrics.set("news_enricher_aggregate_bytes_per_symbol_capacity", aggregate_bytes_value);
        const auto configured_cutoff = env_int("NEWS_PREDICTION_CUTOFF_UNIX_MS", 0);
        const auto configured_date = env("NEWS_TRADING_DATE");
        const auto configured_cutoff_iso = env("NEWS_PREDICTION_CUTOFF_ISO");
        const bool fixed_window = configured_cutoff > 0 && !configured_date.empty() && !configured_cutoff_iso.empty();
        const auto configured_window = [&] {
            const auto close_unix_ms = arrakis::news::eastern_midnight_unix_ms(configured_date) +
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::hours{16}).count();
            return PredictionWindow{
                configured_cutoff, configured_date, configured_cutoff_iso, configured_cutoff >= close_unix_ms};
        };
        const auto startup_window = fixed_window
            ? configured_window()
            : current_window();
        const auto configured_window_start = env_int("NEWS_PREDICTION_WINDOW_START_UNIX_MS", 0);
        if (configured_window_start > 0 && !fixed_window)
            throw std::invalid_argument("NEWS_PREDICTION_WINDOW_START_UNIX_MS is only valid with a fixed replay window");
        const auto window_start_for = [&](const PredictionWindow& window) {
            return arrakis::news::market_window_start_unix_ms(window, configured_window_start);
        };
        const auto startup_window_start = window_start_for(startup_window);
        const std::filesystem::path training_dir{
            env("ARRAKIS_SECTOR_TRAINING_DIR", "data/fnspid/sector_training")};
        std::unordered_map<std::string, TrainingFeatureStats> training_stats;
        for (const auto& symbol : target_symbols) {
          const auto path = training_dir / (symbol + ".csv");
          training_stats.emplace(symbol, load_training_stats(path));
        }
        const bool run_once = env("NEWS_ENRICHER_ONCE") == "true";
        // Live mode republishes provisional intraday features as prices move. The
        // post-close signal of record stays with the one-shot daily job, which
        // uses official daily bars.
        const auto refresh_seconds = env_int("NEWS_ENRICHER_REFRESH_SECONDS", 0);
        if (refresh_seconds < 0) throw std::invalid_argument("NEWS_ENRICHER_REFRESH_SECONDS must not be negative");
        const bool live_mode = refresh_seconds > 0;
        if (live_mode && (run_once || fixed_window))
            throw std::invalid_argument("NEWS_ENRICHER_REFRESH_SECONDS cannot be combined with a one-shot or fixed window");
        const auto idle_polls_before_exit = static_cast<std::size_t>(env_int("NEWS_ENRICHER_IDLE_POLLS", 10));
        std::unordered_map<std::string, std::vector<arrakis::news::EnrichedArticle>> aggregates;
        std::unordered_map<std::string, std::size_t> aggregate_retained_bytes;
        std::string aggregate_date = startup_window.trading_date;
        for (const auto& symbol : target_symbols) {
            auto& restored = aggregates[symbol];
            const auto persisted = database.news_enrichment_history(
                symbol, startup_window_start, startup_window.cutoff_unix_ms,
                aggregate_capacity, aggregate_bytes_capacity);
            if (persisted.size() > aggregate_capacity)
                throw std::runtime_error("restored news aggregate exceeds NEWS_ENRICHER_MAX_AGGREGATE_ARTICLES for " + symbol);
            restored.reserve(persisted.size());
            for (const auto& item : persisted) {
                if (item.model_version != finbert.model_version() ||
                    item.tokenizer_version != finbert.tokenizer_version() ||
                    item.feature_schema_hash != arrakis::news::kNewsFeatureSchemaHash ||
                    item.pooled_embedding.size() < 8U) {
                    throw std::runtime_error("cannot restore news aggregation with incompatible FinBERT artifacts for " + symbol);
                }
                arrakis::news::Article article{
                    item.article.article_id, item.article.canonical_url, item.normalized_content_hash,
                    item.article.source_id, item.article.headline, item.article.body,
                    item.article.published_at.time_since_epoch().count(),
                    item.article.retrieved_at.time_since_epoch().count(), "en", item.article.entities};
                arrakis::news::EnrichedFeature feature{
                    item.article.article_id, item.model_version, item.tokenizer_version,
                    item.article.positive_probability, item.article.neutral_probability,
                    item.article.negative_probability, item.article.sentiment_score,
                    item.pooled_embedding, 1.0, startup_window.cutoff_unix_ms};
                const auto retained_bytes = retained_article_payload_bytes(article, feature);
                if (retained_bytes > aggregate_bytes_capacity - aggregate_retained_bytes[symbol])
                    throw std::runtime_error("restored news aggregate exceeds NEWS_ENRICHER_MAX_AGGREGATE_BYTES_PER_SYMBOL for " + symbol);
                aggregate_retained_bytes[symbol] += retained_bytes;
                restored.push_back({article, feature, 1.0, has_company_entity(article.entity_ids), false, true});
            }
        }
        metrics.set("arrakis_service_ready", 1);
        struct PublishedInputs {
          std::string trading_date;
          std::vector<double> market_values;
          std::size_t article_count{};
          bool operator==(const PublishedInputs &) const = default;
        };
        std::unordered_map<std::string, PublishedInputs> last_published;
        const auto persist_daily = [&](const PredictionWindow &window,
                                       const std::string &symbol) -> bool {
          if (live_mode && !arrakis::news::regular_session_open(window)) return false;
          arrakis::runtime::ScopedMetricsTimer daily_timer(
              metrics, "news_enricher_daily_feature_assembly_seconds");
          auto &aggregate = aggregates[symbol];
          const auto daily = arrakis::news::aggregate_daily(
              window.trading_date, window.cutoff_unix_ms, aggregate,
              window_start_for(window));
          std::vector<arrakis::database::DailyMarketBar> target_bars;
          std::vector<arrakis::database::DailyMarketBar> spy_bars;
          {
            arrakis::runtime::ScopedMetricsTimer database_timer(
                metrics, "news_enricher_postgres_query_seconds");
            target_bars =
                database.daily_market_bars(symbol, window.cutoff_unix_ms);
            spy_bars = database.daily_market_bars("SPY", window.cutoff_unix_ms);
          }
          std::vector<arrakis::news::MarketDay> xlk_days;
          std::vector<arrakis::news::MarketDay> spy_days;
          xlk_days.reserve(target_bars.size());
          spy_days.reserve(spy_bars.size());
          for (const auto &bar : target_bars)
            xlk_days.push_back({bar.trading_date, bar.close, bar.volume});
          for (const auto &bar : spy_bars)
            spy_days.push_back({bar.trading_date, bar.close, bar.volume});
          const auto market_values = arrakis::news::market_feature_vector(
              xlk_days, spy_days, window.trading_date);
          if (!market_values)
            return false;
          // Unchanged inputs keep their old timestamp, so a stalled feed is visible.
          PublishedInputs inputs{window.trading_date, *market_values, aggregate.size()};
          if (live_mode && last_published[symbol] == inputs) return true;
          const auto& baseline = training_stats.at(symbol);
          const auto combined_values = arrakis::news::combine_feature_values(*market_values, daily.values);
          std::ostringstream drift;
          drift << "{\"service\":\"news-enricher\",\"event\":\"feature_drift\",\"symbol\":\""
                << json_string(symbol) << "\",\"trading_date\":\"" << json_string(window.trading_date)
                << "\",\"aggregation_version\":\"" << arrakis::news::kFinbertDailyAggregationVersion
                << "\",\"training_rows\":" << baseline.rows << ",\"features\":[";
          for (std::size_t index = 0; index < combined_values.size(); ++index) {
            if (index != 0) drift << ',';
            const double scale = std::max(baseline.standard_deviations[index], 1e-9);
            const double z_score = (combined_values[index] - baseline.means[index]) / scale;
            drift << "{\"name\":\"" << json_string(baseline.names[index])
                  << "\",\"live\":" << combined_values[index]
                  << ",\"training_mean\":" << baseline.means[index]
                  << ",\"training_stddev\":" << baseline.standard_deviations[index]
                  << ",\"z_score\":" << z_score << '}';
            metrics.set("news_feature_drift_zscore_milli{symbol=\"" + symbol + "\",feature=\"" +
                        baseline.names[index] + "\"}", static_cast<std::int64_t>(std::llround(z_score * 1000.0)));
          }
          drift << "]}";
          std::cerr << drift.str() << '\n';
          const auto latest_iso =
              daily.latest_article_unix_ms > 0
                  ? iso_from_ms(daily.latest_article_unix_ms)
                  : std::string{};
          const auto features_json = daily.to_combined_json(*market_values);
          {
            arrakis::runtime::ScopedMetricsTimer database_timer(
                metrics, "news_enricher_postgres_persist_seconds");
            database.persist_daily_news_features(
                symbol, window.trading_date, window.cutoff_iso, latest_iso,
                std::string{arrakis::news::kCombinedFeatureSchemaHash},
                features_json, static_cast<int>(aggregate.size()),
                daily.coverage_status, "[]");
          }
          metrics.increment("news_enricher_daily_features_persisted_total");
          const auto start_unix_ms =
              arrakis::news::eastern_midnight_unix_ms(window.trading_date);
          const auto event_id = symbol + ":" + window.trading_date + ":" +
                                std::to_string(window.cutoff_unix_ms) + ":" +
                                std::to_string(daily.latest_article_unix_ms) +
                                ":" + std::to_string(aggregate.size());
          for (const auto &item : aggregate) {
            arrakis::observability::stage_trace().link(
                event_id, item.article.article_id,
                "news_article_to_daily_features");
          }
          arrakis::observability::stage_trace().mark(
              event_id, "daily_news_features_persist");
          ::market::events::v1::NewsDailyFeatures snapshot_event;
          auto *metadata = snapshot_event.mutable_metadata();
          metadata->set_event_id(event_id);
          metadata->set_event_time_unix_ms(window.cutoff_unix_ms);
          metadata->set_produced_time_unix_ms(
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count());
          metadata->set_producer("news-enricher-v1");
          metadata->set_schema_version("news-daily-features-v1");
          snapshot_event.set_symbol(symbol);
          snapshot_event.set_trading_date(window.trading_date);
          snapshot_event.set_cutoff_unix_ms(window.cutoff_unix_ms);
          snapshot_event.set_window_start_unix_ms(start_unix_ms);
          snapshot_event.set_run_kind(window.session_closed ? "post_close"
                                                            : "intraday");
          snapshot_event.set_coverage_status(daily.coverage_status);
          snapshot_event.set_article_count(
              static_cast<std::int32_t>(aggregate.size()));
          snapshot_event.set_feature_schema_hash(
              std::string{arrakis::news::kCombinedFeatureSchemaHash});
          const auto feature_names = arrakis::news::combined_feature_names();
          snapshot_event.set_feature_names_sha256(
              arrakis::news::combined_feature_names_sha256());
          const auto feature_values = arrakis::news::combine_feature_values(
              *market_values, daily.values);
          for (std::size_t index = 0; index < feature_names.size(); ++index) {
            snapshot_event.add_feature_names(feature_names[index]);
            snapshot_event.add_feature_values(feature_values[index]);
          }
          std::string serialized_snapshot;
          if (!snapshot_event.SerializeToString(&serialized_snapshot)) {
            throw std::runtime_error(
                "could not serialize daily news feature snapshot");
          }
          {
            arrakis::runtime::ScopedMetricsTimer publish_timer(
                metrics, "news_enricher_daily_kafka_publish_seconds");
            producer.publish(
                env("NEWS_DAILY_FEATURES_TOPIC", "news.daily.features"),
                symbol + ":" + window.trading_date,
                std::as_bytes(std::span{serialized_snapshot.data(),
                                        serialized_snapshot.size()}));
            producer.flush(std::chrono::seconds{5});
          }
          metrics.increment(
              "news_enricher_daily_feature_events_published_total");
          arrakis::observability::stage_trace().mark(
              event_id, "daily_news_features_publish",
              "daily_news_features_persist");
          last_published[symbol] = std::move(inputs);
          return true;
        };
        const auto dead_letter = [&](const arrakis::streaming::KafkaRecord &record,
                                     const std::string &code, const std::string &reason) {
          const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
          const auto dead = arrakis::streaming::serialize_dead_letter(
              "news-enricher", record.payload, code, reason, now, record.topic,
              record.partition, record.offset, record.key);
          const auto event_id = "news-enricher:dead-letter:" + record.topic + ":" +
                                std::to_string(record.partition) + ":" +
                                std::to_string(record.offset);
          producer.publish(env("NEWS_DEAD_LETTER_TOPIC", "dead-letter.events"), event_id, dead);
          producer.flush(std::chrono::seconds{5});
          metrics.increment("news_enricher_articles_dead_lettered_total");
        };
        std::size_t idle_polls = 0;
        std::string finalized_date;
        auto next_refresh = std::chrono::steady_clock::now();
        while (running != 0) {
          if (live_mode && std::chrono::steady_clock::now() >= next_refresh) {
            next_refresh = std::chrono::steady_clock::now() + std::chrono::seconds{refresh_seconds};
            const auto window = current_window();
            if (aggregate_date != window.trading_date) {
              aggregates.clear();
              aggregate_retained_bytes.clear();
              aggregate_date = window.trading_date;
            }
            for (const auto &symbol : target_symbols)
              static_cast<void>(persist_daily(window, symbol));
            metrics.increment("news_enricher_live_refreshes_total");
          }
          const auto record =
              [&] {
                arrakis::runtime::ScopedMetricsTimer poll_timer(metrics, "news_enricher_kafka_poll_seconds");
                return consumer.poll(std::chrono::milliseconds{1000});
              }();
          if (!record) {
            try {
              const auto lag = consumer.estimated_lag();
              if (lag) {
                metrics.set(
                    "news_enricher_consumer_lag_messages_estimate",
                    static_cast<std::int64_t>(std::min(
                        lag->messages,
                        static_cast<std::uint64_t>(
                            std::numeric_limits<std::int64_t>::max()))));
                metrics.set("news_enricher_consumer_lag_available", 1);
              } else
                metrics.set("news_enricher_consumer_lag_available", 0);
            } catch (...) {
              metrics.set("news_enricher_consumer_lag_available", 0);
            }
            // A new Kafka group can return empty polls while joining the
            // group. A one-shot replay must not interpret that startup
            // window as proof that the input topic is drained.
            if (run_once && !consumer.assigned()) {
              idle_polls = 0;
              continue;
            }
            ++idle_polls;
            if (run_once && idle_polls >= idle_polls_before_exit) {
              const auto window =
                  fixed_window ? configured_window() : current_window();
              if (aggregate_date != window.trading_date) {
                aggregates.clear();
                aggregate_retained_bytes.clear();
                aggregate_date = window.trading_date;
              }
              bool all_features_ready = true;
              for (const auto &symbol : target_symbols) {
                all_features_ready =
                    persist_daily(window, symbol) && all_features_ready;
              }
              if (!all_features_ready) {
                throw std::runtime_error(
                    "persisted end-of-day market bars are not ready for " +
                    window.trading_date);
              }
              producer.flush(std::chrono::seconds{10});
              metrics.set("arrakis_service_ready", 0);
              return EXIT_SUCCESS;
            }
            if (!run_once && !live_mode && idle_polls >= std::max<std::size_t>(
                                               1U, idle_polls_before_exit)) {
              idle_polls = 0;
              const auto window = current_window();
              if (window.session_closed &&
                  aggregate_date == window.trading_date &&
                  finalized_date != window.trading_date) {
                bool all_features_ready = true;
                for (const auto &symbol : target_symbols) {
                  all_features_ready =
                      persist_daily(window, symbol) && all_features_ready;
                }
                if (all_features_ready) {
                  producer.flush(std::chrono::seconds{10});
                  finalized_date = window.trading_date;
                }
              }
            }
            continue;
          }
          idle_polls = 0;
          metrics.increment("news_enricher_input_records_total");
          arrakis::runtime::ScopedMetricsTimer record_timer(
              metrics, "news_enricher_record_processing_seconds");
          arrakis::news::Article article;
          try {
            article = arrakis::news::deserialize_article(record->payload);
          } catch (const std::exception &error) {
            dead_letter(*record, "invalid_news_article", error.what());
            commit_or_log(consumer, *record, metrics);
            continue;
          }
          arrakis::observability::stage_trace().mark(article.article_id,
                                                     "news_article_consume");

          const auto window =
              fixed_window ? configured_window() : current_window();
          if (aggregate_date != window.trading_date) {
            aggregates.clear();
            aggregate_retained_bytes.clear();
            aggregate_date = window.trading_date;
          }
          std::string target_symbol;
          for (const auto &entity : article.entity_ids) {
            if (is_target(entity)) {
              target_symbol = entity;
              break;
            }
          }
          const auto window_start = window_start_for(window);
          if (article.published_at_unix_ms > window.cutoff_unix_ms ||
              article.published_at_unix_ms < window_start ||
              target_symbol.empty()) {
            const auto reason =
                article.published_at_unix_ms > window.cutoff_unix_ms
                    ? "after_cutoff"
                : article.published_at_unix_ms < window_start
                    ? "before_window"
                    : "no_target_etf_entity";
            std::cerr << "{\"service\":\"news-enricher\",\"event\":\"article_"
                         "skipped\",\"reason\":\""
                      << reason << "\",\"published_at_unix_ms\":"
                      << article.published_at_unix_ms
                      << ",\"window_start_unix_ms\":" << window_start
                      << ",\"cutoff_unix_ms\":" << window.cutoff_unix_ms
                      << "}\n";
            metrics.increment("news_enricher_articles_skipped_total");
            commit_or_log(consumer, *record, metrics);
            continue;
          }
          const auto incoming_article_id = article.article_id;
          arrakis::database::NewsArticle database_article{
              article.article_id,
              article.canonical_url,
              article.source_id,
              article.headline,
              article.body,
              std::chrono::sys_time<std::chrono::milliseconds>{
                  std::chrono::milliseconds{article.published_at_unix_ms}},
              std::chrono::sys_time<std::chrono::milliseconds>{
                  std::chrono::milliseconds{article.retrieved_at_unix_ms}},
              1.0,
              0.0,
              0.0,
              0.0,
              0.0,
              article.entity_ids};
          arrakis::database::StoredNewsArticle stored_article;
          try {
            arrakis::runtime::ScopedMetricsTimer database_timer(
                metrics, "news_enricher_postgres_persist_seconds");
            boost::json::object provenance;
            provenance["source_id"] = article.source_id;
            provenance["kafka_topic"] = record->topic;
            provenance["kafka_partition"] = record->partition;
            provenance["kafka_offset"] = record->offset;
            provenance["load_source"] = env("ARRAKIS_LOAD_SOURCE", "live");
            stored_article = database.persist_news_article(
                database_article, article.normalized_content_hash,
                article.entity_ids, boost::json::serialize(provenance));
          } catch (const arrakis::database::NewsArticleRevised &error) {
            // Keep the original evidence; retrying the edited story can never succeed.
            dead_letter(*record, "revised_news_article", error.what());
            commit_or_log(consumer, *record, metrics);
            continue;
          }
          arrakis::observability::stage_trace().mark(incoming_article_id,
                                                     "news_article_persist");
          arrakis::news::Article canonical_article{
              stored_article.article.article_id,
              stored_article.article.canonical_url,
              stored_article.normalized_content_hash,
              stored_article.article.source_id,
              stored_article.article.headline,
              stored_article.article.body,
              stored_article.article.published_at.time_since_epoch().count(),
              stored_article.article.retrieved_at.time_since_epoch().count(),
              "en",
              stored_article.article.entities};
          // A story shared by several sectors is delivered once per sector. Keep the
          // sector of this delivery; the stored row lists every sector.
          if (!contains(canonical_article.entity_ids, target_symbol))
            throw std::runtime_error("stored news article lost its ETF entity for " + target_symbol);
          article = std::move(canonical_article);
          const bool canonical_in_window =
              article.published_at_unix_ms >= window_start &&
              article.published_at_unix_ms <= window.cutoff_unix_ms;
          if (!canonical_in_window)
            metrics.increment(
                "news_enricher_canonical_reuse_outside_window_total");
          const auto outputs = [&] {
            arrakis::runtime::ScopedMetricsTimer inference_timer(
                metrics, "news_enricher_finbert_inference_seconds");
            return finbert.infer({article.headline + "\n" + article.body});
          }();
          arrakis::observability::stage_trace().mark(
              article.article_id, "finbert_inference", "news_article_persist");
          if (outputs.size() != 1)
            throw std::runtime_error(
                "FinBERT returned an unexpected batch size");
          const auto &output = outputs.front();
          const arrakis::news::EnrichedFeature feature{
              stored_article.article.article_id,
              finbert.model_version(),
              finbert.tokenizer_version(),
              output.positive_probability,
              output.neutral_probability,
              output.negative_probability,
              output.sentiment_score,
              output.pooled_embedding,
              1.0,
              window.cutoff_unix_ms};
          auto &aggregate = aggregates[target_symbol];
          const bool seen_content = std::any_of(
              aggregate.begin(), aggregate.end(), [&](const auto &item) {
                return item.article.normalized_content_hash ==
                       article.normalized_content_hash;
              });
          std::size_t canonical_retained_bytes{};
          if (!seen_content && canonical_in_window) {
            if (aggregate.size() >= aggregate_capacity)
              throw std::runtime_error("news aggregate reached "
                                       "NEWS_ENRICHER_MAX_AGGREGATE_ARTICLES; "
                                       "refusing silent article loss");
            canonical_retained_bytes =
                retained_article_payload_bytes(article, feature);
            constexpr std::size_t stored_id_allowance = 64U;
            if (stored_id_allowance > std::numeric_limits<std::size_t>::max() -
                                          canonical_retained_bytes)
              throw std::overflow_error(
                  "canonical news aggregate byte allowance overflow");
            canonical_retained_bytes += stored_id_allowance;
            if (canonical_retained_bytes >
                aggregate_bytes_capacity -
                    aggregate_retained_bytes[target_symbol])
              throw std::runtime_error(
                  "canonical news article exceeds "
                  "NEWS_ENRICHER_MAX_AGGREGATE_BYTES_PER_SYMBOL");
          }
          {
            arrakis::runtime::ScopedMetricsTimer database_timer(
                metrics, "news_enricher_postgres_persist_seconds");
            database.persist_news_features(
                stored_article.article.article_id, finbert.model_version(),
                finbert.tokenizer_version(), output.positive_probability,
                output.neutral_probability, output.negative_probability,
                output.sentiment_score, embedding_json(output.pooled_embedding),
                "xlk-news-features-v1", 0.0);
          }
          arrakis::observability::stage_trace().mark(article.article_id,
                                                     "news_nlp_feature_persist",
                                                     "finbert_inference");
          std::cerr << "{\"service\":\"news-enricher\",\"event\":\"article_"
                       "enriched\",\"symbol\":\""
                    << target_symbol << "\",\"published_at_unix_ms\":"
                    << article.published_at_unix_ms << "}\n";
          // Train/serve parity: build_xlk_combined_dataset keeps one article
          // per sector and content hash, so a syndicated copy must not count
          // twice.
          if (!seen_content && canonical_in_window) {
            aggregate.push_back({article, feature, 1.0,
                                 has_company_entity(article.entity_ids), false,
                                 true});
            aggregate_retained_bytes[target_symbol] += canonical_retained_bytes;
            static_cast<void>(persist_daily(window, target_symbol));
          }
          const auto enriched =
              arrakis::news::serialize_enriched_feature(feature);
          {
            arrakis::runtime::ScopedMetricsTimer publish_timer(
                metrics, "news_enricher_kafka_publish_seconds");
            producer.publish(
                env("NEWS_ENRICHED_TOPIC", "news.enriched.features"),
                target_symbol, enriched);
            producer.flush(std::chrono::seconds{5});
          }
          metrics.increment("news_enricher_articles_enriched_total");
          arrakis::observability::stage_trace().mark(
              article.article_id, "enriched_feature_publish",
              "news_nlp_feature_persist");
          commit_or_log(consumer, *record, metrics);
        }
        metrics.set("arrakis_service_ready", 0);
        producer.flush(std::chrono::seconds{10});
        metrics.increment("news_enricher_graceful_shutdown_total");
    } catch (const std::exception& error) { std::cerr << "{\"service\":\"news-enricher\",\"fatal\":\"" << error.what() << "\"}\n"; return EXIT_FAILURE; }
    return EXIT_SUCCESS;
}
