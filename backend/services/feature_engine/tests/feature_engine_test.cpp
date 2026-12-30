#include "feature_engine/feature_engine.hpp"
#include "feature_engine/config.hpp"
#include "feature_engine/serialization.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "feature_error_event.pb.h"
#include "feature_event.pb.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace {
arrakis::bar_aggregator::MarketBar make_bar(const std::string& symbol, int index) {
    const auto end = static_cast<std::int64_t>(index + 1) * 300000;
    const double close = 100.0 + static_cast<double>(index) * 0.1 + static_cast<double>(symbol.size());
    return {symbol + ":5m:" + std::to_string(end), symbol, "5m",
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{end - 300000}},
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{end}},
        close, close + 1.0, close - 1.0, close, 1000.0 + index, 10,
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{end - 300000}},
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{end}}, true, {},
        static_cast<std::uint64_t>(end + 100), static_cast<std::uint64_t>(end + 200)};
}
}

TEST(FeatureEngineTest, EmitsOnlyAfterWarmupWithDeterministicSchema) {
    arrakis::feature_engine::FeatureConfig config;
    config.sector_symbols = {"XLC", "XLY", "XLP", "XLE", "XLF", "XLV", "XLI", "XLB", "XLRE", "XLK", "XLU"};
    config.context_symbols = {"SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
    config.maximum_history_bars = 120;
    arrakis::feature_engine::SectorFeatureEngine engine(config);
    std::size_t emitted = 0;
    bool checked_source_provenance = false;
    for (int index = 0; index < 30; ++index) {
        std::map<std::string, arrakis::bar_aggregator::MarketBar> bars;
        for (const auto& symbol : config.sector_symbols) bars.emplace(symbol, make_bar(symbol, index));
        for (const auto& symbol : config.context_symbols) bars.emplace(symbol, make_bar(symbol, index));
        const auto time = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{static_cast<std::int64_t>(index + 1) * 300000}};
        const auto features = engine.add_aligned(time, bars);
        emitted += features.size();
        for (const auto& feature : features) {
            EXPECT_EQ(feature.names.size(), feature.values.size());
            EXPECT_EQ(feature.names.size(), engine.schema().names.size());
            EXPECT_EQ(feature.schema_hash, engine.schema().hash);
            EXPECT_EQ(feature.source_min_received_timestamp_unix_ms,
                      static_cast<std::uint64_t>(feature.event_time.time_since_epoch().count() + 100));
            EXPECT_EQ(feature.source_max_received_timestamp_unix_ms,
                      static_cast<std::uint64_t>(feature.event_time.time_since_epoch().count() + 200));
            EXPECT_TRUE(std::all_of(feature.values.begin(), feature.values.end(), [](double value) { return std::isfinite(value); }));
            if (!checked_source_provenance) {
                const auto encoded = arrakis::feature_engine::serialize_feature(feature);
                const std::string wire(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                market::features::v1::FeatureEvent event;
                ASSERT_TRUE(event.ParseFromString(wire));
                EXPECT_EQ(event.source_min_received_timestamp_unix_ms(),
                          static_cast<std::int64_t>(feature.source_min_received_timestamp_unix_ms));
                EXPECT_EQ(event.source_max_received_timestamp_unix_ms(),
                          static_cast<std::int64_t>(feature.source_max_received_timestamp_unix_ms));
                checked_source_provenance = true;
            }
        }
    }
    EXPECT_GT(emitted, 0U);
    EXPECT_EQ(engine.history_size("XLC"), 30U);
}

TEST(FeatureEngineTest, RestoresBoundedHistoryBeforeProcessingNewBars) {
    arrakis::feature_engine::FeatureConfig config;
    config.sector_symbols = {"XLC", "XLY", "XLP", "XLE", "XLF", "XLV", "XLI", "XLB", "XLRE", "XLK", "XLU"};
    config.context_symbols = {"SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
    config.maximum_history_bars = 30;
    arrakis::feature_engine::SectorFeatureEngine restored(config);
    arrakis::feature_engine::SectorFeatureEngine fresh(config);

    for (const auto& symbol : config.sector_symbols) {
        std::vector<arrakis::bar_aggregator::MarketBar> bars;
        for (int index = 0; index < 30; ++index) bars.push_back(make_bar(symbol, index));
        restored.restore_history(symbol, bars);
    }
    for (const auto& symbol : config.context_symbols) {
        std::vector<arrakis::bar_aggregator::MarketBar> bars;
        for (int index = 0; index < 30; ++index) bars.push_back(make_bar(symbol, index));
        restored.restore_history(symbol, bars);
    }

    const auto event_time = std::chrono::sys_time<std::chrono::milliseconds>{
        std::chrono::milliseconds{31 * 300000}};
    std::map<std::string, arrakis::bar_aggregator::MarketBar> next_bars;
    for (const auto& symbol : config.sector_symbols) next_bars.emplace(symbol, make_bar(symbol, 30));
    for (const auto& symbol : config.context_symbols) next_bars.emplace(symbol, make_bar(symbol, 30));

    const auto restored_features = restored.add_aligned(event_time, next_bars);
    const auto fresh_features = fresh.add_aligned(event_time, next_bars);
    EXPECT_EQ(restored_features.size(), config.sector_symbols.size());
    EXPECT_TRUE(fresh_features.empty());
    EXPECT_EQ(restored.history_size("XLK"), 30U);
    EXPECT_TRUE(restored.contains_bar("XLK", event_time, next_bars.at("XLK").event_id));
    EXPECT_THROW(static_cast<void>(restored.contains_bar("XLK", event_time, "different-id")), std::runtime_error);
    EXPECT_THROW(restored.restore_history("XLK", {make_bar("SPY", 31)}), std::invalid_argument);
}

TEST(AlignmentBufferTest, CompletesOutOfOrderAndExpiresMissingSymbols) {
    using namespace std::chrono_literals;
    arrakis::feature_engine::TimestampAlignmentBuffer buffer({"XLC", "SPY"}, 1s);
    const auto first = make_bar("SPY", 1);
    const auto second = make_bar("XLC", 1);
    EXPECT_TRUE(buffer.add(first));
    EXPECT_FALSE(buffer.complete(first.bar_end));
    EXPECT_FALSE(buffer.add(second));
    EXPECT_TRUE(buffer.contains_symbol(first.bar_end, "SPY"));
    EXPECT_TRUE(buffer.contains_symbol(first.bar_end, "XLC"));
    EXPECT_FALSE(buffer.contains_symbol(first.bar_end, "QQQ"));
    EXPECT_TRUE(buffer.complete(first.bar_end));
    ASSERT_TRUE(buffer.take(first.bar_end).has_value());
    EXPECT_EQ(buffer.size(), 0U);
}

TEST(EventIdCacheTest, DeduplicatesRestoresAndPrunesAtRetentionBoundary) {
    using namespace std::chrono_literals;
    using arrakis::feature_engine::EventIdCache;
    using arrakis::feature_engine::Timestamp;
    EventIdCache cache(10s, 4U);
    const Timestamp first{1000ms};
    const Timestamp boundary{11000ms};

    EXPECT_TRUE(cache.insert("restored-id", first));
    EXPECT_FALSE(cache.insert("restored-id", first));
    EXPECT_TRUE(cache.contains("restored-id"));
    EXPECT_EQ(cache.find_event_time("restored-id"), first);
    EXPECT_FALSE(cache.find_event_time("missing-id").has_value());
    EXPECT_THROW(static_cast<void>(cache.insert("restored-id", Timestamp{2000ms})), std::invalid_argument);

    EXPECT_EQ(cache.prune(boundary), 0U);
    EXPECT_TRUE(cache.contains("restored-id"));
    EXPECT_EQ(cache.prune(Timestamp{11001ms}), 1U);
    EXPECT_FALSE(cache.contains("restored-id"));
    EXPECT_EQ(cache.size(), 0U);
}

TEST(EventIdCacheTest, RejectsNewIdsBeforeExceedingConfiguredCapacity) {
    using namespace std::chrono_literals;
    arrakis::feature_engine::EventIdCache cache(1h, 2U);
    EXPECT_TRUE(cache.insert("first", arrakis::feature_engine::Timestamp{1ms}));
    EXPECT_TRUE(cache.insert("second", arrakis::feature_engine::Timestamp{2ms}));
    EXPECT_FALSE(cache.insert("first", arrakis::feature_engine::Timestamp{1ms}));
    EXPECT_THROW(cache.ensure_capacity(1U), arrakis::feature_engine::EventIdCacheCapacityExceeded);
    EXPECT_THROW(static_cast<void>(cache.insert("third", arrakis::feature_engine::Timestamp{3ms})),
                 arrakis::feature_engine::EventIdCacheCapacityExceeded);
    EXPECT_EQ(cache.size(), 2U);
    EXPECT_FALSE(cache.contains("third"));
}

TEST(FeatureEngineConfigTest, LoadsAndBoundsBothEventIdCaches) {
    const auto path = std::filesystem::temp_directory_path() / "arrakis-feature-engine-config-test.json";
    {
        std::ofstream output(path);
        ASSERT_TRUE(output.good());
        output << R"({
          "sector_symbols": ["XLK"],
          "context_symbols": ["SPY"],
          "maximum_seen_event_ids": 17,
          "processed_bar_retention_days": 12,
          "maximum_processed_bar_ids": 1234
        })";
    }

    const auto config = arrakis::feature_engine::load_config(path.string());
    EXPECT_EQ(config.features.maximum_seen_event_ids, 17U);
    EXPECT_EQ(config.features.processed_bar_retention_days, 12U);
    EXPECT_EQ(config.features.maximum_processed_bar_ids, 1234U);

    {
        std::ofstream output(path);
        ASSERT_TRUE(output.good());
        output << R"({
          "sector_symbols": ["XLK"],
          "context_symbols": ["SPY"],
          "maximum_seen_event_ids": 0
        })";
    }
    EXPECT_THROW(static_cast<void>(arrakis::feature_engine::load_config(path.string())), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(FeatureEngineSerialization, ErrorIdsIncludeTopicPartitionAndOffset) {
    const arrakis::streaming::KafkaRecord first{"market.bars.5m", "XLK", {}, 1, 42};
    const arrakis::streaming::KafkaRecord second{"market.bars.5m", "XLK", {}, 2, 42};
    const auto first_bytes = arrakis::feature_engine::serialize_error(
        first, "feature-engine", "malformed_bar", "bad payload", first.payload);
    const auto second_bytes = arrakis::feature_engine::serialize_error(
        second, "feature-engine", "malformed_bar", "bad payload", second.payload);
    ::market::features::v1::FeatureErrorEvent first_event;
    ::market::features::v1::FeatureErrorEvent second_event;
    ASSERT_TRUE(first_event.ParseFromArray(first_bytes.data(), static_cast<int>(first_bytes.size())));
    ASSERT_TRUE(second_event.ParseFromArray(second_bytes.data(), static_cast<int>(second_bytes.size())));
    EXPECT_NE(first_event.event_id(), second_event.event_id());
    EXPECT_EQ(first_event.event_id(), "feature-engine:error:market.bars.5m:1:42");
    EXPECT_EQ(first_event.source_topic(), first.topic);

    const auto source_bar = make_bar("XLK", 3);
    const auto encoded_bar = arrakis::streaming::serialize_bar(source_bar);
    const arrakis::streaming::KafkaRecord source_record{
        "market.bars.5m", source_bar.symbol, encoded_bar, 7, 91};
    const auto enriched_bytes = arrakis::feature_engine::serialize_error(
        source_record, "feature-engine", "conflicting_bar", "same symbol and timestamp", source_record.payload);
    ::market::features::v1::FeatureErrorEvent enriched_event;
    ASSERT_TRUE(enriched_event.ParseFromArray(enriched_bytes.data(), static_cast<int>(enriched_bytes.size())));
    EXPECT_EQ(enriched_event.source_bar_event_id(), source_bar.event_id);
    EXPECT_EQ(enriched_event.symbol(), source_bar.symbol);
    EXPECT_EQ(enriched_event.event_time_unix_ms(), source_bar.bar_end.time_since_epoch().count());
    const std::string original_payload(
        reinterpret_cast<const char*>(source_record.payload.data()), source_record.payload.size());
    EXPECT_EQ(enriched_event.original_payload(), original_payload);
}
