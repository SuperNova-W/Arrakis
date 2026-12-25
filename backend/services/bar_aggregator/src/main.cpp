#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/bar_aggregator/checkpoint_batch.hpp"
#include "arrakis/bar_aggregator/concurrent_dispatch.hpp"
#include "arrakis/bar_aggregator/hybrid_commands.hpp"
#include "arrakis/database/postgres.hpp"
#include "arrakis/database/durability_config.hpp"
#include "arrakis/streaming/bloom_exact_classification.hpp"
#include "arrakis/streaming/dedup_filter.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "arrakis/streaming/offset_frontier.hpp"
#include "arrakis/streaming/watermark.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/runtime/config.hpp"
#include "arrakis/runtime/metrics.hpp"
#include "arrakis/observability/stage_trace.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <random>
#include <iomanip>
#include <iterator>
#include <set>
#include <sstream>
#include <openssl/sha.h>
#include <boost/json.hpp>
#include <vector>

namespace {
volatile std::sig_atomic_t running = 1;
thread_local arrakis::database::PostgresPool* hybrid_worker_database_override = nullptr;

class ScopedHybridWorkerDatabase final {
public:
    explicit ScopedHybridWorkerDatabase(arrakis::database::PostgresPool& database)
        : previous_(hybrid_worker_database_override) {
        hybrid_worker_database_override = &database;
    }
    ~ScopedHybridWorkerDatabase() {
        hybrid_worker_database_override = previous_;
    }
    ScopedHybridWorkerDatabase(const ScopedHybridWorkerDatabase&) = delete;
    ScopedHybridWorkerDatabase& operator=(const ScopedHybridWorkerDatabase&) = delete;
private:
    arrakis::database::PostgresPool* previous_{};
};

void stop(int) { running = 0; }
std::string env(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return value == nullptr ? fallback : value;
}
std::string bar_key(std::string_view symbol, std::uint64_t bar_start_ms) {
    return std::string(symbol) + ":" + std::to_string(bar_start_ms);
}

struct PendingWatermarkTrace {
    std::string event_id;
    std::string symbol;
    std::uint64_t window_end_ms{};
};

class WatermarkTraceTracker {
public:
    void track(std::string_view event_id, std::string_view symbol,
               std::uint64_t event_time_ms, std::uint64_t interval_ms) {
        if (!arrakis::observability::stage_trace().enabled()) return;
        constexpr std::size_t kMaximumPending = 100'000;
        if (pending_.size() >= kMaximumPending) {
            arrakis::observability::stage_trace().note_suppressed();
            return;
        }
        const auto window_start = event_time_ms / interval_ms * interval_ms;
        pending_.push_back({std::string(event_id), std::string(symbol), window_start + interval_ms});
    }

    void advance(std::string_view symbol, std::uint64_t watermark_ms) {
        auto& trace = arrakis::observability::stage_trace();
        if (!trace.enabled()) return;
        auto out = pending_.begin();
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->symbol == symbol && it->window_end_ms <= watermark_ms) {
                trace.mark_watermark_passed(it->event_id, it->window_end_ms,
                                            watermark_ms);
            } else {
                if (out != it) *out = std::move(*it);
                ++out;
            }
        }
        pending_.erase(out, pending_.end());
    }

    void clear() { pending_.clear(); }

private:
    std::vector<PendingWatermarkTrace> pending_;
};

void audit_finalized_bar(const arrakis::bar_aggregator::MarketBar& bar,
                         arrakis::runtime::Metrics& metrics) {
    metrics.increment("arrakis_correctness_checked_total{invariant=\"bar_constituent_count\"}");
    metrics.set("arrakis_correctness_audit_available{invariant=\"bar_constituent_count\"}", 1);
    if (bar.trade_count != bar.trade_event_ids.size()) {
        metrics.increment("arrakis_correctness_violations_total{invariant=\"bar_constituent_count\"}");
        throw std::runtime_error("finalized bar trade_count differs from its occurrence membership");
    }
    metrics.increment("arrakis_correctness_checked_total{invariant=\"bar_constituent_identity\"}");
    metrics.set("arrakis_correctness_audit_available{invariant=\"bar_constituent_identity\"}", 1);
    std::unordered_set<std::string> identities;
    identities.reserve(bar.trade_event_ids.size());
    for (const auto& occurrence : bar.trade_event_ids) {
        if (occurrence.event_id.empty() || !identities.insert(occurrence.event_id).second) {
            metrics.increment("arrakis_correctness_violations_total{invariant=\"bar_constituent_identity\"}");
            throw std::runtime_error("finalized bar has an empty or repeated occurrence identity");
        }
    }
    metrics.increment("arrakis_correctness_checked_total{invariant=\"bar_receive_bounds\"}");
    metrics.set("arrakis_correctness_audit_available{invariant=\"bar_receive_bounds\"}", 1);
    if (bar.source_min_received_timestamp_unix_ms > bar.source_max_received_timestamp_unix_ms) {
        metrics.increment("arrakis_correctness_violations_total{invariant=\"bar_receive_bounds\"}");
        throw std::runtime_error("finalized bar source receive bounds are inverted");
    }
}

void trigger_test_failpoint(
    std::string_view name, const std::vector<arrakis::bar_aggregator::MarketBar>& bars) {
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
    const char* configured = std::getenv("ARRAKIS_TEST_FAILPOINT");
    const char* configured_start = std::getenv("ARRAKIS_TEST_FAILPOINT_BAR_START_MS");
    const bool start_matches = configured_start == nullptr || *configured_start == '\0' ||
        std::any_of(bars.begin(), bars.end(), [&](const auto& bar) {
            return bar.bar_start.time_since_epoch().count() == std::stoll(configured_start);
        });
    if (configured != nullptr && name == configured && !bars.empty() && start_matches) {
        std::cerr << "ARRAKIS_TEST_FAILPOINT " << name << std::endl;
        std::_Exit(86);
    }
#else
    static_cast<void>(name);
    static_cast<void>(bars);
#endif
}

void trigger_test_failpoint(std::string_view name) {
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
    const char* configured = std::getenv("ARRAKIS_TEST_FAILPOINT");
    if (configured != nullptr && name == configured) {
        std::cerr << "ARRAKIS_TEST_FAILPOINT " << name << std::endl;
        std::_Exit(86);
    }
#else
    static_cast<void>(name);
#endif
}

bool failpoint_output_gate(std::size_t output_count) {
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
    const char* configured = std::getenv("ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS");
    if (configured == nullptr || *configured == '\0') return true;
    std::size_t parsed{};
    const auto minimum = std::stoull(configured, &parsed);
    if (parsed != std::string_view(configured).size())
        throw std::invalid_argument("ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS must be a non-negative integer");
    return output_count >= minimum;
#else
    static_cast<void>(output_count);
    return false;
#endif
}

void trigger_test_failpoint(std::string_view name, std::size_t output_count) {
    if (failpoint_output_gate(output_count)) trigger_test_failpoint(name);
}

