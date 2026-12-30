#include "feature_engine/config.hpp"
#include "feature_engine/feature_engine.hpp"
#include "feature_engine/serialization.hpp"
#include "arrakis/database/postgres.hpp"
#include "arrakis/runtime/metrics.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/offset_frontier.hpp"
#include "arrakis/observability/stage_trace.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace {
volatile std::sig_atomic_t running = 1;
// Matches the producer's delivery.timeout.ms so a short broker restart is ridden out in place.
constexpr std::chrono::seconds kPublishTimeout{30};

void stop(int) { running = 0; }

std::string env(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return value == nullptr ? fallback : value;
}

bool valid_bar(const arrakis::bar_aggregator::MarketBar& bar, std::string& code) {
    if (bar.symbol.empty()) { code = "empty_symbol"; return false; }
    if (bar.interval != "5m") { code = "unsupported_interval"; return false; }
    if (bar.bar_start.time_since_epoch().count() <= 0 || bar.bar_end.time_since_epoch().count() <= 0 || bar.bar_end <= bar.bar_start) { code = "invalid_timestamp"; return false; }
    if (!(std::isfinite(bar.open) && std::isfinite(bar.high) && std::isfinite(bar.low) && std::isfinite(bar.close)) || bar.open <= 0 || bar.high <= 0 || bar.low <= 0 || bar.close <= 0) { code = "invalid_price"; return false; }
    if (!std::isfinite(bar.volume) || bar.volume < 0) { code = "invalid_volume"; return false; }
    if (bar.low > bar.high || bar.open < bar.low || bar.open > bar.high || bar.close < bar.low || bar.close > bar.high) { code = "invalid_ohlc"; return false; }
    if (bar.event_id.empty()) { code = "missing_event_id"; return false; }
    return true;
}

std::string alignment_key(std::int64_t timestamp_ms) {
    return "alignment:" + std::to_string(timestamp_ms);
}

arrakis::feature_engine::Timestamp wall_clock_timestamp() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
}

}  // namespace

int main() {
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try {
        const auto config = arrakis::feature_engine::load_config(
            env("ARRAKIS_FEATURE_CONFIG", "config/feature_engine.json"));
        arrakis::feature_engine::SectorFeatureEngine engine(config.features);
        auto symbols = config.features.sector_symbols;
        symbols.insert(symbols.end(), config.features.context_symbols.begin(), config.features.context_symbols.end());
        const std::unordered_set<std::string> allowed_symbols(symbols.begin(), symbols.end());
        arrakis::runtime::Metrics metrics;
        arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
        const auto processed_bar_retention = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::hours{24 * static_cast<std::int64_t>(config.features.processed_bar_retention_days)});
        const auto startup_time = wall_clock_timestamp();
        const auto processed_bar_cutoff = startup_time - processed_bar_retention;
        database.prune_feature_processed_bars(config.features.processed_bar_retention_days);
        arrakis::feature_engine::EventIdCache processed_bar_ids(
            processed_bar_retention, config.features.maximum_processed_bar_ids);
        const auto seen_event_retention = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::minutes{static_cast<std::int64_t>(config.features.deduplication_window_minutes)});
        arrakis::feature_engine::EventIdCache seen_event_ids(
            seen_event_retention, config.features.maximum_seen_event_ids);
        for (const auto& symbol : symbols) {
            const auto history = database.bars(
                symbol, "5m", std::nullopt, std::nullopt, config.features.maximum_history_bars);
            engine.restore_history(symbol, history);
            const auto processed = database.feature_processed_bar_ids(
                symbol, processed_bar_cutoff.time_since_epoch().count());
            for (const auto& entry : processed) {
                static_cast<void>(processed_bar_ids.insert(entry.event_id,
                    arrakis::feature_engine::Timestamp{
                        std::chrono::milliseconds{entry.event_time_unix_ms}}));
            }
        }
        metrics.set("feature_processed_bar_id_cache_capacity",
                    static_cast<std::int64_t>(processed_bar_ids.maximum_entries()));
        metrics.set("feature_processed_bar_id_cache_entries",
                    static_cast<std::int64_t>(processed_bar_ids.size()));
        metrics.set("feature_processed_bar_ids_restored",
                    static_cast<std::int64_t>(processed_bar_ids.size()));
        metrics.set("feature_seen_event_id_cache_capacity",
                    static_cast<std::int64_t>(config.features.maximum_seen_event_ids));
        metrics.set("feature_seen_event_id_cache_entries",
                    static_cast<std::int64_t>(seen_event_ids.size()));
        metrics.set("feature_restored_history_bars", static_cast<std::int64_t>(
            std::accumulate(symbols.begin(), symbols.end(), std::size_t{0}, [&](std::size_t count, const auto& symbol) {
                return count + engine.history_size(symbol);
            })));
        arrakis::feature_engine::TimestampAlignmentBuffer buffer(std::move(symbols), config.context_wait_timeout);

        arrakis::runtime::MetricsServer metrics_server(metrics, config.metrics_port);
        const auto brokers = env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092");
        arrakis::streaming::KafkaConsumer consumer(brokers, config.consumer_group, config.input_topic, true);
        arrakis::streaming::KafkaProducer producer(brokers, "feature-engine-v1");
        arrakis::streaming::OffsetCommitFrontier commit_frontier;
        metrics.set("kafka_consumer_lag_available", 0);
        auto next_lag_refresh = std::chrono::steady_clock::time_point{};
        auto next_processed_bar_prune = std::chrono::steady_clock::now() + std::chrono::hours(1);
        std::uint64_t observed_transient_errors = 0;

        const auto refresh_consumer_lag = [&] {
            const auto now = std::chrono::steady_clock::now();
            if (now < next_lag_refresh) return;
            next_lag_refresh = now + std::chrono::seconds(5);
            try {
                const auto lag = consumer.estimated_lag();
                if (!lag) {
                    metrics.set("kafka_consumer_lag_messages_estimate", 0);
                    metrics.set("kafka_consumer_lag_partitions_estimated", 0);
                    metrics.set("kafka_consumer_lag_partitions_assigned", 0);
                    metrics.set("kafka_consumer_lag_available", 0);
                    return;
                }
                const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
                metrics.set("kafka_consumer_lag_messages_estimate", static_cast<std::int64_t>(std::min(lag->messages, maximum)));
                metrics.set("kafka_consumer_lag_partitions_estimated", static_cast<std::int64_t>(lag->partitions));
                metrics.set("kafka_consumer_lag_partitions_assigned", static_cast<std::int64_t>(lag->assigned_partitions));
                metrics.set("kafka_consumer_lag_available", 1);
            } catch (const std::exception&) {
                metrics.increment("kafka_consumer_lag_query_failures_total");
                metrics.set("kafka_consumer_lag_messages_estimate", 0);
                metrics.set("kafka_consumer_lag_partitions_estimated", 0);
                metrics.set("kafka_consumer_lag_partitions_assigned", 0);
                metrics.set("kafka_consumer_lag_available", 0);
            }
        };
        std::unordered_map<std::int64_t, std::vector<arrakis::streaming::KafkaRecord>> pending;
        std::int64_t latest_seen_event_time = 0;

        const auto commit_ready_offsets = [&] {
            for (const auto& position : commit_frontier.ready()) {
                if (!consumer.commit_position(config.input_topic, position.partition, position.next_offset)) {
                    metrics.increment("kafka_offset_commit_deferrals_total");
                    continue;
                }
                commit_frontier.mark_committed(position);
            }
        };

        const auto observe_source_latency = [&](const std::string& metric_name,
                                                std::uint64_t source_received_timestamp_ms,
                                                std::int64_t checkpoint_timestamp_ms) {
            if (source_received_timestamp_ms == 0 ||
                source_received_timestamp_ms > static_cast<std::uint64_t>(checkpoint_timestamp_ms)) {
                metrics.increment("feature_source_latency_unavailable_total");
                return;
            }
            const auto age_ms = static_cast<std::uint64_t>(checkpoint_timestamp_ms) -
                source_received_timestamp_ms;
            constexpr std::uint64_t maximum_observed_age_ms = 60ULL * 60ULL * 1000ULL;
            if (age_ms > maximum_observed_age_ms) {
                metrics.increment("feature_source_latency_out_of_window_total");
                return;
            }
            metrics.observe_seconds(metric_name, static_cast<double>(age_ms) / 1000.0);
        };

        const auto publish_error = [&](const arrakis::streaming::KafkaRecord& record,
                                       std::string_view code, std::string_view description,
                                       std::span<const std::byte> payload,
                                       const std::vector<std::string>& missing_symbols = {}) {
            const auto error_event = arrakis::feature_engine::serialize_error(
                record, "feature-engine", code, description, payload, missing_symbols);
            producer.publish(config.dead_letter_topic, record.key, error_event);
            producer.flush(kPublishTimeout);
            metrics.increment("feature_bars_rejected_total");
        };

        const auto prune_processed_bar_ids = [&](const arrakis::feature_engine::Timestamp now) {
            const auto removed = processed_bar_ids.prune(now);
            metrics.increment("feature_processed_bar_ids_pruned_total",
                              static_cast<std::uint64_t>(removed));
            metrics.set("feature_processed_bar_id_cache_entries",
                        static_cast<std::int64_t>(processed_bar_ids.size()));
        };

        const auto prepare_processed = [&](const std::vector<arrakis::streaming::KafkaRecord>& records) {
            std::vector<arrakis::bar_aggregator::MarketBar> bars;
            bars.reserve(records.size());
            prune_processed_bar_ids(wall_clock_timestamp());
            for (const auto& source : records) {
                bars.push_back(arrakis::streaming::deserialize_bar(source.payload));
            }
            try {
                processed_bar_ids.ensure_capacity(bars.size());
            } catch (const arrakis::feature_engine::EventIdCacheCapacityExceeded&) {
                metrics.increment("feature_processed_bar_id_cache_capacity_failures_total");
                throw std::runtime_error("processed-bar ID cache reached its configured capacity");
            }
            return bars;
        };

        const auto remember_processed = [&](const std::vector<arrakis::bar_aggregator::MarketBar>& bars) {
            for (const auto& bar : bars) {
                static_cast<void>(processed_bar_ids.insert(bar.event_id, bar.bar_end));
            }
            metrics.set("feature_processed_bar_id_cache_entries",
                        static_cast<std::int64_t>(processed_bar_ids.size()));
        };

        while (running != 0) {
            const auto steady_now = std::chrono::steady_clock::now();
            if (steady_now >= next_processed_bar_prune) {
                prune_processed_bar_ids(wall_clock_timestamp());
                try {
                    database.prune_feature_processed_bars(config.features.processed_bar_retention_days);
                    next_processed_bar_prune = steady_now + std::chrono::hours(1);
                } catch (const std::exception&) {
                    metrics.increment("feature_processed_bar_prune_failures_total");
                    next_processed_bar_prune = steady_now + std::chrono::minutes(1);
                }
            }
            const auto record = consumer.poll(std::chrono::milliseconds(250));
            const auto transient_errors = consumer.transient_errors();
            if (transient_errors > observed_transient_errors) {
                metrics.increment("kafka_consumer_transient_errors_total",
                                  transient_errors - observed_transient_errors);
                observed_transient_errors = transient_errors;
            }
            refresh_consumer_lag();
            const auto now = std::chrono::steady_clock::now();
            for (auto& expired : buffer.expire(now)) {
                const auto timestamp = expired.event_time.time_since_epoch().count();
                const auto pending_it = pending.find(timestamp);
                if (pending_it == pending.end() || pending_it->second.empty()) continue;

                const auto error_event = arrakis::feature_engine::serialize_error(
                    pending_it->second.front(), "feature-engine", "incomplete_context",
                    "alignment timeout", pending_it->second.front().payload, expired.missing_symbols);
                const auto processed_bars = prepare_processed(pending_it->second);
                producer.publish(config.error_topic, "", error_event);
                producer.flush(kPublishTimeout);
                database.mark_feature_bars_processed(processed_bars);
                remember_processed(processed_bars);
                commit_frontier.release(alignment_key(timestamp));
                pending.erase(pending_it);
                metrics.increment("feature_events_incomplete_context_total");
                metrics.set("feature_pending_alignment_buckets", static_cast<std::int64_t>(pending.size()));
                commit_ready_offsets();
            }

            if (!record) {
                commit_ready_offsets();
                producer.poll_events(std::chrono::milliseconds(0));
                continue;
            }
            const auto consumed_at = arrakis::observability::stage_stamp();
            arrakis::runtime::ScopedMetricsTimer processing_timer(metrics, "feature_engine_processing_seconds");
            if (commit_frontier.already_committed(*record)) {
                metrics.increment("kafka_committed_replays_skipped_total");
                continue;
            }
            commit_frontier.observe(*record);

            arrakis::bar_aggregator::MarketBar bar;
            try {
                bar = arrakis::streaming::deserialize_bar(record->payload);
            } catch (const std::exception& error) {
                publish_error(*record, "malformed_bar", error.what(), record->payload);
                commit_ready_offsets();
                continue;
            }

            std::string error_code;
            if (!valid_bar(bar, error_code)) {
                publish_error(*record, error_code, "bar validation failed", record->payload);
                commit_ready_offsets();
                continue;
            }
            auto& stage_trace = arrakis::observability::stage_trace();
            stage_trace.mark(bar.event_id, "feature_bar_consume", {},
                             consumed_at.unix_ns, consumed_at.monotonic_ns);

            const auto current_time = bar.bar_end.time_since_epoch().count();
            const auto key = alignment_key(current_time);
            if (!allowed_symbols.contains(bar.symbol)) {
                publish_error(*record, "unsupported_symbol", "bar symbol is not in the configured feature universe",
                              record->payload);
                commit_ready_offsets();
                continue;
            }
            try {
                static_cast<void>(engine.contains_bar(bar.symbol, bar.bar_end, bar.event_id));
            } catch (const std::exception& error) {
                publish_error(*record, "conflicting_bar", error.what(), record->payload);
                commit_ready_offsets();
                continue;
            }
            if (const auto processed_event_time = processed_bar_ids.find_event_time(bar.event_id);
                processed_event_time.has_value()) {
                if (*processed_event_time != bar.bar_end) {
                    publish_error(*record, "conflicting_event_id",
                                  "event ID was reused with a different event time", record->payload);
                    commit_ready_offsets();
                    continue;
                }
                metrics.increment("feature_duplicate_bars_total");
                commit_ready_offsets();
                continue;
            }
            latest_seen_event_time = std::max(latest_seen_event_time, current_time);
            const auto pruned_seen = seen_event_ids.prune(
                arrakis::feature_engine::Timestamp{std::chrono::milliseconds{latest_seen_event_time}});
            metrics.increment("feature_seen_event_ids_pruned_total",
                              static_cast<std::uint64_t>(pruned_seen));
            metrics.set("feature_seen_event_id_cache_entries",
                        static_cast<std::int64_t>(seen_event_ids.size()));

            if (const auto seen_event_time = seen_event_ids.find_event_time(bar.event_id);
                seen_event_time.has_value()) {
                if (seen_event_time->time_since_epoch().count() != current_time) {
                    publish_error(*record, "conflicting_event_id",
                                  "event ID was reused with a different event time", record->payload);
                    commit_ready_offsets();
                    continue;
                }
                metrics.increment("feature_duplicate_bars_total");
                const auto pending_it = pending.find(current_time);
                if (pending_it != pending.end()) {
                    commit_frontier.hold(key, record->partition, record->offset);
                }
                commit_ready_offsets();
                continue;
            }

            if (buffer.contains_symbol(bar.bar_end, bar.symbol)) {
                publish_error(*record, "conflicting_bar",
                              "different bar IDs share the same symbol and event time", record->payload);
                commit_ready_offsets();
                continue;
            }

            try {
                seen_event_ids.ensure_capacity(1U);
            } catch (const arrakis::feature_engine::EventIdCacheCapacityExceeded&) {
                metrics.increment("feature_seen_event_id_capacity_failures_total");
                throw std::runtime_error("feature seen-event ID cache reached its configured capacity; stopping for replay");
            }

            if (!pending.contains(current_time) &&
                pending.size() >= config.maximum_pending_alignment_buckets) {
                metrics.increment("feature_pending_alignment_limit_failures_total");
                throw std::runtime_error("feature alignment backlog reached its configured bound; stopping for replay");
            }

            commit_frontier.hold(key, record->partition, record->offset);
            static_cast<void>(buffer.add(bar));
            pending[current_time].push_back(*record);
            metrics.set("feature_pending_alignment_buckets", static_cast<std::int64_t>(pending.size()));
            static_cast<void>(seen_event_ids.insert(bar.event_id, bar.bar_end));
            metrics.set("feature_seen_event_id_cache_entries",
                        static_cast<std::int64_t>(seen_event_ids.size()));
            metrics.increment("feature_bars_consumed_total");

            const auto event_time = bar.bar_end;
            if (buffer.complete(event_time)) {
                const auto bucket = buffer.take(event_time);
                if (bucket) {
                    const auto features = engine.add_aligned(event_time, bucket->bars_by_symbol);
                    const auto pending_it = pending.find(event_time.time_since_epoch().count());
                    std::vector<arrakis::bar_aggregator::MarketBar> processed_bars;
                    if (pending_it != pending.end()) {
                        processed_bars = prepare_processed(pending_it->second);
                    }
                    std::vector<std::string> generated_feature_ids;
                    generated_feature_ids.reserve(features.size());
                    for (const auto& feature : features) {
                        const auto feature_id = arrakis::feature_engine::feature_event_id(feature);
                        generated_feature_ids.push_back(feature_id);
                        stage_trace.mark(feature_id, "incremental_feature_publish_begin");
                        for (const auto& [symbol, source_bar] : bucket->bars_by_symbol) {
                            (void)symbol;
                            stage_trace.link(feature_id, source_bar.event_id,
                                "aligned_trigger_bar_to_incremental_feature",
                                source_bar.source_min_received_timestamp_unix_ms,
                                source_bar.source_max_received_timestamp_unix_ms);
                        }
                        producer.publish(config.output_topic, feature.target_symbol,
                                         arrakis::feature_engine::serialize_feature(feature));
                        metrics.increment("feature_events_generated_total");
                    }
                    if (!features.empty()) {
                        producer.flush(kPublishTimeout);
                        for (const auto& feature_id : generated_feature_ids)
                            stage_trace.mark(feature_id, "incremental_feature_publish_complete");
                    }

                    if (pending_it != pending.end()) {
                        database.mark_feature_bars_processed(processed_bars);
                        remember_processed(processed_bars);
                        for (const auto& feature_id : generated_feature_ids)
                            stage_trace.mark(feature_id, "feature_checkpoint_persist");
                        std::uint64_t source_min_received_timestamp_ms = 0;
                        std::uint64_t source_max_received_timestamp_ms = 0;
                        for (const auto& processed_bar : processed_bars) {
                            if (processed_bar.source_min_received_timestamp_unix_ms > 0 &&
                                (source_min_received_timestamp_ms == 0 ||
                                 processed_bar.source_min_received_timestamp_unix_ms <
                                     source_min_received_timestamp_ms)) {
                                source_min_received_timestamp_ms =
                                    processed_bar.source_min_received_timestamp_unix_ms;
                            }
                            source_max_received_timestamp_ms = std::max(
                                source_max_received_timestamp_ms,
                                processed_bar.source_max_received_timestamp_unix_ms);
                        }
                        const auto checkpoint_timestamp_ms =
                            wall_clock_timestamp().time_since_epoch().count();
                        observe_source_latency(
                            "feature_source_first_receive_to_checkpoint_seconds",
                            source_min_received_timestamp_ms, checkpoint_timestamp_ms);
                        observe_source_latency(
                            "feature_source_last_receive_to_checkpoint_seconds",
                            source_max_received_timestamp_ms, checkpoint_timestamp_ms);
                        commit_frontier.release(key);
                        pending.erase(pending_it);
                        metrics.set("feature_pending_alignment_buckets", static_cast<std::int64_t>(pending.size()));
                        commit_ready_offsets();
                    }
                }
            }

            producer.poll_events(std::chrono::milliseconds(0));
            metrics.set("feature_kafka_publish_failure_total",
                        static_cast<std::int64_t>(producer.delivery_failures()));
            metrics.set("kafka_producer_queue_full_retries_total",
                        static_cast<std::int64_t>(producer.queue_full_retries()));
        }

        producer.flush(std::chrono::seconds(5));
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "{\"service\":\"feature-engine\",\"fatal\":\"" << error.what() << "\"}\n";
        return EXIT_FAILURE;
    }
}