void wait_at_test_failpoint(
    std::string_view name, const std::vector<arrakis::bar_aggregator::MarketBar>& bars) {
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
    const char* configured = std::getenv("ARRAKIS_TEST_PAUSE_FAILPOINT");
    const char* configured_start = std::getenv("ARRAKIS_TEST_PAUSE_FAILPOINT_BAR_START_MS");
    const char* release_file = std::getenv("ARRAKIS_TEST_PAUSE_RELEASE_FILE");
    const bool start_matches = configured_start == nullptr || *configured_start == '\0' ||
        std::any_of(bars.begin(), bars.end(), [&](const auto& bar) {
            return bar.bar_start.time_since_epoch().count() == std::stoll(configured_start);
        });
    if (configured == nullptr || name != configured || bars.empty() || !start_matches) return;
    if (release_file == nullptr || *release_file == '\0') {
        throw std::runtime_error("test pause failpoint requires ARRAKIS_TEST_PAUSE_RELEASE_FILE");
    }
    std::cerr << "ARRAKIS_TEST_PAUSE " << name << std::endl;
    const std::filesystem::path gate(release_file);
    while (running != 0 && !std::filesystem::exists(gate)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
#else
    static_cast<void>(name);
    static_cast<void>(bars);
#endif
}

void wait_at_test_failpoint(std::string_view name) {
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
    const char* configured = std::getenv("ARRAKIS_TEST_PAUSE_FAILPOINT");
    const char* release_file = std::getenv("ARRAKIS_TEST_PAUSE_RELEASE_FILE");
    if (configured == nullptr || name != configured) return;
    if (release_file == nullptr || *release_file == '\0')
        throw std::runtime_error("test pause failpoint requires ARRAKIS_TEST_PAUSE_RELEASE_FILE");
    std::cerr << "ARRAKIS_TEST_PAUSE " << name << std::endl;
    const std::filesystem::path gate(release_file);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (running != 0 && !std::filesystem::exists(gate) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (running != 0 && !std::filesystem::exists(gate))
        throw std::runtime_error("test pause failpoint exceeded its bounded release deadline");
#else
    static_cast<void>(name);
#endif
}

void wait_at_test_failpoint(std::string_view name, std::size_t output_count) {
    if (failpoint_output_gate(output_count)) wait_at_test_failpoint(name);
}

std::string sha256_hex(std::string_view value) {
    unsigned char digest[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest);
    std::ostringstream result;
    result << std::hex << std::setfill('0');
    for (const auto byte : digest) result << std::setw(2) << static_cast<unsigned int>(byte);
    return result.str();
}

std::string new_owner_token() {
    std::random_device random;
    std::ostringstream token;
    token << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) token << std::setw(8) << random();
    return token.str();
}

std::uint64_t required_u64_env(const char* name) {
    const auto value = env(name, "");
    if (value.empty()) throw std::runtime_error(std::string(name) + " is required for the selected hybrid policy");
    std::size_t consumed{};
    const auto parsed = std::stoull(value, &consumed);
    if (consumed != value.size()) throw std::runtime_error(std::string(name) + " must be an unsigned integer");
    return parsed;
}

std::size_t required_size_env(const char* name) {
    const auto value = required_u64_env(name);
    if (value > std::numeric_limits<std::size_t>::max())
        throw std::runtime_error(std::string(name) + " exceeds this platform's size limit");
    return static_cast<std::size_t>(value);
}

std::string watermark_checkpoint_json(const arrakis::streaming::WatermarkCandidate::Checkpoint& checkpoint) {
    boost::json::object root;
    root["version"] = static_cast<std::int64_t>(checkpoint.version);
    root["policy"] = checkpoint.policy == arrakis::streaming::WatermarkCandidate::Policy::feed_idleness
        ? "feed_idleness" : "fixed_event_time_lag";
    root["allowed_lateness_ms"] = std::to_string(checkpoint.allowed_lateness_ms);
    root["idle_timeout_ns"] = std::to_string(checkpoint.idle_timeout_ns);
    root["source_clock_domain"] = checkpoint.source_clock_domain;
    root["last_receive_monotonic_ns"] = std::to_string(checkpoint.last_receive_monotonic_ns);
    boost::json::array symbols;
    for (const auto& symbol : checkpoint.symbols) {
        boost::json::object value;
        value["symbol"] = symbol.symbol;
        value["maximum_event_time_ms"] = std::to_string(symbol.maximum_event_time_ms);
        value["watermark_ms"] = std::to_string(symbol.watermark_ms);
        value["last_receive_monotonic_ns"] = std::to_string(symbol.last_receive_monotonic_ns);
        value["has_receive_time"] = symbol.has_receive_time;
        symbols.emplace_back(std::move(value));
    }
    root["symbols"] = std::move(symbols);
    return boost::json::serialize(root);
}

std::uint64_t strict_u64_json_string(const boost::json::value& value) {
    if (!value.is_string()) throw std::runtime_error("watermark checkpoint integer must be a decimal string");
    const auto text = value.as_string();
    std::uint64_t result{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("watermark checkpoint contains an invalid unsigned integer");
    return result;
}

arrakis::streaming::WatermarkCandidate::Checkpoint parse_watermark_checkpoint(
    std::string_view encoded, const arrakis::streaming::WatermarkCandidate::Config& config,
    const std::unordered_set<std::string>& allowed_symbols) {
    arrakis::streaming::WatermarkCandidate::Checkpoint result;
    if (encoded.empty() || encoded == "{}") {
        result.policy = config.policy;
        result.allowed_lateness_ms = config.allowed_lateness_ms;
        result.idle_timeout_ns = config.idle_timeout_ns;
        result.source_clock_domain = config.source_clock_domain;
        return result;
    }
    const auto root = boost::json::parse(encoded).as_object();
    const auto version = root.at("version").as_int64();
    if (version != 1) throw std::runtime_error("unsupported watermark checkpoint version");
    result.version = 1U;
    const auto policy = root.at("policy").as_string();
    if (policy == "feed_idleness") result.policy = arrakis::streaming::WatermarkCandidate::Policy::feed_idleness;
    else if (policy == "fixed_event_time_lag") result.policy = arrakis::streaming::WatermarkCandidate::Policy::fixed_event_time_lag;
    else throw std::runtime_error("unknown watermark checkpoint policy");
    result.allowed_lateness_ms = strict_u64_json_string(root.at("allowed_lateness_ms"));
    result.idle_timeout_ns = strict_u64_json_string(root.at("idle_timeout_ns"));
    result.source_clock_domain = root.at("source_clock_domain").as_string().c_str();
    if (result.source_clock_domain.size() > 256U)
        throw std::runtime_error("watermark checkpoint source clock domain exceeds its bound");
    result.last_receive_monotonic_ns = strict_u64_json_string(root.at("last_receive_monotonic_ns"));
    if (root.at("symbols").as_array().size() > allowed_symbols.size())
        throw std::runtime_error("watermark checkpoint exceeds the configured symbol universe");
    for (const auto& item : root.at("symbols").as_array()) {
        const auto& value = item.as_object();
        const std::string symbol = value.at("symbol").as_string().c_str();
        if (!allowed_symbols.contains(symbol)) throw std::runtime_error("watermark checkpoint contains an unsupported symbol");
        result.symbols.push_back({symbol, strict_u64_json_string(value.at("maximum_event_time_ms")),
            strict_u64_json_string(value.at("watermark_ms")),
            strict_u64_json_string(value.at("last_receive_monotonic_ns")), value.at("has_receive_time").as_bool()});
    }
    return result;
}

struct HybridPartitionState {
    std::unique_ptr<arrakis::bar_aggregator::BarAggregator> aggregator;
    std::unique_ptr<arrakis::streaming::KafkaProducer> producer;
    arrakis::database::AggregationCheckpointKey checkpoint;
    std::int64_t checkpoint_next_offset{};
    std::uint64_t assignment_epoch{};
    std::unique_ptr<arrakis::streaming::WatermarkCandidate> watermark;
    std::unordered_map<std::string, std::unique_ptr<arrakis::streaming::RotatingBloomHint>> bloom_by_symbol;
    bool bloom_exact{};
    arrakis::database::AggregationCheckpointBatch batch;
    std::int64_t batch_prior_next_offset{};
    std::chrono::steady_clock::time_point batch_opened_at{};
    arrakis::bar_aggregator::HybridBatchOccurrenceIndex batch_occurrences;
    std::size_t bloom_owned_bytes{};
};

class HybridOwnershipChanged final : public std::runtime_error {
public:
    HybridOwnershipChanged()
        : std::runtime_error("hybrid partition assignment changed before commit") {}
};

struct HybridWorkerCompletion {
    std::int32_t partition{};
    HybridPartitionState* state{};
    arrakis::bar_aggregator::HybridAssignmentSnapshot snapshot;
    std::vector<arrakis::bar_aggregator::HybridConsumerCommand> commands;
    std::shared_ptr<std::promise<void>> acknowledgement;
    std::exception_ptr error;
};

struct HybridPendingCommit {
    std::shared_future<void> completion;
    std::shared_ptr<std::promise<void>> worker_acknowledgement;
    HybridPartitionState* state{};
    bool completes_batch{};
};

struct HybridPauseControl {
    arrakis::streaming::KafkaConsumer* consumer{};
    arrakis::runtime::Metrics* metrics{};
    std::string topic;
    std::set<std::int32_t> paused_partitions;
    std::map<std::int32_t, std::chrono::steady_clock::time_point> paused_at;
    double total_pause_seconds{};

    static void set_paused(void* context, const std::int32_t partition,
                           const bool paused) {
        auto& control = *static_cast<HybridPauseControl*>(context);
        const auto changed = paused
            ? control.consumer->pause_partition(control.topic, partition)
            : control.consumer->resume_partition(control.topic, partition);
        if (!changed)
            return;
        if (paused) {
            control.paused_partitions.insert(partition);
            control.paused_at.insert_or_assign(partition,
                                               std::chrono::steady_clock::now());
        } else {
            control.paused_partitions.erase(partition);
            if (const auto found = control.paused_at.find(partition);
                found != control.paused_at.end()) {
                const auto elapsed = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - found->second).count();
                control.total_pause_seconds += elapsed;
                control.metrics->set_seconds(
                    "arrakis_hybrid_partition_pause_seconds_total",
                    control.total_pause_seconds);
                control.paused_at.erase(found);
            }
        }
        control.metrics->set("arrakis_hybrid_paused_partition_count",
                             static_cast<std::int64_t>(
                                 control.paused_partitions.size()));
    }
};

int run_hybrid_aggregation(const arrakis::runtime::BarConfig& config, const std::string& brokers) {
    const auto worker_config = arrakis::bar_aggregator::parse_hybrid_worker_config(
        std::getenv("ARRAKIS_HYBRID_WORKERS") == nullptr
            ? std::nullopt
            : std::optional<std::string_view>{std::getenv("ARRAKIS_HYBRID_WORKERS")},
        std::getenv("ARRAKIS_HYBRID_WORKER_QUEUE_CAPACITY") == nullptr
            ? std::nullopt
            : std::optional<std::string_view>{std::getenv("ARRAKIS_HYBRID_WORKER_QUEUE_CAPACITY")});
    const auto checkpoint_mode_text = env("ARRAKIS_HYBRID_CHECKPOINT_MODE", "per_record");
    const auto checkpoint_max_records_text = env("ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS", "");
    const auto checkpoint_max_delay_text = env("ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS", "");
    const auto checkpoint_batch_config =
        arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
            checkpoint_mode_text, checkpoint_max_records_text,
            checkpoint_max_delay_text);
    const bool trace_sync_spans = env("ARRAKIS_TRACE_SYNC_SPANS", "0") == "1";
    const auto durability_options = arrakis::database::parse_durability_session_options(
        env("ARRAKIS_PG_SYNCHRONOUS_COMMIT", "on"),
        std::getenv("ARRAKIS_PG_COMMIT_DELAY_US") == nullptr ? std::nullopt :
            std::optional<std::string_view>{std::getenv("ARRAKIS_PG_COMMIT_DELAY_US")},
        std::getenv("ARRAKIS_PG_COMMIT_SIBLINGS") == nullptr ? std::nullopt :
            std::optional<std::string_view>{std::getenv("ARRAKIS_PG_COMMIT_SIBLINGS")});
    if (durability_options.synchronous_commit == "off")
        throw std::invalid_argument(
            "ARRAKIS_PG_SYNCHRONOUS_COMMIT=off is unsafe for hybrid checkpoints: a PostgreSQL crash can lose a committed checkpoint after Kafka committed its offset, and recovery rejects Kafka-ahead-of-PostgreSQL state");
    const auto stream_incarnation = env("ARRAKIS_STREAM_INCARNATION", "");
    if (stream_incarnation.empty() || stream_incarnation.size() > 128U)
        throw std::runtime_error("ARRAKIS_STREAM_INCARNATION must identify this input topic incarnation in hybrid mode");
    const auto initial_offset_text = env("ARRAKIS_STREAM_INITIAL_OFFSET", "");
    if (initial_offset_text.empty())
        throw std::runtime_error("ARRAKIS_STREAM_INITIAL_OFFSET must explicitly set the first source position in hybrid mode");
    std::size_t offset_chars = 0;
    const auto initial_offset = std::stoll(initial_offset_text, &offset_chars);
    if (offset_chars != initial_offset_text.size() || initial_offset < 0)
        throw std::runtime_error("ARRAKIS_STREAM_INITIAL_OFFSET must be a non-negative integer");
    const auto allow_missing_offset_reconciliation = env("ARRAKIS_STREAM_ALLOW_MISSING_OFFSET_RECONCILIATION", "0") == "1";
    const auto dedup_mode = env("ARRAKIS_HYBRID_DEDUP_MODE", "exact_ram");
    if (dedup_mode != "exact_ram" && dedup_mode != "bloom_exact")
        throw std::runtime_error("ARRAKIS_HYBRID_DEDUP_MODE must be exact_ram or bloom_exact");
    const bool bloom_exact = dedup_mode == "bloom_exact";
    arrakis::streaming::RotatingBloomHint::Config bloom_config{};
    std::size_t bloom_maximum_bytes{};
    std::size_t bloom_per_symbol_bytes{};
    if (bloom_exact) {
        bloom_config.expected_unique_ids_per_slice = required_size_env("ARRAKIS_BLOOM_EXPECTED_IDS_PER_SLICE");
        bloom_config.bits_per_expected_id = required_size_env("ARRAKIS_BLOOM_BITS_PER_ID");
        bloom_config.active_slices = required_size_env("ARRAKIS_BLOOM_ACTIVE_SLICES");
        bloom_config.slice_duration_ms = required_u64_env("ARRAKIS_BLOOM_SLICE_DURATION_MS");
        bloom_config.hash_seed = required_u64_env("ARRAKIS_BLOOM_HASH_SEED");
        arrakis::streaming::RotatingBloomHint validation(bloom_config);
        bloom_per_symbol_bytes = validation.owned_bytes();
        bloom_maximum_bytes = required_size_env("ARRAKIS_BLOOM_MAX_TOTAL_BYTES");
    }
    const auto watermark_policy = env("ARRAKIS_WATERMARK_POLICY", "fixed_event_time_lag");
    arrakis::streaming::WatermarkCandidate::Config watermark_config;
    watermark_config.allowed_lateness_ms = static_cast<std::uint64_t>(config.allowed_lateness_seconds) * 1000U;
    if (watermark_policy == "feed_idleness") {
        watermark_config.policy = arrakis::streaming::WatermarkCandidate::Policy::feed_idleness;
        watermark_config.idle_timeout_ns = required_u64_env("ARRAKIS_WATERMARK_IDLE_TIMEOUT_NS");
    } else if (watermark_policy != "fixed_event_time_lag") {
        throw std::runtime_error("ARRAKIS_WATERMARK_POLICY must be fixed_event_time_lag or feed_idleness");
    }
    const auto allowed_symbols = std::unordered_set<std::string>(config.allowed_symbols.begin(), config.allowed_symbols.end());
    if (bloom_exact && (allowed_symbols.size() > bloom_maximum_bytes /
        std::max<std::size_t>(bloom_per_symbol_bytes, 1U)))
        throw std::runtime_error("per-symbol Bloom allocations exceed ARRAKIS_BLOOM_MAX_TOTAL_BYTES for the configured universe");
    arrakis::runtime::Metrics metrics;
    arrakis::runtime::MetricsServer metrics_server(metrics, config.metrics_port);
    metrics.set("kafka_consumer_lag_available", 0);
    arrakis::streaming::KafkaConsumer consumer(brokers, config.consumer_group, config.input_topic, true);
    arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
    std::vector<std::unique_ptr<arrakis::database::PostgresPool>> worker_databases;
    if (worker_config.worker_count > 1U) {
        worker_databases.reserve(worker_config.worker_count);
        for (std::size_t index = 0; index < worker_config.worker_count; ++index) {
            auto worker_database_config =
                arrakis::database::database_config_from_environment();
            worker_database_config.pool_size = 1U;
            worker_databases.push_back(
                std::make_unique<arrakis::database::PostgresPool>(
                    std::move(worker_database_config)));
        }
    }
    const auto database_for_current_thread = [&]() -> arrakis::database::PostgresPool& {
        return hybrid_worker_database_override == nullptr
                   ? database
                   : *hybrid_worker_database_override;
    };
    const auto pg_durability = database.durability_settings();
    const bool pg_durability_safe = pg_durability.fsync == "on" &&
        pg_durability.synchronous_commit == "on" && pg_durability.full_page_writes == "on";
    metrics.set("arrakis_postgres_durability_configuration_safe", pg_durability_safe ? 1 : 0);
    boost::json::object durability_log;
    durability_log["service"] = "bar-aggregator";
    durability_log["event"] = "postgres_durability_settings";
    durability_log["server_version"] = pg_durability.server_version;
    durability_log["fsync"] = pg_durability.fsync;
    durability_log["synchronous_commit"] = pg_durability.synchronous_commit;
    durability_log["full_page_writes"] = pg_durability.full_page_writes;
    durability_log["wal_level"] = pg_durability.wal_level;
    durability_log["statement_timeout"] = pg_durability.statement_timeout;
    durability_log["lock_timeout"] = pg_durability.lock_timeout;
    durability_log["idle_in_transaction_session_timeout"] = pg_durability.idle_in_transaction_session_timeout;
    durability_log["commit_delay"] = pg_durability.commit_delay;
    durability_log["commit_siblings"] = pg_durability.commit_siblings;
    durability_log["durability_configuration_safe"] = pg_durability_safe;
    std::cerr << boost::json::serialize(durability_log) << '\n';
    std::unordered_map<std::int32_t, HybridPartitionState> partitions;
    std::mutex partitions_mutex;
    std::unordered_map<std::string, std::int32_t> symbol_partitions;
    std::mutex symbol_partitions_mutex;
    WatermarkTraceTracker watermark_trace;
    std::mutex watermark_trace_mutex;
    std::atomic<std::uint64_t> aggregate_bloom_owned_bytes{};
    std::uint64_t seen_assignment_epoch = consumer.assignment_epoch();
    std::atomic<std::uint64_t> active_assignment_epoch{seen_assignment_epoch};
    std::atomic<std::size_t> concurrent_tasks_in_flight{};
    std::unique_ptr<arrakis::bar_aggregator::PartitionWorkerPool> worker_pool;
    std::unique_ptr<arrakis::bar_aggregator::SerialCommitter> serial_committer;
    std::unique_ptr<arrakis::bar_aggregator::BoundedQueue<HybridWorkerCompletion>>
        worker_completions;
    std::vector<HybridPendingCommit> pending_commits;
    std::mutex runtime_failure_mutex;
    std::exception_ptr runtime_failure;
    const auto remember_runtime_failure = [&](std::exception_ptr error) {
      if (!error)
        return;
      {
        std::lock_guard lock(runtime_failure_mutex);
        if (!runtime_failure)
          runtime_failure = error;
      }
      active_assignment_epoch.store(std::numeric_limits<std::uint64_t>::max(),
                                    std::memory_order_release);
    };
    const auto current_runtime_failure = [&] {
      std::lock_guard lock(runtime_failure_mutex);
      return runtime_failure;
    };
    HybridPauseControl pause_control{&consumer, &metrics, config.input_topic,
                                     {}, {}, 0.0};
    const auto settle_revoked_pause_times = [&] {
      const auto now = std::chrono::steady_clock::now();
      for (const auto& [partition, started] : pause_control.paused_at) {
        static_cast<void>(partition);
        pause_control.total_pause_seconds +=
            std::chrono::duration<double>(now - started).count();
      }
      pause_control.paused_at.clear();
      pause_control.paused_partitions.clear();
      metrics.set("arrakis_hybrid_paused_partition_count", 0);
      metrics.set_seconds("arrakis_hybrid_partition_pause_seconds_total",
                          pause_control.total_pause_seconds);
    };
    if (worker_config.worker_count > 1U) {
        worker_pool = std::make_unique<
            arrakis::bar_aggregator::PartitionWorkerPool>(
            worker_config.worker_count, worker_config.queue_capacity, 1U);
        serial_committer = std::make_unique<
            arrakis::bar_aggregator::SerialCommitter>(
            std::max(worker_config.worker_count,
                     worker_config.queue_capacity));
        worker_completions = std::make_unique<
            arrakis::bar_aggregator::BoundedQueue<HybridWorkerCompletion>>(
            worker_config.worker_count);
    }
    metrics.set("arrakis_hybrid_checkpoint_batch_mode",
                checkpoint_batch_config.mode ==
                        arrakis::bar_aggregator::HybridCheckpointMode::batch
                    ? 1
                    : 0);
    metrics.set("arrakis_hybrid_worker_count",
                static_cast<std::int64_t>(worker_config.worker_count));
    auto last_checkpoint_progress = std::chrono::steady_clock::now();
    std::mutex checkpoint_progress_mutex;
    const auto mark_checkpoint_progress = [&] {
        std::lock_guard lock(checkpoint_progress_mutex);
        last_checkpoint_progress = std::chrono::steady_clock::now();
    };
    const auto checkpoint_progress_age = [&] {
        std::lock_guard lock(checkpoint_progress_mutex);
        return std::chrono::steady_clock::now() - last_checkpoint_progress;
    };

    std::optional<arrakis::bar_aggregator::HybridAssignmentSnapshot>
        cached_assignment_snapshot;
    const auto capture_assignment_snapshot = [&] {
      if (!cached_assignment_snapshot)
        cached_assignment_snapshot.emplace();
      arrakis::bar_aggregator::refresh_hybrid_assignment_snapshot(
          *cached_assignment_snapshot, consumer.assignment_epoch(),
          consumer.assigned_partitions(),
          [&] { return consumer.capture_group_metadata(); });
      return *cached_assignment_snapshot;
    };

    const auto poller_thread_id = std::this_thread::get_id();
    std::unique_ptr<arrakis::bar_aggregator::BoundedQueue<
        std::function<void(arrakis::streaming::KafkaConsumer&)>>>
        poller_actions;
    if (worker_config.worker_count > 1U)
      poller_actions = std::make_unique<
          arrakis::bar_aggregator::BoundedQueue<
              std::function<void(arrakis::streaming::KafkaConsumer&)>>>(
          worker_config.queue_capacity);
    const auto invoke_consumer_on_poller = [&]<typename Operation>(
        Operation&& operation) -> std::invoke_result_t<
            Operation, arrakis::streaming::KafkaConsumer&> {
      using Return = std::invoke_result_t<
          Operation, arrakis::streaming::KafkaConsumer&>;
      if (worker_config.worker_count == 1U ||
          std::this_thread::get_id() == poller_thread_id) {
        if constexpr (std::is_void_v<Return>) {
          std::invoke(std::forward<Operation>(operation), consumer);
          return;
        } else {
          return std::invoke(std::forward<Operation>(operation), consumer);
        }
      }
      auto response = std::make_shared<std::promise<Return>>();
      auto result = response->get_future();
      auto action = [operation = std::forward<Operation>(operation), response](
                        arrakis::streaming::KafkaConsumer& poller_consumer) mutable {
        try {
          if constexpr (std::is_void_v<Return>) {
            std::invoke(operation, poller_consumer);
            response->set_value();
          } else {
            response->set_value(std::invoke(operation, poller_consumer));
          }
        } catch (...) {
          response->set_exception(std::current_exception());
        }
      };
      if (!poller_actions->push_wait(std::move(action)))
        throw std::runtime_error("poll-thread command queue closed during commit recovery");
      if constexpr (std::is_void_v<Return>) {
        result.get();
        return;
      } else {
        return result.get();
      }
    };
    const auto service_poller_actions = [&] {
      if (!poller_actions)
        return;
      while (auto action = poller_actions->pop_for(std::chrono::milliseconds::zero()))
        (*action)(consumer);
    };

    const auto publish_and_commit = [&](HybridPartitionState &state,
                                        const std::int64_t next_offset,
                                        const arrakis::bar_aggregator::HybridAssignmentSnapshot &snapshot,
                                        std::string_view trace_id = {}) {
      if (!state.producer) {
        const auto transactional_id =
            "arrakis-bar-aggregator:" + config.consumer_group + ":" +
            config.input_topic + ":" +
            std::to_string(state.checkpoint.partition);
        if (transactional_id.size() > 200U)
          throw std::runtime_error(
              "Kafka transactional ID exceeds supported scope length");
        state.producer = std::make_unique<arrakis::streaming::KafkaProducer>(
            brokers, "bar-aggregator-v2", transactional_id);
      }
      constexpr int kMaximumRetriableAttempts = 5;
      constexpr int kMaximumAbortRecoveries = 3;
      const auto retry_transaction_call = [&](auto &&operation,
                                              const std::string_view name) {
        for (int attempt = 0;; ++attempt) {
          try {
            operation();
            return;
          } catch (const arrakis::streaming::KafkaTransactionException &error) {
            if (error.action() !=
                    arrakis::streaming::KafkaTransactionRecoveryAction::retry ||
                attempt >= kMaximumRetriableAttempts)
              throw;
            const auto delay = std::chrono::milliseconds(100 * (1 << attempt));
            std::cerr << "{\"service\":\"bar-aggregator\",\"event\":\"kafka_transaction_retry\",\"operation\":\""
                      << name << "\",\"attempt\":" << (attempt + 1)
                      << ",\"delay_ms\":" << delay.count()
                      << ",\"error\":\"" << error.what() << "\"}\n";
            std::this_thread::sleep_for(delay);
          }
        }
      };

      std::optional<std::int64_t> seek_after_reconciliation;
      for (int recovery = 0;; ++recovery) {
        const auto &assigned = snapshot.assigned_partitions;
        const auto current_assignment_epoch = invoke_consumer_on_poller(
            [](auto& poller_consumer) { return poller_consumer.assignment_epoch(); });
        if (state.assignment_epoch != current_assignment_epoch ||
            std::find(assigned.begin(), assigned.end(),
                      state.checkpoint.partition) == assigned.end())
          throw HybridOwnershipChanged{};
        const auto pending = database_for_current_thread().pending_aggregation_outputs(
            state.checkpoint, next_offset, 10000U);
        if (pending.size() >= 10000U)
          throw std::runtime_error("pending aggregation output batch exceeded "
                                   "the bounded transaction limit");
        std::vector<std::string> ids;
        ids.reserve(pending.size());
        try {
          {
            arrakis::runtime::ScopedMetricsTimer transaction_timer(
                metrics, "arrakis_checkpoint_duration_seconds{store=\"kafka\",mode=\"" +
                    std::string(checkpoint_batch_config.mode == arrakis::bar_aggregator::HybridCheckpointMode::batch ? "batch" : "per_record") + "\"}");
            if (!trace_id.empty())
              arrakis::observability::stage_trace().mark(
                  trace_id, "kafka_transaction_begin");
            retry_transaction_call(
                [&] { state.producer->begin_transaction(); }, "begin_transaction");
            for (const auto &item : pending) {
              arrakis::observability::stage_trace().mark(
                  item.output.event_id, "bar_kafka_publish_begin", trace_id);
              state.producer->publish(item.output.topic, item.output.key,
                                      item.output.payload);
              ids.push_back(item.output.event_id);
            }
            if (!snapshot.group_metadata)
              throw std::runtime_error(
                  "Kafka transaction has no poll-thread group-metadata snapshot");
            retry_transaction_call(
                [&] {
                  state.producer->send_offsets_to_transaction(
                      *snapshot.group_metadata,
                      {{config.input_topic, state.checkpoint.partition, next_offset}},
                      std::chrono::seconds(10));
                },
                "send_offsets_to_transaction");
            retry_transaction_call(
                [&] { state.producer->commit_transaction(std::chrono::seconds(30)); },
                "commit_transaction");
            if (!trace_id.empty())
              arrakis::observability::stage_trace().mark(
                  trace_id, "kafka_transaction_commit");
            for (const auto &item : pending)
              arrakis::observability::stage_trace().mark(
                  item.output.event_id, "bar_kafka_publish_commit", trace_id);
            for (const auto &item : pending) {
              if (item.output.topic == config.one_minute_topic ||
                  item.output.topic == config.five_minute_topic)
                arrakis::observability::stage_trace().mark(
                    item.output.event_id, "emit");
            }
          }
          wait_at_test_failpoint("after_kafka_transaction_commit_before_pg_mark",
                                 pending.size());
          trigger_test_failpoint("after_kafka_transaction_commit_before_pg_mark",
                                 pending.size());
          {
            arrakis::runtime::ScopedMetricsTimer mark_timer(
                metrics, "arrakis_aggregation_output_ack_seconds");
            database_for_current_thread().mark_aggregation_outputs_published(state.checkpoint, ids);
          }
          metrics.increment("bar_aggregator_outbox_outputs_published_total",
                            ids.size());
          metrics.increment("bar_aggregator_kafka_offset_transactions_total");
          if (seek_after_reconciliation) {
            if (state.assignment_epoch != invoke_consumer_on_poller(
                    [](auto& poller_consumer) {
                      return poller_consumer.assignment_epoch();
                    }))
              throw HybridOwnershipChanged{};
            invoke_consumer_on_poller([&](auto& poller_consumer) {
              poller_consumer.seek(config.input_topic,
                                   state.checkpoint.partition,
                                   *seek_after_reconciliation);
            });
          }
          mark_checkpoint_progress();
          return;
        } catch (const arrakis::streaming::KafkaTransactionException &error) {
          if (error.action() !=
              arrakis::streaming::KafkaTransactionRecoveryAction::abort_and_rewind) {
            if (error.action() ==
                arrakis::streaming::KafkaTransactionRecoveryAction::fail_closed)
              std::cerr << "{\"service\":\"bar-aggregator\",\"event\":\"kafka_transaction_fail_closed\",\"error\":\""
                        << error.what() << "\"}\n";
            try {
              state.producer->abort_transaction(std::chrono::seconds(10));
            } catch (...) {
            }
            throw;
          }
          if (recovery >= kMaximumAbortRecoveries) {
            throw std::runtime_error(
                "Kafka abort-and-rewind recovery exceeded its bounded attempts: " +
                std::string(error.what()));
          }
          state.producer->abort_transaction(std::chrono::seconds(10));
          if (state.assignment_epoch != invoke_consumer_on_poller(
                  [](auto& poller_consumer) {
                    return poller_consumer.assignment_epoch();
                  }))
            throw HybridOwnershipChanged{};
          const auto kafka = invoke_consumer_on_poller([&](auto& poller_consumer) {
            return poller_consumer.offset_state(config.input_topic,
                                                state.checkpoint.partition);
          });
          const auto rewind = arrakis::streaming::plan_kafka_abort_rewind(
              kafka.has_committed_offset, kafka.committed_offset, initial_offset,
              state.checkpoint_next_offset);
          const auto recovery_assignment_epoch = invoke_consumer_on_poller(
              [](auto& poller_consumer) {
                return poller_consumer.assignment_epoch();
              });
          if (state.assignment_epoch != recovery_assignment_epoch ||
              std::find(assigned.begin(), assigned.end(),
                        state.checkpoint.partition) == assigned.end())
            throw HybridOwnershipChanged{};
          invoke_consumer_on_poller([&](auto& poller_consumer) {
            poller_consumer.seek(config.input_topic,
                                 state.checkpoint.partition,
                                 rewind.rewind_offset);
          });
          seek_after_reconciliation = rewind.reconciliation_offset;
          metrics.increment("arrakis_aggregation_kafka_abort_recoveries_total");
          std::cerr << "{\"service\":\"bar-aggregator\",\"event\":\"kafka_transaction_abort_rewind\",\"partition\":"
                    << state.checkpoint.partition << ",\"rewind_offset\":"
                    << rewind.rewind_offset << ",\"postgres_reconciliation_offset\":"
                    << rewind.reconciliation_offset << ",\"recovery_attempt\":"
                    << (recovery + 1) << ",\"error\":\"" << error.what()
                    << "\"}\n";
          // Reuse this same outbox-plus-offset transaction as startup recovery.
          // Once it commits, seek past the already durable PostgreSQL prefix so
          // the aborted input is not applied to aggregation state a second time.
          continue;
        } catch (...) {
          try {
            state.producer->abort_transaction(std::chrono::seconds(10));
          } catch (...) {
          }
          throw;
        }
      }
    };

    const auto publish_and_commit_owned = [&](HybridPartitionState& state,
        const std::int64_t next_offset,
        const arrakis::bar_aggregator::HybridAssignmentSnapshot& snapshot,
        const std::string_view trace_id = {}) {
      if (worker_config.worker_count == 1U) {
        publish_and_commit(state, next_offset, snapshot, trace_id);
        return;
      }
      auto completed = std::make_shared<std::promise<void>>();
      auto result = completed->get_future();
      auto* state_pointer = &state;
      const auto worker_index = static_cast<std::size_t>(state.checkpoint.partition) %
                                worker_databases.size();
      const bool accepted = serial_committer->submit(
          [&, state_pointer, next_offset, snapshot,
              trace = std::string(trace_id), worker_index, completed] {
            try {
              ScopedHybridWorkerDatabase worker_database(
                  *worker_databases.at(worker_index));
              publish_and_commit(*state_pointer, next_offset, snapshot, trace);
              completed->set_value();
            } catch (const HybridOwnershipChanged&) {
              try {
                completed->set_exception(std::current_exception());
              } catch (...) {
              }
            } catch (...) {
              const auto error = std::current_exception();
              try {
                completed->set_exception(error);
              } catch (...) {
              }
              std::rethrow_exception(error);
            }
          });
      if (!accepted)
        throw std::runtime_error(
            "hybrid committer queue closed during partition initialization");
      while (result.wait_for(std::chrono::milliseconds::zero()) !=
             std::future_status::ready) {
        service_poller_actions();
        serial_committer->rethrow_failure();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      result.get();
    };

    const auto queue_batch_record = [&](HybridPartitionState &state,
                                        arrakis::database::AggregationCheckpointBatchRecord record,
                                        const std::int64_t next_offset,
                                        const std::vector<arrakis::bar_aggregator::MarketBar> &one_minute = {},
                                        const std::vector<arrakis::bar_aggregator::MarketBar> &five_minute = {},
                                        const std::vector<arrakis::database::BarOutput> &outputs = {},
                                        const std::vector<std::string> &finalized_ids = {}) {
      if (state.batch.records.empty()) {
        state.batch_prior_next_offset = state.checkpoint_next_offset;
        state.batch_opened_at = std::chrono::steady_clock::now();
      } else if (record.source_offset <= state.batch.records.back().source_offset) {
        throw std::runtime_error("hybrid checkpoint batch source offsets are not increasing");
      }
      if (record.source_offset < state.checkpoint_next_offset ||
          next_offset != record.source_offset + 1)
        throw std::runtime_error("hybrid checkpoint batch record is behind its durable frontier");
      state.batch.records.push_back(std::move(record));
      state.batch.one_minute.insert(state.batch.one_minute.end(), one_minute.begin(), one_minute.end());
      state.batch.five_minute.insert(state.batch.five_minute.end(), five_minute.begin(), five_minute.end());
      state.batch.finalized_occurrence_ids.insert(state.batch.finalized_occurrence_ids.end(),
                                                   finalized_ids.begin(), finalized_ids.end());
      for (const auto &output : outputs)
        state.batch.outputs.push_back({output, next_offset});
      const auto candidate = state.watermark->snapshot();
      state.batch.watermark_candidate_state = watermark_checkpoint_json(candidate);
      state.batch.all_symbol_states.clear();
      state.batch.all_symbol_states.reserve(candidate.symbols.size());
      for (const auto &symbol : candidate.symbols)
        state.batch.all_symbol_states.push_back(
            {symbol.symbol, symbol.maximum_event_time_ms, symbol.watermark_ms});
      const auto auxiliary_output_count = static_cast<std::size_t>(std::count_if(
          state.batch.records.begin(), state.batch.records.end(),
          [](const auto &item) { return item.auxiliary_output.has_value(); }));
      const auto output_limit_reached =
          state.batch.outputs.size() + auxiliary_output_count >= 9000U;
      return output_limit_reached || arrakis::bar_aggregator::hybrid_batch_flush_due(
          checkpoint_batch_config, state.batch.records.size(),
          state.batch_opened_at, std::chrono::steady_clock::now());
    };

    const auto flush_batch = [&](HybridPartitionState &state,
                                 const arrakis::bar_aggregator::HybridAssignmentSnapshot &snapshot)
        -> std::optional<arrakis::bar_aggregator::CommitRequest> {
      if (state.batch.records.empty()) return std::nullopt;
      const auto next_offset = state.batch.records.back().source_offset + 1;
      const auto record_count = state.batch.records.size();
      const auto output_count = state.batch.outputs.size() + static_cast<std::size_t>(
          std::count_if(state.batch.records.begin(), state.batch.records.end(),
                        [](const auto &item) { return item.auxiliary_output.has_value(); }));
      std::string trace_id;
      for (auto record = state.batch.records.rbegin(); record != state.batch.records.rend(); ++record) {
        if (record->trade) {
          trace_id = record->trade->source_occurrence_id.empty()
                         ? record->trade->event_id
                         : record->trade->source_occurrence_id;
          break;
        }
      }
      {
        arrakis::runtime::ScopedMetricsTimer checkpoint_timer(
            metrics, "arrakis_checkpoint_duration_seconds{store=\"postgres\",mode=\"batch\"}");
        if (!trace_id.empty())
          arrakis::observability::stage_trace().mark(trace_id, "postgres_checkpoint_begin");
        database_for_current_thread().persist_aggregation_batch_transition(
            state.checkpoint, next_offset, state.batch_prior_next_offset,
            state.batch);
        if (!trace_id.empty())
          arrakis::observability::stage_trace().mark(trace_id, "postgres_checkpoint_commit");
      }
      state.checkpoint_next_offset = next_offset;
      metrics.increment("arrakis_aggregation_checkpoint_transactions_total");
      metrics.increment("arrakis_aggregation_checkpoint_records_total", record_count);
      if (snapshot.assignment_epoch != state.assignment_epoch)
        throw std::runtime_error("partition ownership changed after batch PostgreSQL checkpoint commit");
      trigger_test_failpoint("after_aggregation_checkpoint_commit_before_kafka_tx", output_count);
      wait_at_test_failpoint("after_aggregation_checkpoint_commit_before_kafka_tx", output_count);
      if (!trace_id.empty())
        arrakis::observability::stage_trace().mark(trace_id, "checkpoint_persist", "aggregation_begin");
      return arrakis::bar_aggregator::CommitRequest{
          state.checkpoint.partition, next_offset, std::move(trace_id), true};
    };

    const auto restore_projection = [&](HybridPartitionState& state) {
        auto checkpoint = database_for_current_thread().load_aggregation_checkpoint(state.checkpoint,
            config.maximum_deduplication_entries, 256U * 1024U * 1024U);
        for (std::size_t i = 0; i < checkpoint.unfinalized_trade_payloads.size(); ++i) {
            const auto trade = arrakis::streaming::deserialize_trade(checkpoint.unfinalized_trade_payloads[i]);
            static_cast<void>(state.aggregator->onTrade(trade, checkpoint.unfinalized_source_offsets[i]));
        }
        for (const auto& symbol : checkpoint.symbols) state.aggregator->restoreSymbolState(symbol);
        for (const auto& bar : database_for_current_thread().incomplete_five_minute_seed_bars(state.checkpoint))
            state.aggregator->restoreCompletedMinuteBar(bar);
        auto saved_watermark = parse_watermark_checkpoint(checkpoint.watermark_candidate_state,
            watermark_config, allowed_symbols);
        if (checkpoint.watermark_candidate_state == "{}" && saved_watermark.symbols.empty()) {
            if (watermark_config.policy == arrakis::streaming::WatermarkCandidate::Policy::feed_idleness &&
                !checkpoint.symbols.empty())
                throw std::runtime_error("cannot recover feed-idleness policy from a checkpoint without receive-clock state");
            for (const auto& symbol : checkpoint.symbols)
                saved_watermark.symbols.push_back({symbol.symbol, symbol.maximum_event_time_ms,
                    symbol.watermark_ms, 0U, false});
        } else if (saved_watermark.symbols.size() != checkpoint.symbols.size()) {
            throw std::runtime_error("watermark candidate and durable symbol-state checkpoint disagree");
        }
        for (const auto& symbol : checkpoint.symbols) {
            const auto found = std::find_if(saved_watermark.symbols.begin(), saved_watermark.symbols.end(),
                [&](const auto& value) { return value.symbol == symbol.symbol; });
            if (found == saved_watermark.symbols.end() || found->maximum_event_time_ms != symbol.maximum_event_time_ms ||
                found->watermark_ms != symbol.watermark_ms)
                throw std::runtime_error("watermark candidate values disagree with durable symbol state");
        }
        state.watermark->restore(saved_watermark);
        return checkpoint;
    };

    const auto update_bloom_owned_bytes = [&](HybridPartitionState& state) {
        std::size_t total = 0;
        for (const auto& [symbol, filter] : state.bloom_by_symbol) {
            static_cast<void>(symbol);
            if (filter->owned_bytes() > std::numeric_limits<std::size_t>::max() - total)
                throw std::overflow_error("Bloom owned-byte accounting overflow");
            total += filter->owned_bytes();
        }
        if (total >= state.bloom_owned_bytes)
            aggregate_bloom_owned_bytes.fetch_add(
                static_cast<std::uint64_t>(total - state.bloom_owned_bytes),
                std::memory_order_relaxed);
        else
            aggregate_bloom_owned_bytes.fetch_sub(
                static_cast<std::uint64_t>(state.bloom_owned_bytes - total),
                std::memory_order_relaxed);
        state.bloom_owned_bytes = total;
        metrics.set("arrakis_dedup_bloom_owned_bytes", static_cast<std::int64_t>(
            std::min<std::uint64_t>(aggregate_bloom_owned_bytes.load(std::memory_order_relaxed),
                static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))));
    };

    const auto initialize_partition = [&](const std::int32_t partition,
                                          const arrakis::bar_aggregator::HybridAssignmentSnapshot &snapshot) -> HybridPartitionState& {
        const auto assignment_epoch = snapshot.assignment_epoch;
        {
            std::lock_guard lock(partitions_mutex);
            if (auto found = partitions.find(partition); found != partitions.end() &&
                found->second.assignment_epoch == assignment_epoch)
                return found->second;
        }
        HybridPartitionState state;
        state.assignment_epoch = assignment_epoch;
        state.checkpoint.stream_id = "arrakis-bar-aggregator-v2:" + stream_incarnation;
        state.checkpoint.consumer_group = config.consumer_group;
        state.checkpoint.input_topic = config.input_topic;
        state.checkpoint.partition = partition;
        state.checkpoint.initial_next_offset = initial_offset;
        state.checkpoint.owner_token = new_owner_token();
        auto symbols = config.allowed_symbols;
        std::sort(symbols.begin(), symbols.end());
        std::string fingerprint_input = config.input_topic + "\n" + config.consumer_group + "\n" +
            config.one_minute_topic + "\n" + config.five_minute_topic + "\n" + config.late_trade_topic + "\n" +
            config.dead_letter_topic + "\n" + stream_incarnation + "\n" + std::to_string(initial_offset) + "\n" +
            std::to_string(consumer.topic_partition_count(config.input_topic)) + "\n" +
            std::to_string(config.bar_interval_seconds) + "\n" + std::to_string(config.allowed_lateness_seconds) + "\n" +
            std::to_string(config.deduplication_window_minutes) + "\n" +
            std::to_string(config.maximum_deduplication_entries) + "\nhybrid-aggregation-v2/candidate-v1/advance-before-admit\n" +
            watermark_policy + "\n" +
            std::to_string(watermark_config.idle_timeout_ns) + "\nsource-receive-clock-v1\n" + dedup_mode + "\n" +
            std::to_string(bloom_maximum_bytes) + "\n";
        if (bloom_exact) fingerprint_input += std::to_string(bloom_config.expected_unique_ids_per_slice) + ":" +
            std::to_string(bloom_config.bits_per_expected_id) + ":" + std::to_string(bloom_config.active_slices) + ":" +
            std::to_string(bloom_config.slice_duration_ms) + ":" + std::to_string(bloom_config.hash_seed) + "\n";
        for (const auto& symbol : symbols) fingerprint_input += symbol + "\n";
        state.checkpoint.config_fingerprint = sha256_hex(fingerprint_input);
        state.bloom_exact = bloom_exact;
        state.watermark = std::make_unique<arrakis::streaming::WatermarkCandidate>(watermark_config);
        state.aggregator = std::make_unique<arrakis::bar_aggregator::BarAggregator>(
            config.bar_interval_seconds, config.allowed_lateness_seconds,
            config.deduplication_window_minutes, std::chrono::seconds(1),
            bloom_exact ? 0U : config.maximum_deduplication_entries, !bloom_exact);
        if (worker_config.worker_count == 1U) {
            const auto transactional_id = "arrakis-bar-aggregator:" +
                config.consumer_group + ":" + config.input_topic + ":" +
                std::to_string(partition);
            if (transactional_id.size() > 200U)
                throw std::runtime_error(
                    "Kafka transactional ID exceeds supported scope length");
            state.producer =
                std::make_unique<arrakis::streaming::KafkaProducer>(
                    brokers, "bar-aggregator-v2", transactional_id);
        }
        static_cast<void>(database.claim_aggregation_partition(state.checkpoint));
        auto checkpoint = restore_projection(state);
        state.checkpoint_next_offset = checkpoint.processed_next_offset;

        const auto kafka = consumer.offset_state(config.input_topic, partition);
        if (checkpoint.processed_next_offset < kafka.committed_offset)
            throw std::runtime_error("PostgreSQL aggregation checkpoint trails committed Kafka offsets");
        if (checkpoint.processed_next_offset < kafka.retained_low_offset ||
            checkpoint.processed_next_offset > kafka.retained_high_offset)
            throw std::runtime_error("PostgreSQL checkpoint is outside the retained Kafka input range");
        if (!kafka.has_committed_offset && checkpoint.processed_next_offset != initial_offset &&
            !allow_missing_offset_reconciliation)
            throw std::runtime_error("PostgreSQL checkpoint is ahead of a missing Kafka group offset");
        if (kafka.has_committed_offset && checkpoint.processed_next_offset > kafka.committed_offset)
            publish_and_commit_owned(state, checkpoint.processed_next_offset, snapshot);
        else if (!kafka.has_committed_offset)
            publish_and_commit_owned(state, checkpoint.processed_next_offset, snapshot);
        else {
            const auto pending = database.pending_aggregation_outputs(state.checkpoint,
                checkpoint.processed_next_offset, 10000U);
            std::vector<std::string> committed_ids;
            for (const auto& item : pending) committed_ids.push_back(item.output.event_id);
            database.mark_aggregation_outputs_published(state.checkpoint, committed_ids);
        }
        if (consumer.assignment_epoch() != assignment_epoch)
            throw std::runtime_error("partition was revoked during checkpoint restoration");
        std::lock_guard lock(partitions_mutex);
        auto [inserted, ok] = partitions.insert_or_assign(partition, std::move(state));
        static_cast<void>(ok);
        return inserted->second;
    };

    const auto execute_commands = [&] (
        const std::vector<arrakis::bar_aggregator::HybridConsumerCommand> &commands,
        const arrakis::bar_aggregator::HybridAssignmentSnapshot &snapshot) {
      arrakis::bar_aggregator::execute_hybrid_consumer_commands(
          consumer, config.input_topic, commands,
          [&](const arrakis::bar_aggregator::CommitRequest &request) {
            std::lock_guard lock(partitions_mutex);
            const auto found = partitions.find(request.partition);
            if (found == partitions.end() ||
                found->second.assignment_epoch != snapshot.assignment_epoch ||
                !snapshot.owns(request.partition))
              throw std::runtime_error(
                  "commit request no longer matches its poll-thread assignment snapshot");
            publish_and_commit(found->second, request.next_offset, snapshot,
                               request.trace_id);
            if (request.completes_batch) {
              found->second.batch = {};
              found->second.batch_occurrences.clear();
            }
        });
    };

    const auto update_concurrency_metrics = [&] {
      if (!worker_pool || !serial_committer)
        return;
      const auto depths = worker_pool->queue_depths();
      for (std::size_t worker = 0; worker < depths.size(); ++worker)
        metrics.set("arrakis_hybrid_worker_queue_depth{worker=\"" +
                        std::to_string(worker) + "\"}",
                    static_cast<std::int64_t>(depths[worker]));
      metrics.set("arrakis_hybrid_committer_queue_depth",
                  static_cast<std::int64_t>(serial_committer->queue_depth()));
    };

    const auto service_worker_completions = [&] {
      if (!worker_completions)
        return;
      while (auto completion =
                 worker_completions->pop_for(std::chrono::milliseconds::zero())) {
        auto acknowledgement = completion->acknowledgement;
        try {
          if (completion->error) {
            remember_runtime_failure(completion->error);
            acknowledgement->set_value();
            continue;
          }
          if (completion->snapshot.assignment_epoch !=
                  consumer.assignment_epoch() ||
              completion->snapshot.assignment_epoch !=
                  active_assignment_epoch.load(std::memory_order_acquire) ||
              !completion->snapshot.owns(completion->partition)) {
            acknowledgement->set_value();
            continue;
          }
          bool commit_submitted = false;
          for (const auto& command : completion->commands) {
            if (const auto* seek = std::get_if<
                    arrakis::bar_aggregator::SeekTo>(&command)) {
              consumer.seek(config.input_topic, seek->partition, seek->offset);
            } else if (const auto* rewind = std::get_if<
                           arrakis::bar_aggregator::Rewind>(&command)) {
              consumer.seek(config.input_topic, rewind->partition,
                            rewind->offset);
            } else {
              if (commit_submitted)
                throw std::logic_error(
                    "one worker completion emitted multiple commit requests");
              const auto& request = std::get<
                  arrakis::bar_aggregator::CommitRequest>(command);
              if (request.partition != completion->partition ||
                  completion->state == nullptr ||
                  completion->state->assignment_epoch !=
                      completion->snapshot.assignment_epoch)
                throw HybridOwnershipChanged{};
              auto commit_done = std::make_shared<std::promise<void>>();
              auto commit_future = commit_done->get_future().share();
              auto* state = completion->state;
              const auto snapshot = completion->snapshot;
              const auto worker_index = static_cast<std::size_t>(request.partition) %
                                        worker_databases.size();
              const bool accepted = serial_committer->submit(
                  [&, state, snapshot, request, worker_index, commit_done] {
                    if (current_runtime_failure()) {
                      try {
                        commit_done->set_exception(current_runtime_failure());
                      } catch (...) {
                      }
                      return;
                    }
                    try {
                      ScopedHybridWorkerDatabase worker_database(
                          *worker_databases.at(worker_index));
                      publish_and_commit(*state, request.next_offset, snapshot,
                                         request.trace_id);
                      commit_done->set_value();
                    } catch (const HybridOwnershipChanged&) {
                      try {
                        commit_done->set_exception(std::current_exception());
                      } catch (...) {
                      }
                    } catch (...) {
                      const auto error = std::current_exception();
                      remember_runtime_failure(error);
                      try {
                        commit_done->set_exception(error);
                      } catch (...) {
                      }
                    }
                  });
              if (!accepted)
                throw std::runtime_error(
                    "hybrid committer queue closed before accepting a commit");
              pending_commits.push_back(
                  {std::move(commit_future), acknowledgement, state,
                   request.completes_batch});
              commit_submitted = true;
            }
          }
          if (!commit_submitted)
            acknowledgement->set_value();
        } catch (...) {
          remember_runtime_failure(std::current_exception());
          try {
            acknowledgement->set_value();
          } catch (...) {
          }
        }
      }
    };

    const auto service_pending_commits = [&] {
      for (auto it = pending_commits.begin(); it != pending_commits.end();) {
        if (it->completion.wait_for(std::chrono::milliseconds::zero()) !=
            std::future_status::ready) {
          ++it;
          continue;
        }
        try {
          it->completion.get();
          if (it->completes_batch) {
            it->state->batch = {};
            it->state->batch_occurrences.clear();
          }
          it->worker_acknowledgement->set_value();
        } catch (const HybridOwnershipChanged&) {
          if (it->state->assignment_epoch == consumer.assignment_epoch()) {
            remember_runtime_failure(std::current_exception());
          }
          // The old owner lost the assignment. Its durable PostgreSQL
          // checkpoint/outbox will be reconciled by the new owner on replay.
          it->worker_acknowledgement->set_value();
        } catch (...) {
          remember_runtime_failure(std::current_exception());
          try {
            it->worker_acknowledgement->set_value();
          } catch (...) {
          }
        }
        it = pending_commits.erase(it);
      }
      if (serial_committer) {
        try {
          serial_committer->rethrow_failure();
        } catch (...) {
          remember_runtime_failure(std::current_exception());
        }
      }
    };

    const auto service_concurrent_work = [&] {
      service_poller_actions();
      service_worker_completions();
      service_pending_commits();
      if (worker_pool) {
        try {
          worker_pool->drain_pending(HybridPauseControl::set_paused,
                                     &pause_control);
        } catch (...) {
          remember_runtime_failure(std::current_exception());
        }
        try {
          worker_pool->rethrow_failure();
        } catch (...) {
          remember_runtime_failure(std::current_exception());
        }
      }
      update_concurrency_metrics();
    };

    const auto dispatch_concurrent_work = [&]<typename Work>(
        const std::int32_t partition, HybridPartitionState* state,
        const arrakis::bar_aggregator::HybridAssignmentSnapshot& snapshot,
        Work&& work) {
      if (!worker_pool || !worker_completions)
        throw std::logic_error("concurrent worker runtime is not initialized");
      concurrent_tasks_in_flight.fetch_add(1U, std::memory_order_relaxed);
      auto task = [&, partition, state, snapshot,
                   work = std::forward<Work>(work)]() mutable {
        struct TaskCompletion final {
          std::atomic<std::size_t>& in_flight;
          ~TaskCompletion() {
            in_flight.fetch_sub(1U, std::memory_order_relaxed);
          }
        } task_completion{concurrent_tasks_in_flight};
        if (snapshot.assignment_epoch !=
            active_assignment_epoch.load(std::memory_order_acquire))
          return;
        const auto worker_index = static_cast<std::size_t>(partition) %
                                  worker_databases.size();
        ScopedHybridWorkerDatabase worker_database(
            *worker_databases.at(worker_index));
        HybridWorkerCompletion completion;
        completion.partition = partition;
        completion.state = state;
        completion.snapshot = snapshot;
        completion.acknowledgement =
            std::make_shared<std::promise<void>>();
        auto acknowledged =
            completion.acknowledgement->get_future();
        try {
          completion.commands = std::invoke(work);
        } catch (...) {
          completion.error = std::current_exception();
          remember_runtime_failure(completion.error);
          static_cast<void>(
              worker_completions->push_wait(std::move(completion)));
          acknowledged.get();
          return;
        }
        if (!worker_completions->push_wait(std::move(completion)))
          throw std::runtime_error(
              "hybrid poller completion queue closed with worker work in flight");
        acknowledged.get();
      };
      bool accepted = false;
      try {
        accepted = worker_pool->dispatch(
            partition, std::move(task), HybridPauseControl::set_paused,
            &pause_control);
      } catch (...) {
        concurrent_tasks_in_flight.fetch_sub(1U, std::memory_order_relaxed);
        remember_runtime_failure(std::current_exception());
        return;
      }
      if (!accepted) {
        concurrent_tasks_in_flight.fetch_sub(1U, std::memory_order_relaxed);
        remember_runtime_failure(std::make_exception_ptr(std::runtime_error(
            "hybrid worker queue and one-record retained slot are full; failing closed for Kafka replay")));
        return;
      }
      update_concurrency_metrics();
    };

    const auto drain_assignment_epoch = [&](const std::uint64_t new_epoch) {
      if (new_epoch == seen_assignment_epoch)
        return;
      active_assignment_epoch.store(new_epoch, std::memory_order_release);
      const auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::seconds(10);
      while (concurrent_tasks_in_flight.load(std::memory_order_relaxed) != 0U) {
        service_concurrent_work();
        if (std::chrono::steady_clock::now() >= deadline)
          throw std::runtime_error(
              "hybrid rebalance drain exceeded 10 seconds; failing closed for replay");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      service_concurrent_work();
      settle_revoked_pause_times();
      {
        std::lock_guard lock(partitions_mutex);
        partitions.clear();
      }
      aggregate_bloom_owned_bytes.store(0U, std::memory_order_relaxed);
      metrics.set("arrakis_dedup_bloom_owned_bytes", 0);
      {
        std::lock_guard lock(symbol_partitions_mutex);
        symbol_partitions.clear();
      }
      {
        std::lock_guard lock(watermark_trace_mutex);
        watermark_trace.clear();
      }
      seen_assignment_epoch = new_epoch;
    };
    std::unordered_map<std::int32_t, std::chrono::steady_clock::time_point>
        last_batch_flush_probe;
    const auto schedule_batch_flush_probes = [&] (
        const arrakis::bar_aggregator::HybridAssignmentSnapshot& snapshot) {
      if (worker_config.worker_count == 1U ||
          checkpoint_batch_config.mode !=
              arrakis::bar_aggregator::HybridCheckpointMode::batch)
        return;
      const auto now = std::chrono::steady_clock::now();
      const auto interval = std::max(
          std::chrono::milliseconds(1),
          checkpoint_batch_config.maximum_delay / 4);
      for (const auto partition : snapshot.assigned_partitions) {
        if (pause_control.paused_partitions.contains(partition))
          continue;
        const auto last = last_batch_flush_probe.find(partition);
        if (last != last_batch_flush_probe.end() &&
            now - last->second < interval)
          continue;
        HybridPartitionState* state = nullptr;
        {
          std::lock_guard lock(partitions_mutex);
          const auto found = partitions.find(partition);
          if (found != partitions.end() &&
              found->second.assignment_epoch == snapshot.assignment_epoch)
            state = &found->second;
        }
        if (state == nullptr)
          continue;
        last_batch_flush_probe.insert_or_assign(partition, now);
        dispatch_concurrent_work(partition, state, snapshot,
            [&, state, snapshot] {
              if (arrakis::bar_aggregator::hybrid_batch_flush_due(
                      checkpoint_batch_config, state->batch.records.size(),
                      state->batch_opened_at, std::chrono::steady_clock::now())) {
                if (const auto request = flush_batch(*state, snapshot))
                  return std::vector<
                      arrakis::bar_aggregator::HybridConsumerCommand>{*request};
              }
              return std::vector<
                  arrakis::bar_aggregator::HybridConsumerCommand>{};
            });
      }
    };
    const auto wait_for_concurrent_idle = [&](const std::chrono::seconds timeout,
                                               const std::string_view phase) {
      if (!worker_pool)
        return;
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      while (concurrent_tasks_in_flight.load(std::memory_order_relaxed) != 0U) {
        service_concurrent_work();
        if (std::chrono::steady_clock::now() >= deadline)
          throw std::runtime_error("hybrid " + std::string(phase) +
                                   " exceeded its bounded drain timeout");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      service_concurrent_work();
    };
    const auto fail_closed_if_requested = [&] {
      const auto failure = current_runtime_failure();
      if (!failure)
        return;
      const auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::seconds(30);
      while (concurrent_tasks_in_flight.load(std::memory_order_relaxed) != 0U) {
        service_concurrent_work();
        if (std::chrono::steady_clock::now() >= deadline)
          throw std::runtime_error(
              "hybrid worker failure cleanup exceeded 30 seconds; process is failing closed");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      service_concurrent_work();
      std::rethrow_exception(failure);
    };

    while (running != 0) {
        auto assignment_snapshot = capture_assignment_snapshot();
        service_concurrent_work();
        fail_closed_if_requested();
        drain_assignment_epoch(assignment_snapshot.assignment_epoch);
        fail_closed_if_requested();
        schedule_batch_flush_probes(assignment_snapshot);
        if (worker_config.worker_count == 1U && checkpoint_batch_config.mode ==
            arrakis::bar_aggregator::HybridCheckpointMode::batch) {
          const auto now = std::chrono::steady_clock::now();
          for (auto &[partition, state] : partitions) {
            static_cast<void>(partition);
            if (arrakis::bar_aggregator::hybrid_batch_flush_due(
                    checkpoint_batch_config, state.batch.records.size(),
                    state.batch_opened_at, now))
              if (const auto request = flush_batch(state, assignment_snapshot))
                execute_commands({*request}, assignment_snapshot);
          }
        }
        auto poll_timeout = worker_config.worker_count == 1U
                                ? std::chrono::milliseconds(250)
                                : std::chrono::milliseconds(50);
        if (worker_config.worker_count == 1U && checkpoint_batch_config.mode ==
            arrakis::bar_aggregator::HybridCheckpointMode::batch) {
          const auto now = std::chrono::steady_clock::now();
          for (const auto &[partition, state] : partitions) {
            static_cast<void>(partition);
            if (state.batch.records.empty()) continue;
            const auto deadline = state.batch_opened_at + checkpoint_batch_config.maximum_delay;
            const auto remaining = deadline <= now
                                       ? std::chrono::milliseconds::zero()
                                       : std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            poll_timeout = std::min(poll_timeout, remaining);
          }
        }
        const auto polled = consumer.poll(poll_timeout);
        assignment_snapshot = capture_assignment_snapshot();
        service_concurrent_work();
        fail_closed_if_requested();
        drain_assignment_epoch(assignment_snapshot.assignment_epoch);
        fail_closed_if_requested();
        metrics.set("kafka_consumer_assigned_partitions",
                    static_cast<std::int64_t>(assignment_snapshot.assigned_partitions.size()));
        if (!polled) {
            if (worker_config.worker_count == 1U && checkpoint_batch_config.mode ==
                       arrakis::bar_aggregator::HybridCheckpointMode::batch) {
                const auto now = std::chrono::steady_clock::now();
                for (auto &[partition, state] : partitions) {
                    static_cast<void>(partition);
                    if (arrakis::bar_aggregator::hybrid_batch_flush_due(
                            checkpoint_batch_config, state.batch.records.size(),
                            state.batch_opened_at, now))
                        if (const auto request = flush_batch(state, assignment_snapshot))
                          execute_commands({*request}, assignment_snapshot);
                }
            }
            std::optional<arrakis::streaming::KafkaConsumerLag> observed_lag;
            try {
                observed_lag = consumer.estimated_lag();
                if (observed_lag) {
                    metrics.set("kafka_consumer_lag_messages_estimate", static_cast<std::int64_t>(
                        std::min(observed_lag->messages, static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))));
                    metrics.set("kafka_consumer_lag_partitions_estimated", observed_lag->partitions);
                    metrics.set("kafka_consumer_lag_partitions_assigned", observed_lag->assigned_partitions);
                    metrics.set("kafka_consumer_lag_available", 1);
                    for (const auto &[partition_id, lag] : observed_lag->by_partition)
                      metrics.set("kafka_consumer_partition_lag_messages{partition=\"" +
                          std::to_string(partition_id) + "\"}", static_cast<std::int64_t>(
                              std::min<std::uint64_t>(lag, static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))));
                } else metrics.set("kafka_consumer_lag_available", 0);
            } catch (...) { metrics.set("kafka_consumer_lag_available", 0); }
            constexpr auto kNoProgressTimeout = std::chrono::seconds(30);
            if (observed_lag && observed_lag->assigned_partitions > 0U &&
                observed_lag->messages > 0U &&
                checkpoint_progress_age() >= kNoProgressTimeout) {
              metrics.increment("arrakis_aggregation_consumer_stall_failures_total");
              std::cerr << "{\"service\":\"bar-aggregator\",\"event\":\"consumer_no_progress_fail_closed\",\"assigned_partitions\":"
                        << observed_lag->assigned_partitions << ",\"lag_messages_estimate\":"
                        << observed_lag->messages << ",\"no_progress_seconds\":"
                        << std::chrono::duration_cast<std::chrono::seconds>(
                               checkpoint_progress_age()).count()
                        << "}\n";
              throw std::runtime_error(
                  "Kafka consumer retained assigned-partition lag without checkpoint progress for 30 seconds");
            }
            continue;
        }
        const auto polled_at = arrakis::observability::stage_stamp();
        drain_assignment_epoch(assignment_snapshot.assignment_epoch);
        auto& partition_state = initialize_partition(polled->partition, assignment_snapshot);
        const auto record_partition = polled->partition;
        auto process_record = [&, record_value = std::move(*polled),
                               assignment_snapshot, state_pointer = &partition_state,
                               consumed_at_copy = polled_at]() mutable {
        arrakis::runtime::ScopedMetricsTimer processing_timer(
            metrics, "bar_aggregator_processing_seconds");
        const auto consumed_at = consumed_at_copy;
        return arrakis::bar_aggregator::process_hybrid_partition_record(
            record_value, assignment_snapshot, *state_pointer,
            [&](const auto &input_record,
                const arrakis::bar_aggregator::HybridAssignmentSnapshot &snapshot,
                HybridPartitionState &state) {
        std::vector<arrakis::bar_aggregator::HybridConsumerCommand> commands;
        const auto *record = &input_record;
        if (record->offset < state.checkpoint_next_offset) {
            commands.emplace_back(arrakis::bar_aggregator::SeekTo{
                record->partition, state.checkpoint_next_offset});
            return commands;
        }
        const auto next_offset =
            arrakis::streaming::checked_next_offset(record->offset);
        arrakis::market::NormalizedTrade trade;
        try {
          trade = arrakis::streaming::deserialize_trade(record->payload);
        } catch (const std::exception &error) {
          const auto now =
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count();
          const auto payload = arrakis::streaming::serialize_dead_letter(
              "bar-aggregator", record->payload, "invalid_trade_event",
              error.what(), now, record->topic, record->partition,
              record->offset, record->key);
          const auto id = "bar-aggregator:dead-letter:" + record->topic + ":" +
                          std::to_string(record->partition) + ":" +
                          std::to_string(record->offset);
          if (checkpoint_batch_config.mode ==
              arrakis::bar_aggregator::HybridCheckpointMode::batch) {
            arrakis::database::AggregationCheckpointBatchRecord batch_record;
            batch_record.source_offset = record->offset;
            batch_record.disposition = arrakis::database::AdmissionDisposition::rejected_malformed;
            batch_record.disposition_reason = error.what();
            batch_record.auxiliary_output =
                arrakis::database::BarOutput{id, config.dead_letter_topic, id, payload};
            if (queue_batch_record(state, std::move(batch_record), next_offset))
              if (const auto request = flush_batch(state, snapshot))
                commands.emplace_back(*request);
          } else {
            database_for_current_thread().persist_aggregation_auxiliary_transition(
                state.checkpoint, next_offset, state.checkpoint_next_offset,
                {id, config.dead_letter_topic, id, payload},
                arrakis::database::AdmissionDisposition::rejected_malformed,
                error.what());
          }
          metrics.increment("trade_events_dead_lettered_total");
          if (checkpoint_batch_config.mode ==
              arrakis::bar_aggregator::HybridCheckpointMode::per_record) {
            metrics.increment("arrakis_aggregation_checkpoint_transactions_total");
            state.checkpoint_next_offset = next_offset;
            commands.emplace_back(arrakis::bar_aggregator::CommitRequest{
                state.checkpoint.partition, next_offset, {}, false});
          }
          return commands;
        }
        auto &source_trace = arrakis::observability::stage_trace();
        if (source_trace.enabled()) {
          source_trace.mark(trade.source_occurrence_id.empty()
                                ? trade.event_id
                                : trade.source_occurrence_id,
                            "raw_kafka_consume", {}, consumed_at.unix_ns,
                            consumed_at.monotonic_ns);
        }
        const auto &consumed_trace_id = trade.source_occurrence_id.empty()
            ? trade.event_id : trade.source_occurrence_id;
        source_trace.mark(consumed_trace_id, "consume", {}, consumed_at.unix_ns,
                          consumed_at.monotonic_ns);
        const auto wall_now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (wall_now_ms >= 0 && static_cast<std::uint64_t>(wall_now_ms) >= trade.source_timestamp_unix_ms)
          metrics.observe_seconds("arrakis_event_time_lag_seconds",
              static_cast<double>(static_cast<std::uint64_t>(wall_now_ms) - trade.source_timestamp_unix_ms) / 1000.0);
        if (!allowed_symbols.contains(trade.symbol) ||
            trade.symbol != record->key) {
          const auto code = allowed_symbols.contains(trade.symbol)
                                ? "market_key_symbol_mismatch"
                                : "unsupported_symbol";
          const auto now =
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count();
          const auto payload = arrakis::streaming::serialize_dead_letter(
              "bar-aggregator", record->payload, code,
              "normalized symbol is unsupported or differs from the Kafka key",
              now, record->topic, record->partition, record->offset,
              record->key);
          const auto id = "bar-aggregator:dead-letter:" + record->topic + ":" +
                          std::to_string(record->partition) + ":" +
                          std::to_string(record->offset);
          if (checkpoint_batch_config.mode ==
              arrakis::bar_aggregator::HybridCheckpointMode::batch) {
            arrakis::database::AggregationCheckpointBatchRecord batch_record;
            batch_record.source_offset = record->offset;
            batch_record.disposition = arrakis::database::AdmissionDisposition::rejected_malformed;
            batch_record.disposition_reason = code;
            batch_record.occurrence_id = trade.source_occurrence_id.empty()
                                            ? trade.event_id
                                            : trade.source_occurrence_id;
            batch_record.auxiliary_output =
                arrakis::database::BarOutput{id, config.dead_letter_topic, id, payload};
            if (queue_batch_record(state, std::move(batch_record), next_offset))
              if (const auto request = flush_batch(state, snapshot))
                commands.emplace_back(*request);
          } else {
            database_for_current_thread().persist_aggregation_auxiliary_transition(
                state.checkpoint, next_offset, state.checkpoint_next_offset,
                {id, config.dead_letter_topic, id, payload},
                arrakis::database::AdmissionDisposition::rejected_malformed, code,
                trade.source_occurrence_id.empty() ? trade.event_id
                                                   : trade.source_occurrence_id);
          }
          metrics.increment("trade_events_dead_lettered_total");
          if (!allowed_symbols.contains(trade.symbol))
            metrics.increment("trade_events_unsupported_symbol_total");
          if (checkpoint_batch_config.mode ==
              arrakis::bar_aggregator::HybridCheckpointMode::per_record) {
            metrics.increment("arrakis_aggregation_checkpoint_transactions_total");
            state.checkpoint_next_offset = next_offset;
            commands.emplace_back(arrakis::bar_aggregator::CommitRequest{
                state.checkpoint.partition, next_offset, {}, false});
          }
          return commands;
        }
        {
          std::lock_guard lock(symbol_partitions_mutex);
          if (const auto owner = symbol_partitions.find(trade.symbol);
              owner != symbol_partitions.end() &&
              owner->second != record->partition)
            throw std::runtime_error(
                "one symbol appeared on multiple Kafka partitions; refusing "
                "unordered aggregation");
          symbol_partitions.insert_or_assign(trade.symbol, record->partition);
        }
        const auto semantic_digest =
            arrakis::market::semantic_trade_sha256(trade);
        bool bloom_maybe_present = false;
        if (state.bloom_exact) {
          auto &filter = state.bloom_by_symbol[trade.symbol];
          if (!filter)
            filter = std::make_unique<arrakis::streaming::RotatingBloomHint>(
                bloom_config);
          bloom_maybe_present = filter->maybe_contains(
              trade.event_id, trade.source_timestamp_unix_ms);
          update_bloom_owned_bytes(state);
          if (bloom_maybe_present)
            metrics.increment("arrakis_dedup_bloom_positive_hints_total");
        }
        // The PostgreSQL occurrence ledger is authoritative on every delivery.
        // Batch mode checks it before changing the projection. Per-record mode
        // checks atomically in persist_aggregation_transition; if the insert
        // loses to an existing identity, that transaction rolls back and the
        // in-memory projection is restored from the last committed checkpoint.
        const bool batch_mode = checkpoint_batch_config.mode ==
                                arrakis::bar_aggregator::HybridCheckpointMode::batch;
        const std::string dedup_mode_label = batch_mode ? "batch" : "per_record";
        metrics.increment("arrakis_dedup_total{mode=\"" + dedup_mode_label + "\"}");
        bool duplicate_in_batch = false;
        if (batch_mode)
          duplicate_in_batch = state.batch_occurrences.remember(
              trade.event_id, trade.symbol, semantic_digest);
        const auto &identity_trace_id = trade.source_occurrence_id.empty()
                                            ? trade.event_id
                                            : trade.source_occurrence_id;
        bool exact_occurrence_exists = false;
        if (batch_mode) {
          exact_occurrence_exists = duplicate_in_batch;
          if (!duplicate_in_batch) {
            if (trace_sync_spans)
              arrakis::observability::stage_trace().mark(
                  identity_trace_id, "exact_ledger_precheck_begin");
            metrics.increment("arrakis_dedup_exact_ledger_lookups_total");
            exact_occurrence_exists = database_for_current_thread().aggregation_occurrence_exists(
                state.checkpoint, trade.event_id, trade.symbol, semantic_digest);
            if (trace_sync_spans)
              arrakis::observability::stage_trace().mark(
                  identity_trace_id, "exact_ledger_precheck_complete");
          }
        }
        if (exact_occurrence_exists)
          metrics.increment("arrakis_dedup_exact_duplicates_total{mode=\"" + dedup_mode_label + "\"}");
        const auto classify_bloom_result = [&](const bool exact_exists) {
          if (!state.bloom_exact) return;
          using arrakis::streaming::BloomExactClassification;
          switch (arrakis::streaming::classify_bloom_exact_lookup(
              bloom_maybe_present, exact_exists)) {
          case BloomExactClassification::hint_negative_new:
            metrics.increment("arrakis_dedup_bloom_hint_negative_new_total");
            break;
          case BloomExactClassification::hint_positive_duplicate:
            metrics.increment(
                "arrakis_dedup_bloom_hint_positive_duplicate_total");
            break;
          case BloomExactClassification::hint_positive_false_positive:
            metrics.increment(
                "arrakis_dedup_bloom_hint_positive_false_positive_total");
            break;
          case BloomExactClassification::hint_negative_duplicate_miss:
            // Expected after restart (the RAM hint is not reseeded) or once the
            // occurrence's slice has rotated out; counted below as
            // arrakis_dedup_bloom_duplicate_misses_total, not an anomaly.
            break;
          }
        };
        if (batch_mode) classify_bloom_result(exact_occurrence_exists);
        if (exact_occurrence_exists) {
          if (batch_mode) {
            arrakis::database::AggregationCheckpointBatchRecord batch_record;
            batch_record.source_offset = record->offset;
            batch_record.trade = trade;
            batch_record.normalized_trade_payload = arrakis::streaming::serialize_trade(trade);
            batch_record.semantic_payload_sha256 = semantic_digest;
            batch_record.disposition = arrakis::database::AdmissionDisposition::exact_duplicate;
            batch_record.disposition_reason =
                "captured occurrence already admitted at an earlier source offset";
            if (queue_batch_record(state, std::move(batch_record), next_offset))
              if (const auto request = flush_batch(state, snapshot))
                commands.emplace_back(*request);
          } else {
            database_for_current_thread().advance_duplicate_aggregation_checkpoint(
                state.checkpoint, next_offset, state.checkpoint_next_offset,
                trade, semantic_digest, record->offset);
          }
          arrakis::observability::stage_trace().mark(
              trade.source_occurrence_id.empty() ? trade.event_id
                                                 : trade.source_occurrence_id,
              "aggregation_exact_duplicate", "raw_kafka_consume");
          metrics.increment("trade_events_duplicate_total");
          if (!bloom_maybe_present && state.bloom_exact)
            metrics.increment("arrakis_dedup_bloom_duplicate_misses_total");
          if (!batch_mode) {
            state.checkpoint_next_offset = next_offset;
            commands.emplace_back(arrakis::bar_aggregator::CommitRequest{
                state.checkpoint.partition, next_offset, {}, false});
          }
          return commands;
        }
        std::vector<arrakis::bar_aggregator::MarketBar> one_minute;
        std::vector<arrakis::bar_aggregator::MarketBar> five_minute;
        std::vector<arrakis::bar_aggregator::LateTrade> late;
        std::size_t idle_advances{};
        std::size_t event_time_advances{};
        bool clock_domain_rebased = false;
        const auto source_domain = trade.source_clock_domain;
        const auto previous_domain =
            state.watermark->snapshot().source_clock_domain;
        if (!source_domain.empty() && !previous_domain.empty() &&
            source_domain != previous_domain) {
          state.watermark->rebase_source_clock_domain(source_domain);
          clock_domain_rebased = true;
        }
        const auto advances = state.watermark->on_trade(
            trade.symbol, trade.source_timestamp_unix_ms,
            trade.source_receive_monotonic_ns, source_domain,
            !source_domain.empty());
        const auto trace_interval_ms = static_cast<std::uint64_t>(config.bar_interval_seconds) * 1000U;
        {
          std::lock_guard lock(watermark_trace_mutex);
          watermark_trace.track(consumed_trace_id, trade.symbol,
                                trade.source_timestamp_unix_ms,
                                trace_interval_ms);
        }
        for (const auto &advance : advances) {
          {
            std::lock_guard lock(watermark_trace_mutex);
            watermark_trace.advance(advance.symbol, advance.watermark_ms);
          }
          auto finalized = state.aggregator->advanceWatermarkForSymbol(
              advance.symbol, advance.watermark_ms);
          one_minute.insert(one_minute.end(),
                            std::make_move_iterator(finalized.begin()),
                            std::make_move_iterator(finalized.end()));
          if (advance.reason == arrakis::streaming::WatermarkCandidate::
                                    Advance::Reason::feed_idleness)
            ++idle_advances;
          else
            ++event_time_advances;
        }
        metrics.observe_seconds("arrakis_stage_duration_seconds{stage=\"consume_to_watermark\"}",
            std::chrono::duration<double>(std::chrono::steady_clock::now() -
                std::chrono::steady_clock::time_point(std::chrono::nanoseconds(consumed_at.monotonic_ns))).count());
        const auto watermark_emit_start = std::chrono::steady_clock::now();
        auto finalized_five = state.aggregator->drainCompletedFiveMinuteBars();
        five_minute.insert(five_minute.end(),
                           std::make_move_iterator(finalized_five.begin()),
                           std::make_move_iterator(finalized_five.end()));
        const auto late_count = state.aggregator->late_count();
        static_cast<void>(state.aggregator->onTrade(trade, record->offset));
        if (state.aggregator->late_count() != late_count)
          late = state.aggregator->drainLateTrades();
        std::vector<arrakis::database::BarOutput> outputs;
        for (const auto &bar : one_minute)
          outputs.push_back({bar.event_id, config.one_minute_topic, bar.symbol,
                             arrakis::streaming::serialize_bar(bar)});
        for (const auto &bar : five_minute)
          outputs.push_back({bar.event_id, config.five_minute_topic, bar.symbol,
                             arrakis::streaming::serialize_bar(bar)});
        const auto window_start =
            (trade.source_timestamp_unix_ms / 60000U) * 60000U;
        const auto window_end = window_start + 60000U;
        for (const auto &late_trade : late) {
          const auto id = "bar-aggregator:late:" + record->topic + ":" +
                          std::to_string(record->partition) + ":" +
                          std::to_string(record->offset);
          const auto payload = arrakis::streaming::serialize_late_trade(
              late_trade.trade, late_trade.reason, record->topic,
              record->partition, record->offset, record->key, record->payload,
              static_cast<std::int64_t>(window_start),
              static_cast<std::int64_t>(window_end),
              static_cast<std::int64_t>(
                  state.aggregator->watermarkForSymbol(trade.symbol)));
          outputs.push_back({id, config.late_trade_topic, id, payload});
        }
        metrics.observe_seconds("arrakis_stage_duration_seconds{stage=\"watermark_to_emit\"}",
            std::chrono::duration<double>(std::chrono::steady_clock::now() - watermark_emit_start).count());
        for (const auto &symbol_watermark : state.watermark->snapshot().symbols) {
          const auto lag_ms = symbol_watermark.maximum_event_time_ms >= symbol_watermark.watermark_ms
              ? symbol_watermark.maximum_event_time_ms - symbol_watermark.watermark_ms : 0U;
          metrics.set_seconds("arrakis_watermark_lag_seconds{symbol=\"" + symbol_watermark.symbol + "\"}",
              static_cast<double>(lag_ms) / 1000.0);
        }
        metrics.increment("arrakis_market_events_processed_total");
        if (!late.empty()) metrics.increment("arrakis_late_events_total", late.size());
        std::vector<std::string> finalized_ids;
        for (const auto &bar : one_minute)
          for (const auto &id : bar.trade_event_ids)
            finalized_ids.push_back(id.event_id);
        for (const auto &bar : five_minute)
          for (const auto &id : bar.trade_event_ids)
            finalized_ids.push_back(id.event_id);
        const auto symbol_state =
            arrakis::bar_aggregator::BarAggregatorSymbolState{
                trade.symbol,
                state.aggregator->maximumEventTimeForSymbol(trade.symbol),
                state.aggregator->watermarkForSymbol(trade.symbol)};
        const auto payload = arrakis::streaming::serialize_trade(trade);
        const auto digest = arrakis::market::semantic_trade_sha256(trade);
        const auto candidate_checkpoint = state.watermark->snapshot();
        for (const auto &candidate_symbol : candidate_checkpoint.symbols) {
          std::lock_guard lock(watermark_trace_mutex);
          watermark_trace.advance(candidate_symbol.symbol,
                                   candidate_symbol.watermark_ms);
        }
        std::vector<arrakis::bar_aggregator::BarAggregatorSymbolState>
            all_symbol_states;
        all_symbol_states.reserve(candidate_checkpoint.symbols.size());
        for (const auto &item : candidate_checkpoint.symbols)
          all_symbol_states.push_back(
              {item.symbol, item.maximum_event_time_ms, item.watermark_ms});
        const auto &trace_event_id = trade.source_occurrence_id.empty()
                                         ? trade.event_id
                                         : trade.source_occurrence_id;
        for (const auto &bar : one_minute)
          audit_finalized_bar(bar, metrics);
        for (const auto &bar : five_minute)
          audit_finalized_bar(bar, metrics);
        arrakis::observability::stage_trace().mark(
            trace_event_id, "aggregation_begin", "raw_kafka_consume",
            consumed_at.unix_ns, consumed_at.monotonic_ns);
        arrakis::observability::stage_trace().mark(
            trace_event_id,
            late.empty() ? "aggregation_admitted"
                         : "aggregation_late_side_output",
            "aggregation_begin");
        bool durable_new_occurrence = true;
        if (batch_mode) {
          arrakis::database::AggregationCheckpointBatchRecord batch_record;
          batch_record.source_offset = record->offset;
          batch_record.trade = trade;
          batch_record.normalized_trade_payload = payload;
          batch_record.semantic_payload_sha256 = digest;
          batch_record.retain_unfinalized_trade = late.empty();
          batch_record.disposition = late.empty()
              ? arrakis::database::AdmissionDisposition::admitted_to_bar
              : arrakis::database::AdmissionDisposition::late_side_output;
          batch_record.disposition_reason = late.empty()
              ? "accepted into event-time aggregation"
              : late.front().reason;
          if (queue_batch_record(state, std::move(batch_record), next_offset,
                                 one_minute, five_minute, outputs, finalized_ids))
            if (const auto request = flush_batch(state, snapshot))
              commands.emplace_back(*request);
        } else {
        {
          arrakis::runtime::ScopedMetricsTimer checkpoint_timer(
          metrics, "arrakis_checkpoint_duration_seconds{store=\"postgres\",mode=\"per_record\"}");
          // The exact identity INSERT in this same transaction is the
          // authoritative admission check; a conflict rolls the whole
          // projection transition back before its source offset is advanced.
          metrics.increment("arrakis_dedup_exact_ledger_checkpoint_checks_total");
          arrakis::observability::stage_trace().mark(
              trace_event_id, "postgres_checkpoint_begin");
          try {
            database_for_current_thread().persist_aggregation_transition(
                state.checkpoint, next_offset, state.checkpoint_next_offset,
                symbol_state, trade, payload, digest, record->offset,
                late.empty(), one_minute, five_minute, outputs, finalized_ids,
                all_symbol_states,
                watermark_checkpoint_json(candidate_checkpoint),
                late.empty()
                    ? arrakis::database::AdmissionDisposition::admitted_to_bar
                    : arrakis::database::AdmissionDisposition::late_side_output,
                late.empty() ? "accepted into event-time aggregation"
                             : late.front().reason);
            arrakis::observability::stage_trace().mark(
                trace_event_id, "postgres_checkpoint_commit");
            auto &stage_trace = arrakis::observability::stage_trace();
            for (const auto &bar : one_minute)
              stage_trace.mark(bar.event_id, "bar_checkpoint_persist",
                               trace_event_id);
            for (const auto &bar : five_minute)
              stage_trace.mark(bar.event_id, "bar_checkpoint_persist",
                               trace_event_id);
          } catch (const arrakis::database::ExistingAggregationOccurrence &) {
            arrakis::observability::stage_trace().mark(
                trace_event_id, "postgres_checkpoint_duplicate");
            durable_new_occurrence = false;
            state.aggregator =
                std::make_unique<arrakis::bar_aggregator::BarAggregator>(
                    config.bar_interval_seconds,
                    config.allowed_lateness_seconds,
                    config.deduplication_window_minutes,
                    std::chrono::seconds(1),
                    state.bloom_exact ? 0U
                                      : config.maximum_deduplication_entries,
                    !state.bloom_exact);
            state.watermark =
                std::make_unique<arrakis::streaming::WatermarkCandidate>(
                    watermark_config);
            const auto prior_checkpoint = restore_projection(state);
            if (prior_checkpoint.processed_next_offset !=
                state.checkpoint_next_offset)
              throw std::runtime_error("checkpoint changed while recovering a "
                                       "duplicate source occurrence");
            database_for_current_thread().advance_duplicate_aggregation_checkpoint(
                state.checkpoint, next_offset, state.checkpoint_next_offset,
                trade, digest, record->offset);
            metrics.increment("trade_events_duplicate_total");
            metrics.increment("arrakis_dedup_exact_duplicates_total{mode=\"" + dedup_mode_label + "\"}");
          }
          if (!batch_mode) {
            classify_bloom_result(!durable_new_occurrence);
            if (!durable_new_occurrence && state.bloom_exact &&
                !bloom_maybe_present)
              metrics.increment("arrakis_dedup_bloom_duplicate_misses_total");
          }
          if (durable_new_occurrence && state.bloom_exact) {
            auto &filter = state.bloom_by_symbol[trade.symbol];
            if (!filter)
              filter = std::make_unique<arrakis::streaming::RotatingBloomHint>(
                  bloom_config);
            filter->insert(trade.event_id, trade.source_timestamp_unix_ms);
            update_bloom_owned_bytes(state);
            if (bloom_maybe_present)
              metrics.increment(
                  "arrakis_dedup_bloom_false_positive_hints_total");
          }
          if (durable_new_occurrence) {
            if (clock_domain_rebased)
              metrics.increment("arrakis_watermark_clock_domain_rebases_total");
            if (idle_advances != 0U)
              metrics.increment("arrakis_watermark_idle_advances_total",
                                idle_advances);
            if (event_time_advances != 0U)
              metrics.increment("arrakis_watermark_event_time_advances_total",
                                event_time_advances);
          }
          if (durable_new_occurrence &&
              (!one_minute.empty() || !five_minute.empty())) {
            metrics.increment("database_bar_insert_success_total",
                              one_minute.size() + five_minute.size());
            metrics.increment("one_minute_bars_finalized_total",
                              one_minute.size());
            metrics.increment("five_minute_bars_finalized_total",
                              five_minute.size());
          }
        }
        }
        if (durable_new_occurrence) {
          auto &trace = arrakis::observability::stage_trace();
          const auto trace_bar =
              [&trace](const arrakis::bar_aggregator::MarketBar &bar) {
                for (const auto &occurrence : bar.trade_event_ids) {
                  if (occurrence.event_id.empty())
                    continue;
                  trace.link(bar.event_id, occurrence.event_id,
                             "raw_occurrence_to_bar",
                             occurrence.received_time_ms,
                             occurrence.received_time_ms);
                  trace.link(bar.event_id, occurrence.event_id,
                             "raw_occurrence_to_emit",
                             occurrence.received_time_ms,
                             occurrence.received_time_ms);
                }
              };
          for (const auto &bar : one_minute)
            trace_bar(bar);
          for (const auto &bar : five_minute)
            trace_bar(bar);
        }
        metrics.increment("trade_events_consumed_total");
        if (!batch_mode)
          metrics.increment("arrakis_aggregation_checkpoint_transactions_total");
        if (durable_new_occurrence && !late.empty()) metrics.increment("late_trades_total", late.size());
        if (!batch_mode) {
          state.checkpoint_next_offset = next_offset;
          if (snapshot.assignment_epoch != state.assignment_epoch)
              throw std::runtime_error("partition ownership changed after PostgreSQL checkpoint commit");
          trigger_test_failpoint("after_aggregation_checkpoint_commit_before_kafka_tx", outputs.size());
          wait_at_test_failpoint("after_aggregation_checkpoint_commit_before_kafka_tx", outputs.size());
          arrakis::observability::stage_trace().mark(trace_event_id, "checkpoint_persist", "aggregation_begin");
          commands.emplace_back(arrakis::bar_aggregator::CommitRequest{
              state.checkpoint.partition, next_offset, trace_event_id, false});
        }
        if (durable_new_occurrence && !late.empty()) metrics.increment("late_trades_side_output_total", late.size());
        return commands;
            });
        };
        if (worker_config.worker_count == 1U) {
          const auto commands = process_record();
          execute_commands(commands, assignment_snapshot);
        } else {
          dispatch_concurrent_work(record_partition, &partition_state,
                                   assignment_snapshot,
                                   std::move(process_record));
        }
    }
    if (worker_config.worker_count == 1U && checkpoint_batch_config.mode ==
        arrakis::bar_aggregator::HybridCheckpointMode::batch) {
      if (consumer.assignment_epoch() == seen_assignment_epoch) {
        const auto assignment_snapshot = capture_assignment_snapshot();
        for (auto &[partition, state] : partitions) {
          if (state.assignment_epoch == assignment_snapshot.assignment_epoch &&
              assignment_snapshot.owns(partition))
            if (const auto request = flush_batch(state, assignment_snapshot))
              execute_commands({*request}, assignment_snapshot);
        }
      } else {
        partitions.clear(); // uncommitted tail is replayed from Kafka on the next owner.
      }
    }
    if (worker_pool) {
      wait_for_concurrent_idle(std::chrono::seconds(30), "shutdown drain");
      fail_closed_if_requested();
      if (checkpoint_batch_config.mode ==
          arrakis::bar_aggregator::HybridCheckpointMode::batch) {
        const auto final_snapshot = capture_assignment_snapshot();
        std::vector<std::pair<std::int32_t, HybridPartitionState*>> states;
        {
          std::lock_guard lock(partitions_mutex);
          for (const auto partition : final_snapshot.assigned_partitions) {
            const auto found = partitions.find(partition);
            if (found != partitions.end() &&
                found->second.assignment_epoch == final_snapshot.assignment_epoch)
              states.emplace_back(partition, &found->second);
          }
        }
        for (const auto& [partition, state] : states)
          dispatch_concurrent_work(partition, state, final_snapshot,
              [&, state, final_snapshot] {
                if (state->batch.records.empty())
                  return std::vector<
                      arrakis::bar_aggregator::HybridConsumerCommand>{};
                if (const auto request = flush_batch(*state, final_snapshot))
                  return std::vector<
                      arrakis::bar_aggregator::HybridConsumerCommand>{*request};
                return std::vector<
                    arrakis::bar_aggregator::HybridConsumerCommand>{};
              });
        wait_for_concurrent_idle(std::chrono::seconds(30),
                                 "final batch checkpoint drain");
        fail_closed_if_requested();
      }
      worker_pool->shutdown();
      serial_committer->shutdown();
      settle_revoked_pause_times();
      if (worker_completions)
        worker_completions->close();
      if (poller_actions)
        poller_actions->close();
    }
    return EXIT_SUCCESS;
}
}

int main() {
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try {
        const auto brokers = env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092");
        const auto config_path = env("ARRAKIS_BAR_CONFIG", "config/bar_aggregator.json");
        const auto trace_offsets = env("ARRAKIS_TEST_TRACE_OFFSETS", "0") == "1";
        const auto config = arrakis::runtime::load_bar_config(config_path);
        if (env("ARRAKIS_BAR_AGGREGATION_MODE", "legacy") == "hybrid")
            return run_hybrid_aggregation(config, brokers);
        const std::unordered_set<std::string> allowed_symbols(
            config.allowed_symbols.begin(), config.allowed_symbols.end());
        arrakis::runtime::Metrics metrics;
        arrakis::runtime::MetricsServer metrics_server(metrics, config.metrics_port);
        arrakis::streaming::KafkaConsumer consumer(brokers, config.consumer_group, config.input_topic, true);
        arrakis::streaming::KafkaProducer bar_producer(brokers, "bar-aggregator-bars-v1");
        arrakis::streaming::KafkaProducer dead_letter_producer(brokers, "bar-aggregator-dlq-v1");
        arrakis::streaming::KafkaProducer late_trade_producer(brokers, "bar-aggregator-late-v1");
        arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
        database.prune_stream_recovery_state(config.deduplication_window_minutes);
        arrakis::bar_aggregator::BarAggregator aggregator(
            config.bar_interval_seconds,
            config.allowed_lateness_seconds,
            config.deduplication_window_minutes,
            std::chrono::seconds(1),
            config.maximum_deduplication_entries);
        const auto recovered_trade_ids = database.recent_trade_event_ids(
            config.deduplication_window_minutes, config.maximum_deduplication_entries);
        aggregator.restoreDeduplicationEntries(recovered_trade_ids);
        const auto recovery_seed_bars = database.incomplete_five_minute_seed_bars();
        for (const auto& bar : recovery_seed_bars) aggregator.restoreCompletedMinuteBar(bar);
        const auto recovered_bar_frontiers = database.finalized_bar_frontiers();
        for (const auto& [symbol, frontier_ms] : recovered_bar_frontiers) {
            static_cast<void>(aggregator.advanceWatermarkForSymbol(symbol, frontier_ms));
        }
        const auto recovery_finalized_five_minute_bars = aggregator.drainCompletedFiveMinuteBars();
        if (trace_offsets) {
            std::cerr << "ARRAKIS_TEST_TRACE restored_trade_ids=" << recovered_trade_ids.size()
                      << " finalized_bar_frontiers=" << recovered_bar_frontiers.size()
                      << " five_minute_seed_bars=" << recovery_seed_bars.size()
                      << " active_window_snapshot=not_restored\n";
        }
        std::unordered_map<std::string, std::uint64_t> maximum_event_time;
        WatermarkTraceTracker watermark_trace;
        arrakis::streaming::OffsetCommitFrontier commit_frontier;
        metrics.set("kafka_consumer_lag_available", 0);
        metrics.set("bar_aggregator_deduplication_cache_capacity",
                    static_cast<std::int64_t>(config.maximum_deduplication_entries));
        metrics.set("bar_aggregator_deduplication_cache_entries",
                    static_cast<std::int64_t>(aggregator.deduplication_cache_size()));
        metrics.set("bar_aggregator_deduplication_entries_restored",
                    static_cast<std::int64_t>(recovered_trade_ids.size()));
        metrics.set("kafka_bar_producer_queue_full_retries_total", 0);
        metrics.set("kafka_dead_letter_producer_queue_full_retries_total", 0);
        auto next_lag_refresh = std::chrono::steady_clock::time_point{};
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

        const auto commit_ready_offsets = [&] {
            for (const auto& position : commit_frontier.ready()) {
                if (trace_offsets) std::cerr << "ARRAKIS_TEST_TRACE commit_attempt partition=" << position.partition
                                             << " next_offset=" << position.next_offset << '\n';
                const auto commit_trace_id = config.input_topic + ":" +
                    std::to_string(position.partition) + ":" +
                    std::to_string(position.next_offset);
                auto& stage_trace = arrakis::observability::stage_trace();
                stage_trace.mark(commit_trace_id, "offset_commit_begin");
                if (!consumer.commit_position(config.input_topic, position.partition, position.next_offset)) {
                    stage_trace.mark(commit_trace_id, "offset_commit_deferred");
                    metrics.increment("kafka_offset_commit_deferrals_total");
                    continue;
                }
                stage_trace.mark(commit_trace_id, "offset_commit_complete");
                commit_frontier.mark_committed(position);
            }
        };

        const auto publish_dead_letter = [&](const arrakis::streaming::KafkaRecord& record,
                                             std::string_view error_code,
                                             std::string_view description) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto dead_letter = arrakis::streaming::serialize_dead_letter(
                "bar-aggregator", record.payload, error_code, description, now,
                record.topic, record.partition, record.offset, record.key);
            const auto event_id = "bar-aggregator:dead-letter:" + record.topic + ":" +
                std::to_string(record.partition) + ":" + std::to_string(record.offset);
            dead_letter_producer.publish(config.dead_letter_topic, event_id, dead_letter);
            dead_letter_producer.flush(std::chrono::seconds(5));
            metrics.set("kafka_dead_letter_producer_queue_full_retries_total",
                        static_cast<std::int64_t>(dead_letter_producer.queue_full_retries()));
            // The source offset is committed by the caller only after the DLQ
            // record is durably acknowledged. A crash in this interval may
            // publish a duplicate DLQ record on replay, which is why the
            // deterministic event ID and source coordinates are preserved.
            trigger_test_failpoint("after_dead_letter_publish_before_source_commit");
            metrics.increment("trade_events_dead_lettered_total");
        };

        const auto publish_late_trade = [&](const arrakis::streaming::KafkaRecord& record,
                                             const arrakis::market::NormalizedTrade& trade,
                                             std::int64_t window_start_ms,
                                             std::int64_t window_end_ms,
                                             std::int64_t watermark_ms) {
            constexpr std::string_view reason = "trade arrived after its per-symbol window was finalized";
            const auto payload = arrakis::streaming::serialize_late_trade(
                trade, reason, record.topic, record.partition, record.offset, record.key,
                record.payload, window_start_ms, window_end_ms, watermark_ms);
            const auto event_id = "bar-aggregator:late:" + record.topic + ":" +
                std::to_string(record.partition) + ":" + std::to_string(record.offset);
            const arrakis::bar_aggregator::DeduplicationEntry occurrence{
                trade.symbol, trade.event_id, trade.source_timestamp_unix_ms,
                arrakis::market::semantic_trade_sha256(trade)};
            const arrakis::database::BarOutput intent{event_id, config.late_trade_topic, event_id, payload};
            if (database.persist_late_trade_intent(occurrence, intent)) {
                trigger_test_failpoint("after_late_intent_commit_before_publish");
                late_trade_producer.publish(config.late_trade_topic, event_id, payload);
                late_trade_producer.flush(std::chrono::seconds(5));
                database.mark_bar_outputs_published({event_id});
                metrics.increment("late_trades_side_output_total");
            }
            // PostgreSQL durably records both the occurrence identity and the
            // output intent before Kafka publication; a later source replay is
            // suppressed by the durable exact identity ledger.
            trigger_test_failpoint("after_late_publish_before_source_commit");
        };

        const auto deliver_pending_bar_outputs = [&] {
            while (true) {
                const auto outputs = database.pending_bar_outputs(500);
                if (outputs.empty()) return;
                std::vector<std::string> event_ids;
                event_ids.reserve(outputs.size());
                for (const auto& output : outputs) {
                    arrakis::observability::stage_trace().mark(
                        output.event_id, "legacy_outbox_publish_begin");
                    bar_producer.publish(output.topic, output.key, output.payload);
                    event_ids.push_back(output.event_id);
                }
                bar_producer.flush(std::chrono::seconds(5));
                for (const auto& output : outputs)
                    arrakis::observability::stage_trace().mark(
                        output.event_id, "legacy_outbox_publish_complete");
                metrics.set("kafka_bar_producer_queue_full_retries_total",
                            static_cast<std::int64_t>(bar_producer.queue_full_retries()));
                database.mark_bar_outputs_published(event_ids);
                for (const auto& output : outputs) {
                    if (output.topic == config.one_minute_topic ||
                        output.topic == config.five_minute_topic)
                        arrakis::observability::stage_trace().mark(
                            output.event_id, "emit");
                }
                database.prune_stream_recovery_state(config.deduplication_window_minutes);
                metrics.increment("bar_aggregator_outbox_outputs_published_total", outputs.size());
            }
        };

        if (!recovery_finalized_five_minute_bars.empty()) {
            std::vector<arrakis::database::BarOutput> recovery_outputs;
            recovery_outputs.reserve(recovery_finalized_five_minute_bars.size());
            for (const auto& bar : recovery_finalized_five_minute_bars) {
                recovery_outputs.push_back({bar.event_id, config.five_minute_topic, bar.symbol,
                                            arrakis::streaming::serialize_bar(bar)});
            }
            database.persist_bars({}, recovery_finalized_five_minute_bars, recovery_outputs);
        }
        deliver_pending_bar_outputs();

        while (running != 0) {
            const auto record = consumer.poll(std::chrono::milliseconds(250));
            metrics.set("kafka_consumer_assigned_partitions",
                        static_cast<std::int64_t>(consumer.assigned_partitions().size()));
            const auto consumed_at = arrakis::observability::stage_stamp();
            const auto transient_errors = consumer.transient_errors();
            if (transient_errors > observed_transient_errors) {
                metrics.increment("kafka_consumer_transient_errors_total",
                                  transient_errors - observed_transient_errors);
                observed_transient_errors = transient_errors;
            }
            refresh_consumer_lag();
            if (!record) {
                commit_ready_offsets();
                continue;
            }
            arrakis::runtime::ScopedMetricsTimer processing_timer(metrics, "bar_aggregator_processing_seconds");
            if (commit_frontier.already_committed(*record)) {
                metrics.increment("kafka_committed_replays_skipped_total");
                continue;
            }
            commit_frontier.observe(*record);

            arrakis::market::NormalizedTrade trade;
            try {
                trade = arrakis::streaming::deserialize_trade(record->payload);
            } catch (const std::exception& error) {
                publish_dead_letter(*record, "invalid_trade_event", error.what());
                commit_ready_offsets();
                std::cerr << "{\"service\":\"bar-aggregator\",\"event\":\"dead_lettered\",\"topic\":\""
                          << record->topic << "\",\"partition\":" << record->partition
                          << ",\"offset\":" << record->offset << "}\n";
                continue;
            }

            if (!allowed_symbols.contains(trade.symbol)) {
                publish_dead_letter(*record, "unsupported_symbol",
                                    "trade symbol is outside the configured ETF universe");
                metrics.increment("trade_events_unsupported_symbol_total");
                commit_ready_offsets();
                continue;
            }
            if (record->key != trade.symbol) {
                publish_dead_letter(*record, "market_key_symbol_mismatch",
                                    "Kafka key must equal the normalized trade symbol for stable partition ordering");
                commit_ready_offsets();
                continue;
            }

            metrics.increment("trade_events_consumed_total");
            auto& stage_trace = arrakis::observability::stage_trace();
            const auto& trace_event_id = trade.source_occurrence_id.empty() ? trade.event_id : trade.source_occurrence_id;
            stage_trace.mark(trace_event_id, "consume", {}, consumed_at.unix_ns, consumed_at.monotonic_ns);
            maximum_event_time[trade.symbol] = std::max(
                maximum_event_time[trade.symbol], trade.source_timestamp_unix_ms);
            if (trace_offsets) std::cerr << "ARRAKIS_TEST_TRACE input partition=" << record->partition
                << " offset=" << record->offset << " event_id=" << trade.event_id
                << " event_time_ms=" << trade.source_timestamp_unix_ms
                << " symbol_high_watermark_ms=" << maximum_event_time[trade.symbol] << '\n';
            const auto duplicates_before = aggregator.duplicate_count();
            const auto late_before = aggregator.late_count();
            try {
                static_cast<void>(aggregator.onTrade(trade, record->offset));
            } catch (const arrakis::bar_aggregator::DeduplicationCapacityExceeded&) {
                metrics.increment("bar_aggregator_deduplication_capacity_failures_total");
                metrics.set("bar_aggregator_deduplication_cache_entries",
                            static_cast<std::int64_t>(aggregator.deduplication_cache_size()));
                throw;
            }
            metrics.set("bar_aggregator_deduplication_cache_entries",
                        static_cast<std::int64_t>(aggregator.deduplication_cache_size()));
            std::vector<arrakis::bar_aggregator::LateTrade> newly_late_trades;
            if (aggregator.late_count() != late_before) newly_late_trades = aggregator.drainLateTrades();
            if (trace_offsets) std::cerr << "ARRAKIS_TEST_TRACE classification event_id=" << trade.event_id
                << " duplicate=" << (aggregator.duplicate_count() != duplicates_before)
                << " late=" << newly_late_trades.size() << '\n';

            const auto interval_ms = static_cast<std::uint64_t>(config.bar_interval_seconds) * 1000U;
            const auto bar_start_ms = (trade.source_timestamp_unix_ms / interval_ms) * interval_ms;
            watermark_trace.track(trace_event_id, trade.symbol,
                                  trade.source_timestamp_unix_ms, interval_ms);
            if (aggregator.duplicate_count() == duplicates_before && aggregator.late_count() == late_before) {
                commit_frontier.hold(bar_key(trade.symbol, bar_start_ms), record->partition, record->offset);
            } else if (aggregator.late_count() != late_before) {
                const auto calculated_watermark = maximum_event_time[trade.symbol] >
                        static_cast<std::uint64_t>(config.allowed_lateness_seconds) * 1000U
                    ? maximum_event_time[trade.symbol] -
                        static_cast<std::uint64_t>(config.allowed_lateness_seconds) * 1000U
                    : 0U;
                const auto watermark_ms = std::max(calculated_watermark, aggregator.watermarkForSymbol(trade.symbol));
                const auto window_end_ms = bar_start_ms + interval_ms;
                for (const auto& late_trade : newly_late_trades) {
                    publish_late_trade(*record, late_trade.trade,
                        static_cast<std::int64_t>(bar_start_ms),
                        static_cast<std::int64_t>(window_end_ms),
                        static_cast<std::int64_t>(watermark_ms));
                }
            }

            const auto lateness_ms = static_cast<std::uint64_t>(config.allowed_lateness_seconds) * 1000U;
            const auto watermark = maximum_event_time[trade.symbol] > lateness_ms
                ? maximum_event_time[trade.symbol] - lateness_ms : 0U;
            const auto one_minute = aggregator.advanceWatermarkForSymbol(trade.symbol, watermark);
            watermark_trace.advance(trade.symbol, watermark);
            stage_trace.mark(trace_event_id, "watermark_advance");
            const auto five_minute = aggregator.drainCompletedFiveMinuteBars();
            if (!one_minute.empty() || !five_minute.empty()) {
                std::vector<arrakis::database::BarOutput> outputs;
                outputs.reserve(one_minute.size() + five_minute.size());
                const auto append_outputs = [&](const auto& bars, const std::string& topic) {
                    for (const auto& bar : bars) {
                        outputs.push_back({bar.event_id, topic, bar.symbol,
                            arrakis::streaming::serialize_bar(bar)});
                    }
                };
                append_outputs(one_minute, config.one_minute_topic);
                append_outputs(five_minute, config.five_minute_topic);
                for (const auto& output : outputs)
                    stage_trace.mark(output.event_id, "postgres_bar_transaction_begin");
                constexpr int maximum_attempts = 4;
                for (int attempt = 0; ; ++attempt) {
                    try {
                        database.persist_bars(one_minute, five_minute, outputs);
                        for (const auto& output : outputs)
                            stage_trace.mark(output.event_id, "postgres_bar_transaction_commit");
                        break;
                    } catch (const std::exception&) {
                        if (attempt + 1 >= maximum_attempts) {
                            metrics.increment("database_bar_persist_failures_total");
                            throw;
                        }
                        metrics.increment("database_bar_persist_retries_total");
                        std::this_thread::sleep_for(std::chrono::milliseconds(100 * (1 << attempt)));
                    }
                }
                const auto link_bar = [&stage_trace](const auto& bar) {
                    for (const auto& occurrence : bar.trade_event_ids) {
                        if (occurrence.event_id.empty()) continue;
                        stage_trace.link(bar.event_id, occurrence.event_id,
                                         "raw_occurrence_to_emit",
                                         occurrence.received_time_ms,
                                         occurrence.received_time_ms);
                    }
                };
                for (const auto& bar : one_minute) link_bar(bar);
                for (const auto& bar : five_minute) link_bar(bar);
                trigger_test_failpoint("after_bar_persist_before_publish", five_minute);
                wait_at_test_failpoint("before_bar_output_publish", five_minute);
                deliver_pending_bar_outputs();
                trigger_test_failpoint("after_bar_publish_before_source_commit", five_minute);
                metrics.increment("database_bar_insert_success_total", one_minute.size() + five_minute.size());
                metrics.increment("one_minute_bars_finalized_total", one_minute.size());
                metrics.increment("five_minute_bars_finalized_total", five_minute.size());
                for (const auto& bar : one_minute) {
                    commit_frontier.release(bar_key(
                        bar.symbol, static_cast<std::uint64_t>(bar.bar_start.time_since_epoch().count())));
                }
            }
            metrics.increment("late_trades_total", newly_late_trades.size());
            commit_ready_offsets();
        }
        bar_producer.flush(std::chrono::seconds(5));
        dead_letter_producer.flush(std::chrono::seconds(5));
        late_trade_producer.flush(std::chrono::seconds(5));
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << boost::json::serialize(boost::json::object{
            {"service", "bar-aggregator"}, {"event", "fatal"}, {"error", error.what()}}) << '\n';
        return EXIT_FAILURE;
    }
}
