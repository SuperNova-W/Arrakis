#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/market/finnhub_message.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/bloom_exact_classification.hpp"
#include "arrakis/streaming/offset_frontier.hpp"
#include "arrakis/streaming/transaction_recovery.hpp"
#include "arrakis/streaming/watermark.hpp"
#include "arrakis/runtime/metrics.hpp"
#include "dead_letter_event.pb.h"
#include "late_trade_event.pb.h"
#include "trade_event.pb.h"

#include <gtest/gtest.h>

#include <limits>

namespace {

TEST(BloomExactClassificationTest, DistinguishesDurableLookupOutcomes) {
    using arrakis::streaming::BloomExactClassification;
    using arrakis::streaming::classify_bloom_exact_lookup;

    EXPECT_EQ(classify_bloom_exact_lookup(false, false),
              BloomExactClassification::hint_negative_new);
    EXPECT_EQ(classify_bloom_exact_lookup(true, true),
              BloomExactClassification::hint_positive_duplicate);
    EXPECT_EQ(classify_bloom_exact_lookup(true, false),
              BloomExactClassification::hint_positive_false_positive);
    EXPECT_EQ(classify_bloom_exact_lookup(false, true),
              BloomExactClassification::hint_negative_duplicate_miss);
}

TEST(KafkaTransactionRecoveryTest, ClassifiesRetriableAbortableAndFatalErrors) {
    using arrakis::streaming::KafkaTransactionRecoveryAction;
    using arrakis::streaming::classify_kafka_transaction_error;

    EXPECT_EQ(classify_kafka_transaction_error({true, false, false}),
              KafkaTransactionRecoveryAction::retry);
    EXPECT_EQ(classify_kafka_transaction_error({false, true, false}),
              KafkaTransactionRecoveryAction::abort_and_rewind);
    EXPECT_EQ(classify_kafka_transaction_error({false, false, true}),
              KafkaTransactionRecoveryAction::fail_closed);
    EXPECT_EQ(classify_kafka_transaction_error({true, true, false}),
              KafkaTransactionRecoveryAction::abort_and_rewind);
    EXPECT_EQ(classify_kafka_transaction_error({true, true, true}),
              KafkaTransactionRecoveryAction::fail_closed);
    EXPECT_EQ(classify_kafka_transaction_error({false, false, false}),
              KafkaTransactionRecoveryAction::fail_closed);
}

TEST(KafkaTransactionRecoveryTest, RewindsToCommittedOffsetThenReconcilesPostgresAhead) {
    const auto plan = arrakis::streaming::plan_kafka_abort_rewind(
        true, 41, 10, 44);
    EXPECT_EQ(plan.rewind_offset, 41);
    EXPECT_EQ(plan.reconciliation_offset, 44);
}

TEST(KafkaTransactionRecoveryTest, UsesInitialOffsetWhenGroupOffsetIsMissing) {
    const auto plan = arrakis::streaming::plan_kafka_abort_rewind(
        false, 0, 10, 12);
    EXPECT_EQ(plan.rewind_offset, 10);
    EXPECT_EQ(plan.reconciliation_offset, 12);
}

TEST(KafkaTransactionRecoveryTest, RejectsKafkaAheadOfPostgresDuringAbortRecovery) {
    EXPECT_THROW(static_cast<void>(arrakis::streaming::plan_kafka_abort_rewind(
                     true, 45, 10, 44)),
                 std::invalid_argument);
    EXPECT_THROW(static_cast<void>(arrakis::streaming::plan_kafka_abort_rewind(
                     true, -1, 0, 0)),
                 std::invalid_argument);
}

TEST(MetricsTest, RendersCumulativeProcessingDurationHistogram) {
    arrakis::runtime::Metrics metrics;
    metrics.observe_seconds("service_processing_seconds", 0.002);
    metrics.observe_seconds("service_processing_seconds", 0.1);
    metrics.observe_seconds("service_processing_seconds", 8.0);

    const auto rendered = metrics.render();
    EXPECT_NE(rendered.find("# TYPE service_processing_seconds histogram"), std::string::npos);
    EXPECT_NE(rendered.find("service_processing_seconds_bucket{le=\"0.0050\"} 1"), std::string::npos);
    EXPECT_NE(rendered.find("service_processing_seconds_bucket{le=\"0.1000\"} 2"), std::string::npos);
    EXPECT_NE(rendered.find("service_processing_seconds_bucket{le=\"+Inf\"} 3"), std::string::npos);
    EXPECT_NE(rendered.find("service_processing_seconds_count 3"), std::string::npos);
}

TEST(FinnhubNormalizationTest, ParsesAndNormalizesTradePayload) {
    constexpr auto payload = R"json({
        "type":"trade",
        "data":[
            {"s":"SPY","p":520.75,"t":1721577104208,"v":3,"c":["@","I"]}
        ]
    })json";

    const auto frame = arrakis::market::parse_finnhub_frame(payload);
    ASSERT_EQ(frame.trades.size(), 1U);

    const auto normalized = arrakis::market::normalize_trade(frame.trades.front(), "finnhub");
    EXPECT_EQ(normalized.symbol, "SPY");
    EXPECT_DOUBLE_EQ(normalized.price, 520.75);
    EXPECT_DOUBLE_EQ(normalized.volume, 3.0);
    EXPECT_EQ(normalized.source_timestamp_unix_ms, 1721577104208ULL);
    EXPECT_EQ(normalized.event_id, "finnhub:sha256:5930a0a0ae5747c4e2abf2d06c0b864433e5dded7424190d9f71db8624eddbcf");
    EXPECT_EQ(normalized.conditions.size(), 2U);
}

TEST(BarAggregatorTest, BuildsOneMinuteBarFromTrades) {
    arrakis::bar_aggregator::BarAggregator aggregator(
        60,
        5,
        10,
        std::chrono::seconds(1)
    );

    const arrakis::market::NormalizedTrade trade1 = {
        "finnhub:SPY:1721577104208:520.75:3:0",
        "finnhub",
        "SPY",
        520.75,
        3.0,
        1721577104208ULL,
        std::vector<std::string>{"@"},
        std::string{},
        1721577104220ULL
    };
    const arrakis::market::NormalizedTrade trade2 = {
        "finnhub:SPY:1721577104209:521.10:2:0",
        "finnhub",
        "SPY",
        521.10,
        2.0,
        1721577104209ULL,
        std::vector<std::string>{"I"},
        std::string{},
        1721577104215ULL
    };

    auto bars = aggregator.onTrade(trade1);
    EXPECT_TRUE(bars.empty());

    bars = aggregator.onTrade(trade2);
    EXPECT_TRUE(bars.empty());
    bars = aggregator.advanceWatermark(1721577164208ULL);
    ASSERT_EQ(bars.size(), 1U);
    EXPECT_EQ(bars.front().symbol, "SPY");
    EXPECT_EQ(bars.front().interval, "1m");
    EXPECT_DOUBLE_EQ(bars.front().open, 520.75);
    EXPECT_DOUBLE_EQ(bars.front().high, 521.10);
    EXPECT_DOUBLE_EQ(bars.front().low, 520.75);
    EXPECT_DOUBLE_EQ(bars.front().close, 521.10);
    EXPECT_DOUBLE_EQ(bars.front().volume, 5.0);
    EXPECT_EQ(bars.front().trade_count, 2U);
    ASSERT_EQ(bars.front().trade_event_ids.size(), 2U);
    EXPECT_EQ(bars.front().trade_event_ids[0].event_id, trade1.event_id);
    EXPECT_EQ(bars.front().trade_event_ids[0].event_time_ms, trade1.source_timestamp_unix_ms);
    EXPECT_EQ(bars.front().trade_event_ids[1].event_id, trade2.event_id);
    EXPECT_EQ(bars.front().trade_event_ids[1].event_time_ms, trade2.source_timestamp_unix_ms);
    EXPECT_EQ(bars.front().source_min_received_timestamp_unix_ms, 1721577104215ULL);
    EXPECT_EQ(bars.front().source_max_received_timestamp_unix_ms, 1721577104220ULL);
}

TEST(BarAggregatorTest, RejectsUnsupportedPrimaryBarInterval) {
    EXPECT_THROW((arrakis::bar_aggregator::BarAggregator(30, 5, 10, std::chrono::seconds(1))),
                 std::invalid_argument);
}

TEST(BarAggregatorTest, FinalizesBarAtWatermark) {
    arrakis::bar_aggregator::BarAggregator aggregator(
        60,
        5,
        10,
        std::chrono::seconds(1)
    );

    const arrakis::market::NormalizedTrade trade = {
        "finnhub:SPY:1721577104208:520.75:3:0",
        "finnhub",
        "SPY",
        520.75,
        3.0,
        1721577104208ULL,
        std::vector<std::string>{"@"},
        std::string{}
    };

    EXPECT_TRUE(aggregator.onTrade(trade).empty());

    const auto finalized = aggregator.advanceWatermark(1721577164208ULL);
    ASSERT_EQ(finalized.size(), 1U);
    EXPECT_TRUE(finalized.front().finalized);
    EXPECT_EQ(finalized.front().symbol, "SPY");
}

TEST(BarAggregatorTest, DerivesFiveMinuteBarFromCompletedMinutes) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 10, std::chrono::seconds(1));
    for (std::uint64_t minute = 0; minute < 5; ++minute) {
        const auto timestamp = 1ULL + minute * 60000ULL;
        const arrakis::market::NormalizedTrade trade{
            "finnhub:SPY:" + std::to_string(timestamp), "finnhub", "SPY",
            100.0 + static_cast<double>(minute), 2.0 + static_cast<double>(minute), timestamp,
            {}, {}, timestamp + 1000ULL
        };
        EXPECT_TRUE(aggregator.onTrade(trade).empty());
    }

    const auto one_minute = aggregator.advanceWatermark(360000ULL);
    ASSERT_EQ(one_minute.size(), 5U);
    const auto five_minute = aggregator.drainCompletedFiveMinuteBars();
    ASSERT_EQ(five_minute.size(), 1U);
    EXPECT_EQ(five_minute.front().interval, "5m");
    EXPECT_EQ(five_minute.front().bar_start.time_since_epoch().count(), 0);
    EXPECT_DOUBLE_EQ(five_minute.front().open, 100.0);
    EXPECT_DOUBLE_EQ(five_minute.front().high, 104.0);
    EXPECT_DOUBLE_EQ(five_minute.front().low, 100.0);
    EXPECT_DOUBLE_EQ(five_minute.front().close, 104.0);
    EXPECT_DOUBLE_EQ(five_minute.front().volume, 20.0);
    EXPECT_EQ(five_minute.front().trade_count, 5U);
    EXPECT_EQ(five_minute.front().source_min_received_timestamp_unix_ms, 1001ULL);
    EXPECT_EQ(five_minute.front().source_max_received_timestamp_unix_ms, 241001ULL);

    const auto round_tripped = arrakis::streaming::deserialize_bar(
        arrakis::streaming::serialize_bar(five_minute.front()));
    EXPECT_EQ(round_tripped.source_min_received_timestamp_unix_ms, 1001ULL);
    EXPECT_EQ(round_tripped.source_max_received_timestamp_unix_ms, 241001ULL);

    auto invalid_provenance = five_minute.front();
    invalid_provenance.source_min_received_timestamp_unix_ms = 1001ULL;
    invalid_provenance.source_max_received_timestamp_unix_ms = 0ULL;
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_bar(
                     arrakis::streaming::serialize_bar(invalid_provenance))),
                 std::runtime_error);
}

TEST(BarAggregatorTest, RejectsFinalizedTradeAsLateEvent) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 10, std::chrono::seconds(1));
    const arrakis::market::NormalizedTrade trade{
        "finnhub:SPY:60000:100:1:0", "finnhub", "SPY", 100.0, 1.0, 60000ULL,
        {}, {}, 0ULL
    };
    const auto late_trade = arrakis::market::NormalizedTrade{
        "finnhub:SPY:60001:101:1:0", "finnhub", "SPY", 101.0, 1.0, 60000ULL,
        {}, {}, 0ULL
    };
    EXPECT_TRUE(aggregator.onTrade(late_trade).empty());
    ASSERT_EQ(aggregator.advanceWatermark(120000ULL).size(), 1U);
    EXPECT_TRUE(aggregator.onTrade(trade).empty());
    const auto late = aggregator.drainLateTrades();
    ASSERT_EQ(late.size(), 1U);
    EXPECT_EQ(late.front().reason, "bar already finalized");
    EXPECT_EQ(aggregator.late_count(), 1U);
}

TEST(BarAggregatorTest, SnapshotRestoresFinalizedFrontierAndLateOccurrenceIdentity) {
    using arrakis::bar_aggregator::BarAggregator;
    BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const arrakis::market::NormalizedTrade seed{
        "seed-occurrence", "finnhub", "XLK", 100.0, 1.0, 61000ULL, {}, {}, 2000ULL
    };
    ASSERT_TRUE(aggregator.onTrade(seed).empty());
    ASSERT_EQ(aggregator.advanceWatermarkForSymbol("XLK", 310000ULL).size(), 1U);
    const auto snapshot = aggregator.snapshot();
    ASSERT_EQ(snapshot.symbols.size(), 1U);
    EXPECT_EQ(snapshot.symbols.front().maximum_event_time_ms, 61000ULL);
    EXPECT_EQ(snapshot.symbols.front().watermark_ms, 310000ULL);

    BarAggregator recovered(60, 5, 15, std::chrono::seconds(1));
    recovered.restoreSnapshot(snapshot);
    const arrakis::market::NormalizedTrade late{
        "late-occurrence", "finnhub", "XLK", 101.0, 2.0, 61000ULL, {}, {}, 3000ULL
    };
    EXPECT_TRUE(recovered.onTrade(late).empty());
    ASSERT_EQ(recovered.drainLateTrades().size(), 1U);
    EXPECT_EQ(recovered.maximumEventTimeForSymbol("XLK"), 61000ULL);
    EXPECT_TRUE(recovered.onTrade(late).empty());
    EXPECT_EQ(recovered.duplicate_count(), 1U);
    EXPECT_TRUE(recovered.drainLateTrades().empty());
}

TEST(BarAggregatorTest, SnapshotRejectsDifferentWindowConfiguration) {
    arrakis::bar_aggregator::BarAggregator original(60, 5, 15, std::chrono::seconds(1));
    const auto snapshot = original.snapshot();
    arrakis::bar_aggregator::BarAggregator incompatible(60, 10, 15, std::chrono::seconds(1));
    EXPECT_THROW(incompatible.restoreSnapshot(snapshot), std::invalid_argument);
}

TEST(BarAggregatorTest, SnapshotRejectsActiveBarWithoutEveryCanonicalOccurrence) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const auto trade = arrakis::market::NormalizedTrade{"occ-1", "finnhub", "XLK", 100.0, 1.0, 61000ULL, {}, {}, 1ULL};
    ASSERT_TRUE(aggregator.onTrade(trade).empty());
    auto snapshot = aggregator.snapshot();
    ASSERT_EQ(snapshot.active_minute_bars.size(), 1U);
    snapshot.active_minute_bars.front().trade_event_ids.clear();
    arrakis::bar_aggregator::BarAggregator recovered(60, 5, 15, std::chrono::seconds(1));
    EXPECT_THROW(recovered.restoreSnapshot(snapshot), std::invalid_argument);
}

TEST(BarAggregatorTest, RejectsVolumeOverflowBeforeRetainingSecondOccurrence) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const auto first = arrakis::market::NormalizedTrade{"overflow-1", "finnhub", "XLK", 100.0,
        std::numeric_limits<double>::max(), 61000ULL, {}, {}, 1ULL};
    const auto second = arrakis::market::NormalizedTrade{"overflow-2", "finnhub", "XLK", 100.0,
        std::numeric_limits<double>::max(), 61001ULL, {}, {}, 2ULL};
    ASSERT_TRUE(aggregator.onTrade(first).empty());
    EXPECT_THROW(static_cast<void>(aggregator.onTrade(second)), std::overflow_error);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 1U);
}

TEST(BarAggregatorTest, RejectsSignedTimestampWindowOverflow) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const auto trade = arrakis::market::NormalizedTrade{"timestamp-overflow", "finnhub", "XLK", 100.0,
        1.0, static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()), {}, {}, 1ULL};
    EXPECT_THROW(static_cast<void>(aggregator.onTrade(trade)), std::overflow_error);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 0U);
}

TEST(BarAggregatorTest, RestoredWatermarkNeverRegressesOnOlderInput) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    ASSERT_TRUE(aggregator.onTrade({"newer", "finnhub", "XLK", 101.0, 1.0, 310000ULL, {}, {}, 1ULL}).empty());
    static_cast<void>(aggregator.advanceWatermarkForSymbol("XLK", 310000ULL));
    const auto before = aggregator.watermarkForSymbol("XLK");
    EXPECT_TRUE(aggregator.advanceWatermarkForSymbol("XLK", 61000ULL).empty());
    EXPECT_EQ(aggregator.watermarkForSymbol("XLK"), before);
    const arrakis::market::NormalizedTrade late{"late", "finnhub", "XLK", 99.0, 1.0, 61000ULL, {}, {}, 2ULL};
    EXPECT_TRUE(aggregator.onTrade(late).empty());
    ASSERT_EQ(aggregator.drainLateTrades().size(), 1U);
}

TEST(BarAggregatorTest, RebuildsPartialFiveMinuteBarFromPersistedOneMinuteBars) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const auto minute = [](std::uint64_t start, double open, double close, double high, double low) {
        const auto t = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{start}};
        arrakis::bar_aggregator::MarketBar bar{"XLK:1m:" + std::to_string(start), "XLK", "1m", t,
            t + std::chrono::minutes(1), open, high, low, close, 2.0, 2, t + std::chrono::seconds(1),
            t + std::chrono::seconds(50), true};
        bar.trade_event_ids = {{"occ:" + std::to_string(start) + ":0", start + 1000U, "digest-a"},
                               {"occ:" + std::to_string(start) + ":1", start + 2000U, "digest-b"}};
        return bar;
    };
    aggregator.restoreCompletedMinuteBar(minute(0, 100.0, 101.0, 102.0, 99.0));
    aggregator.restoreCompletedMinuteBar(minute(60000, 101.0, 103.0, 104.0, 100.0));
    arrakis::bar_aggregator::BarAggregator recovered_aggregator(60, 5, 15, std::chrono::seconds(1));
    recovered_aggregator.restoreSnapshot(aggregator.snapshot());
    EXPECT_TRUE(recovered_aggregator.advanceWatermarkForSymbol("XLK", 300000ULL).empty());
    const auto recovered = recovered_aggregator.drainCompletedFiveMinuteBars();
    ASSERT_EQ(recovered.size(), 1U);
    EXPECT_DOUBLE_EQ(recovered.front().open, 100.0);
    EXPECT_DOUBLE_EQ(recovered.front().close, 103.0);
    EXPECT_DOUBLE_EQ(recovered.front().high, 104.0);
    EXPECT_DOUBLE_EQ(recovered.front().low, 99.0);
    EXPECT_DOUBLE_EQ(recovered.front().volume, 4.0);
    EXPECT_EQ(recovered.front().trade_count, 4U);
    EXPECT_EQ(recovered.front().trade_event_ids.size(), 4U);
}

TEST(BarAggregatorTest, OrdersTradesByEventTimeWithinMinute) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const arrakis::market::NormalizedTrade later{
        "later", "finnhub", "SPY", 102.0, 2.0, 110000ULL, {}, {}, 0ULL
    };
    const arrakis::market::NormalizedTrade earlier{
        "earlier", "finnhub", "SPY", 99.0, 3.0, 65000ULL, {}, {}, 0ULL
    };

    EXPECT_TRUE(aggregator.onTrade(later).empty());
    EXPECT_TRUE(aggregator.onTrade(earlier).empty());
    const auto bars = aggregator.advanceWatermarkForSymbol("SPY", 120000ULL);

    ASSERT_EQ(bars.size(), 1U);
    EXPECT_DOUBLE_EQ(bars.front().open, 99.0);
    EXPECT_DOUBLE_EQ(bars.front().close, 102.0);
    EXPECT_DOUBLE_EQ(bars.front().volume, 5.0);
    EXPECT_EQ(bars.front().trade_count, 2U);
}

TEST(BarAggregatorTest, DeduplicatesWithinConfiguredEventTimeWindow) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const arrakis::market::NormalizedTrade trade{
        "duplicate-id", "finnhub", "SPY", 100.0, 3.0, 65000ULL, {}, {}, 0ULL
    };

    EXPECT_TRUE(aggregator.onTrade(trade).empty());
    EXPECT_TRUE(aggregator.onTrade(trade).empty());
    const auto bars = aggregator.advanceWatermarkForSymbol("SPY", 120000ULL);

    ASSERT_EQ(bars.size(), 1U);
    EXPECT_DOUBLE_EQ(bars.front().volume, 3.0);
    EXPECT_EQ(bars.front().trade_count, 1U);
    EXPECT_EQ(aggregator.duplicate_count(), 1U);
}

TEST(BarAggregatorTest, OtherSymbolsDoNotExpireDeduplicationHistory) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const arrakis::market::NormalizedTrade xlk_trade{
        "same-event", "finnhub", "XLK", 100.0, 3.0, 65000ULL, {}, {}, 0ULL
    };
    const arrakis::market::NormalizedTrade spy_trade{
        "spy-advance", "finnhub", "SPY", 500.0, 2.0, 1200000ULL, {}, {}, 0ULL
    };

    EXPECT_TRUE(aggregator.onTrade(xlk_trade).empty());
    EXPECT_TRUE(aggregator.onTrade(spy_trade).empty());
    static_cast<void>(aggregator.advanceWatermarkForSymbol("SPY", 1200000ULL));
    EXPECT_EQ(aggregator.deduplication_cache_size(), 2U);

    EXPECT_TRUE(aggregator.onTrade(xlk_trade).empty());
    EXPECT_EQ(aggregator.duplicate_count(), 1U);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 2U);
    const auto xlk_bars = aggregator.advanceWatermarkForSymbol("XLK", 120000ULL);
    ASSERT_EQ(xlk_bars.size(), 1U);
    EXPECT_DOUBLE_EQ(xlk_bars.front().volume, 3.0);
    EXPECT_EQ(xlk_bars.front().trade_count, 1U);
}

TEST(BarAggregatorTest, RetainsLateOccurrenceIdsForIdempotentSideOutputReplay) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const arrakis::market::NormalizedTrade initial{
        "initial", "finnhub", "XLK", 100.0, 3.0, 65000ULL, {}, {}, 0ULL
    };
    const arrakis::market::NormalizedTrade late{
        "late-unique", "finnhub", "XLK", 101.0, 4.0, 65000ULL, {}, {}, 0ULL
    };

    EXPECT_TRUE(aggregator.onTrade(initial).empty());
    ASSERT_EQ(aggregator.deduplication_cache_size(), 1U);
    ASSERT_EQ(aggregator.advanceWatermarkForSymbol("XLK", 120000ULL).size(), 1U);

    EXPECT_TRUE(aggregator.onTrade(late).empty());
    EXPECT_EQ(aggregator.late_count(), 1U);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 2U);
    EXPECT_EQ(aggregator.drainLateTrades().size(), 1U);
    EXPECT_TRUE(aggregator.onTrade(late).empty());
    EXPECT_EQ(aggregator.drainLateTrades().size(), 0U);
}

TEST(BarAggregatorTest, UsesCaptureOccurrenceForDedupWithoutCollapsingContentIdenticalTrades) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::milliseconds(1), 100);
    const auto payload = R"json({"type":"trade","data":[{"s":"XLK","p":100,"t":1000,"v":1}]})json";
    const auto first = arrakis::market::normalize_finnhub_frame(payload, "finnhub", "session", 0, 0, 2000).front();
    const auto repeated_content = arrakis::market::normalize_finnhub_frame(payload, "finnhub", "session", 1, 1, 2001).front();
    ASSERT_EQ(first.legacy_content_event_id, repeated_content.legacy_content_event_id);
    EXPECT_NE(first.source_occurrence_id, repeated_content.source_occurrence_id);
    EXPECT_EQ(first.event_id, first.source_occurrence_id);
    EXPECT_TRUE(aggregator.onTrade(first).empty());
    EXPECT_TRUE(aggregator.onTrade(repeated_content).empty());
    EXPECT_EQ(aggregator.duplicate_count(), 0U);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 2U);
    EXPECT_TRUE(aggregator.onTrade(first).empty());
    EXPECT_EQ(aggregator.duplicate_count(), 1U);
}

TEST(BarAggregatorTest, ExternalExactLedgerModeDoesNotRetainGrowingRamIdentityMap) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::milliseconds(1), 0, false);
    const arrakis::market::NormalizedTrade trade{
        "durable-ledger-id", "finnhub", "XLK", 100.0, 1.0, 65000ULL, {}, {}, 0ULL
    };
    EXPECT_TRUE(aggregator.onTrade(trade).empty());
    EXPECT_TRUE(aggregator.onTrade(trade).empty());
    EXPECT_EQ(aggregator.deduplication_cache_size(), 0U);
    const auto bars = aggregator.advanceWatermarkForSymbol("XLK", 120000ULL);
    ASSERT_EQ(bars.size(), 1U);
    EXPECT_EQ(bars.front().trade_count, 2U);
}

TEST(BarAggregatorTest, RejectsReusedOccurrenceIdWithDifferentSemanticPayload) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::milliseconds(1), 100);
    const arrakis::market::NormalizedTrade original{
        "capture-session:0:0:0", "finnhub", "XLK", 100.0, 1.0, 1000ULL, {}, {}, 2000ULL
    };
    auto conflicting = original;
    conflicting.price = 101.0;
    ASSERT_TRUE(aggregator.onTrade(original).empty());
    EXPECT_THROW(static_cast<void>(aggregator.onTrade(conflicting)),
                 arrakis::bar_aggregator::DeduplicationIdentityConflict);
    EXPECT_EQ(aggregator.duplicate_count(), 0U);
}

TEST(BarAggregatorTest, RejectsOccurrenceIdentityReusedAcrossSymbols) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::milliseconds(1), 100);
    const arrakis::market::NormalizedTrade xlk{"global-occurrence", "finnhub", "XLK", 100.0, 1.0, 61000ULL, {}, {}, 1ULL};
    const arrakis::market::NormalizedTrade spy{"global-occurrence", "finnhub", "SPY", 100.0, 1.0, 61000ULL, {}, {}, 1ULL};
    ASSERT_TRUE(aggregator.onTrade(xlk).empty());
    EXPECT_THROW(static_cast<void>(aggregator.onTrade(spy)),
                 arrakis::bar_aggregator::DeduplicationIdentityConflict);
}

TEST(BarAggregatorTest, RejectsConflictingPayloadDigestDuringDedupRestore) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::milliseconds(1), 100);
    EXPECT_THROW(aggregator.restoreDeduplicationEntries({
        {"XLK", "capture-session:0:0:0", 1000ULL, std::string(64, 'a')},
        {"XLK", "capture-session:0:0:0", 1000ULL, std::string(64, 'b')}}),
        arrakis::bar_aggregator::DeduplicationIdentityConflict);
}

TEST(BarAggregatorTest, StopsBeforeAcceptingTradeWhenDeduplicationCapacityIsFull) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1), 1U);
    const arrakis::market::NormalizedTrade first{
        "first", "finnhub", "XLK", 100.0, 3.0, 65000ULL, {}, {}, 0ULL
    };
    const arrakis::market::NormalizedTrade second{
        "second", "finnhub", "XLK", 101.0, 4.0, 66000ULL, {}, {}, 0ULL
    };

    EXPECT_TRUE(aggregator.onTrade(first).empty());
    EXPECT_TRUE(aggregator.onTrade(first).empty());
    EXPECT_EQ(aggregator.duplicate_count(), 1U);
    EXPECT_THROW(static_cast<void>(aggregator.onTrade(second)),
                 arrakis::bar_aggregator::DeduplicationCapacityExceeded);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 1U);

    const auto bars = aggregator.advanceWatermarkForSymbol("XLK", 120000ULL);
    ASSERT_EQ(bars.size(), 1U);
    EXPECT_DOUBLE_EQ(bars.front().volume, 3.0);
    EXPECT_EQ(bars.front().trade_count, 1U);
}

TEST(BarAggregatorTest, RestoresPersistedTradeIdsBeforeReplay) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    aggregator.restoreDeduplicationEntries({{"XLK", "persisted-id", 65000ULL}});
    const arrakis::market::NormalizedTrade replayed{
        "persisted-id", "finnhub", "XLK", 100.0, 3.0, 65000ULL, {}, {}, 0ULL
    };

    EXPECT_TRUE(aggregator.onTrade(replayed).empty());
    EXPECT_EQ(aggregator.duplicate_count(), 1U);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 1U);
    EXPECT_TRUE(aggregator.advanceWatermarkForSymbol("XLK", 120000ULL).empty());
}

TEST(BarAggregatorTest, RejectsRecoveredTradeIdsBeyondConfiguredCapacity) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1), 1U);
    EXPECT_THROW(aggregator.restoreDeduplicationEntries({
                     {"XLK", "persisted-one", 65000ULL},
                     {"SPY", "persisted-two", 66000ULL}}),
                 arrakis::bar_aggregator::DeduplicationCapacityExceeded);
    EXPECT_EQ(aggregator.deduplication_cache_size(), 0U);
}

TEST(BarAggregatorTest, FiveMinuteBarsRespectEachSymbolsWatermark) {
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    for (std::uint64_t minute = 0; minute < 5; ++minute) {
        const auto timestamp = 1000ULL + minute * 60000ULL;
        const arrakis::market::NormalizedTrade trade{
            "xlk-" + std::to_string(minute), "finnhub", "XLK", 100.0 + static_cast<double>(minute),
            1.0, timestamp, {}, {}, 0ULL
        };
        EXPECT_TRUE(aggregator.onTrade(trade).empty());
    }
    const auto xlk_minutes = aggregator.advanceWatermarkForSymbol("XLK", 360000ULL);
    ASSERT_EQ(xlk_minutes.size(), 5U);
    const auto xlk_five_minute = aggregator.drainCompletedFiveMinuteBars();
    ASSERT_EQ(xlk_five_minute.size(), 1U);
    EXPECT_EQ(xlk_five_minute.front().symbol, "XLK");

    const arrakis::market::NormalizedTrade spy_trade{
        "spy-0", "finnhub", "SPY", 500.0, 2.0, 1000ULL, {}, {}, 0ULL
    };
    EXPECT_TRUE(aggregator.onTrade(spy_trade).empty());
    static_cast<void>(aggregator.advanceWatermarkForSymbol("SPY", 360000ULL));
    const auto five_minute = aggregator.drainCompletedFiveMinuteBars();
    ASSERT_EQ(five_minute.size(), 1U);
    EXPECT_EQ(five_minute.front().symbol, "SPY");
    EXPECT_EQ(five_minute.front().trade_count, 1U);
}

TEST(BarAggregatorTest, FiveMinuteFoldIsStableAcrossChronologicalRecoveryAndUnequalVolumes) {
    const std::vector<double> volumes{1.0e16, 1.0, 1.0, 1.0};
    const std::vector<std::uint64_t> times{1000ULL, 61000ULL, 181000ULL, 241000ULL};
    arrakis::bar_aggregator::BarAggregator uninterrupted(60, 0, 15, std::chrono::seconds(1));
    std::vector<arrakis::bar_aggregator::MarketBar> first_three_minutes;
    for (std::size_t index = 0; index < volumes.size(); ++index) {
        const auto timestamp = times[index];
        const auto trade = arrakis::market::NormalizedTrade{
            "stable-" + std::to_string(index), "finnhub", "XLK", 100.0 + static_cast<double>(index),
            volumes[index], timestamp, {}, {}, timestamp + 100};
        EXPECT_TRUE(uninterrupted.onTrade(trade, static_cast<std::int64_t>(index)).empty());
        if (index == 1U) first_three_minutes = uninterrupted.advanceWatermarkForSymbol("XLK", 180000ULL);
    }
    const auto direct_remaining = uninterrupted.advanceWatermarkForSymbol("XLK", 360000ULL);
    EXPECT_EQ(direct_remaining.size(), 2U);
    const auto direct_five = uninterrupted.drainCompletedFiveMinuteBars();
    ASSERT_EQ(direct_five.size(), 1U);

    arrakis::bar_aggregator::BarAggregator recovered(60, 0, 15, std::chrono::seconds(1));
    for (const auto& bar : first_three_minutes) recovered.restoreCompletedMinuteBar(bar);
    for (std::size_t index = 2; index < volumes.size(); ++index) {
        const auto timestamp = times[index];
        const auto trade = arrakis::market::NormalizedTrade{
            "stable-" + std::to_string(index), "finnhub", "XLK", 100.0 + static_cast<double>(index),
            volumes[index], timestamp, {}, {}, timestamp + 100};
        EXPECT_TRUE(recovered.onTrade(trade, static_cast<std::int64_t>(index)).empty());
    }
    static_cast<void>(recovered.advanceWatermarkForSymbol("XLK", 360000ULL));
    const auto recovered_five = recovered.drainCompletedFiveMinuteBars();
    ASSERT_EQ(recovered_five.size(), 1U);
    EXPECT_DOUBLE_EQ(recovered_five.front().volume, direct_five.front().volume);
    EXPECT_EQ(recovered_five.front().trade_event_ids, direct_five.front().trade_event_ids);
    EXPECT_EQ(recovered_five.front().source_min_received_timestamp_unix_ms,
              direct_five.front().source_min_received_timestamp_unix_ms);
    EXPECT_EQ(recovered_five.front().source_max_received_timestamp_unix_ms,
              direct_five.front().source_max_received_timestamp_unix_ms);
}

TEST(ProtobufSerializationTest, TradeRoundTripPreservesIdentityAndFields) {
    const arrakis::market::NormalizedTrade input{
        "finnhub:SPY:1721577104208:520.75:3:0", "finnhub", "SPY", 520.75, 3.0,
        1721577104208ULL, {"@", "I"}, "corr-1", 1721577104209ULL
    };
    const auto bytes = arrakis::streaming::serialize_trade(input);
    const auto output = arrakis::streaming::deserialize_trade(bytes);
    EXPECT_EQ(output.event_id, input.event_id);
    EXPECT_EQ(output.symbol, input.symbol);
    EXPECT_DOUBLE_EQ(output.price, input.price);
    EXPECT_DOUBLE_EQ(output.volume, input.volume);
    EXPECT_EQ(output.conditions, input.conditions);
    EXPECT_EQ(output.received_timestamp_unix_ms, input.received_timestamp_unix_ms);
    EXPECT_TRUE(output.source_occurrence_id.empty());
}

TEST(ProtobufSerializationTest, PreservesStableCaptureOccurrenceSeparatelyFromLegacyEventId) {
    auto input = arrakis::market::normalize_finnhub_frame(
        R"json({"type":"trade","data":[{"s":"XLK","p":100,"t":1721577104208,"v":1}]})json",
        "finnhub", "session-x", 12, 13, 1'721'577'104'209ULL).front();
    const auto encoded = arrakis::streaming::serialize_trade(input);
    market::events::v1::TradeEvent wire;
    ASSERT_TRUE(wire.ParseFromArray(encoded.data(), static_cast<int>(encoded.size())));
    EXPECT_EQ(wire.metadata().event_id(), wire.source_occurrence_id());
    EXPECT_EQ(wire.source_occurrence_id(), "session-x:12:13:0");
    EXPECT_NE(wire.legacy_content_event_id(), wire.source_occurrence_id());
    const auto output = arrakis::streaming::deserialize_trade(encoded);
    EXPECT_EQ(output.event_id, input.event_id);
    EXPECT_EQ(output.source_occurrence_id, input.source_occurrence_id);
    EXPECT_EQ(output.legacy_content_event_id, input.legacy_content_event_id);
    input.load_source = "real_captured_replay";
    input.replay_factor = 7.5;
    input.capture_receive_timestamp_unix_ms = 1'721'577'104'209ULL;
    input.replay_started_at_unix_ms = 1'800'000'000'000ULL;
    input.replay_offset_ns = 250'000;
    input.source_receive_monotonic_ns = 981'000'000ULL;
    input.source_clock_domain = arrakis::market::finnhub_receive_clock_domain("capture-session-x");
    const auto replay_wire = arrakis::streaming::serialize_trade(input);
    const auto replay_output = arrakis::streaming::deserialize_trade(replay_wire);
    EXPECT_EQ(replay_output.load_source, "real_captured_replay");
    EXPECT_DOUBLE_EQ(replay_output.replay_factor, 7.5);
    EXPECT_EQ(replay_output.capture_receive_timestamp_unix_ms, input.capture_receive_timestamp_unix_ms);
    EXPECT_EQ(replay_output.replay_started_at_unix_ms, input.replay_started_at_unix_ms);
    EXPECT_EQ(replay_output.replay_offset_ns, input.replay_offset_ns);
    EXPECT_EQ(replay_output.source_receive_monotonic_ns, input.source_receive_monotonic_ns);
    EXPECT_EQ(replay_output.source_clock_domain, input.source_clock_domain);
}

TEST(ProtobufSerializationTest, RejectsInvalidWireTimestampsAndNonFiniteMarketValues) {
    market::events::v1::TradeEvent invalid;
    invalid.mutable_metadata()->set_event_id("invalid");
    invalid.set_symbol("XLK");
    invalid.set_source_timestamp_unix_ms(-1);
    invalid.set_price(100.0);
    invalid.set_volume(1.0);
    std::string wire;
    ASSERT_TRUE(invalid.SerializeToString(&wire));
    const auto byte_span = std::as_bytes(std::span(wire.data(), wire.size()));
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_trade(byte_span)), std::runtime_error);

    invalid.set_source_timestamp_unix_ms(1);
    invalid.set_price(std::numeric_limits<double>::quiet_NaN());
    ASSERT_TRUE(invalid.SerializeToString(&wire));
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_trade(
        std::as_bytes(std::span(wire.data(), wire.size())))), std::runtime_error);

    invalid.set_price(100.0);
    invalid.set_volume(-1.0);
    ASSERT_TRUE(invalid.SerializeToString(&wire));
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_trade(
        std::as_bytes(std::span(wire.data(), wire.size())))), std::runtime_error);
}

TEST(ProtobufSerializationTest, RejectsUnknownSemanticTradeSchemaVersion) {
    market::events::v1::TradeEvent event;
    event.mutable_metadata()->set_event_id("versioned");
    event.mutable_metadata()->set_schema_version("trade-event-v99");
    event.set_symbol("XLK");
    event.set_source_timestamp_unix_ms(1);
    event.set_price(1.0);
    event.set_volume(0.0);
    std::string wire;
    ASSERT_TRUE(event.SerializeToString(&wire));
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_trade(
        std::as_bytes(std::span(wire.data(), wire.size())))), std::runtime_error);
}

TEST(ProtobufSerializationTest, RejectsOversizedOccurrenceIdentityBeforeDatabasePersistence) {
    market::events::v1::TradeEvent event;
    event.mutable_metadata()->set_event_id(std::string(257, 'x'));
    event.set_symbol("XLK");
    event.set_source("finnhub");
    event.set_source_timestamp_unix_ms(1);
    event.set_price(1.0);
    event.set_volume(0.0);
    std::string wire;
    ASSERT_TRUE(event.SerializeToString(&wire));
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_trade(
        std::as_bytes(std::span(wire.data(), wire.size())))), std::runtime_error);

    event.mutable_metadata()->set_event_id("valid-id");
    event.set_source(std::string(129, 's'));
    ASSERT_TRUE(event.SerializeToString(&wire));
    EXPECT_THROW(static_cast<void>(arrakis::streaming::deserialize_trade(
        std::as_bytes(std::span(wire.data(), wire.size())))), std::runtime_error);
}

TEST(ProtobufSerializationTest, PreservesDocumentedZeroVolumeTrade) {
    const arrakis::market::NormalizedTrade input{
        "zero-volume", "fixture", "XLK", 100.0, 0.0, 1ULL, {}, {}, 0ULL
    };
    const auto encoded = arrakis::streaming::serialize_trade(input);
    EXPECT_DOUBLE_EQ(arrakis::streaming::deserialize_trade(encoded).volume, 0.0);
}

TEST(ProtobufSerializationTest, DeadLetterPreservesBinaryPayloadAndSourcePosition) {
    const std::vector<std::byte> payload{
        std::byte{0x00}, std::byte{0xff}, std::byte{0x41}
    };
    const auto encoded = arrakis::streaming::serialize_dead_letter(
        "bar-aggregator", payload, "invalid_trade_event", "parse failed", 123456,
        "market.raw.trades", 3, 987, "XLK");
    market::events::v1::DeadLetterEvent event;
    ASSERT_TRUE(event.ParseFromArray(encoded.data(), static_cast<int>(encoded.size())));

    EXPECT_EQ(event.metadata().schema_version(), "dead-letter-v2");
    EXPECT_EQ(event.metadata().event_id(), "bar-aggregator:dead-letter:market.raw.trades:3:987");
    EXPECT_EQ(event.original_payload_bytes().size(), payload.size());
    EXPECT_EQ(static_cast<unsigned char>(event.original_payload_bytes()[1]), 0xffU);
    EXPECT_EQ(event.original_payload(), "hex:00ff41");
    EXPECT_EQ(event.source_topic(), "market.raw.trades");
    EXPECT_EQ(event.source_partition(), 3);
    EXPECT_EQ(event.source_offset(), 987);
    EXPECT_EQ(event.source_key(), "XLK");
}

TEST(ProtobufSerializationTest, LateTradeCarriesRawRecordAndDeterministicSourceIdentity) {
    const arrakis::market::NormalizedTrade trade{
        "legacy-content-hash", "finnhub", "XLK", 100.25, 3.0, 1'800'000'000'010ULL,
        {}, "correlation", 1'800'000'000'020ULL
    };
    const std::vector<std::byte> raw{std::byte{0x00}, std::byte{0xff}, std::byte{0x41}};
    const auto encoded = arrakis::streaming::serialize_late_trade(
        trade, "finalized", "market.raw.trades", 4, 88, "XLK", raw,
        1'800'000'000'000LL, 1'800'000'060'000LL, 1'800'000'065'000LL);
    market::events::v1::LateTradeEvent event;
    ASSERT_TRUE(event.ParseFromArray(encoded.data(), static_cast<int>(encoded.size())));
    EXPECT_EQ(event.metadata().schema_version(), "late-trade-v2");
    EXPECT_EQ(event.metadata().event_id(), "bar-aggregator:late:market.raw.trades:4:88");
    EXPECT_EQ(event.late_output_id(), event.metadata().event_id());
    EXPECT_EQ(event.trade_event_id(), trade.event_id);
    EXPECT_EQ(event.original_payload().size(), raw.size());
    EXPECT_EQ(static_cast<unsigned char>(event.original_payload()[1]), 0xffU);
    EXPECT_EQ(event.source_topic(), "market.raw.trades");
    EXPECT_EQ(event.source_partition(), 4);
    EXPECT_EQ(event.source_offset(), 88);
    EXPECT_EQ(event.source_key(), "XLK");
    EXPECT_EQ(event.finalized_window_start_unix_ms(), 1'800'000'000'000LL);
    EXPECT_EQ(event.finalized_window_end_unix_ms(), 1'800'000'060'000LL);
    EXPECT_EQ(event.watermark_unix_ms(), 1'800'000'065'000LL);
}

TEST(ProtobufSerializationTest, SameLateTradeIgnoresOnlyReplayFields) {
    const arrakis::market::NormalizedTrade trade{
        "legacy-content-hash", "finnhub", "XLK", 100.25, 3.0, 1'800'000'000'010ULL,
        {}, "correlation", 1'800'000'000'020ULL
    };
    const std::vector<std::byte> raw{std::byte{0x00}, std::byte{0xff}, std::byte{0x41}};
    const std::vector<std::byte> other_raw{std::byte{0x00}, std::byte{0xff}, std::byte{0x42}};
    const auto serialize = [&](std::int64_t offset, const std::vector<std::byte>& payload, std::int64_t watermark) {
        return arrakis::streaming::serialize_late_trade(
            trade, "finalized", "market.raw.trades", 4, offset, "XLK", payload,
            1'800'000'000'000LL, 1'800'000'060'000LL, watermark);
    };
    const auto stored = serialize(88, raw, 1'800'000'065'000LL);
    market::events::v1::LateTradeEvent replay;
    const auto later_watermark = serialize(88, raw, 1'800'000'099'000LL);
    ASSERT_TRUE(replay.ParseFromArray(later_watermark.data(), static_cast<int>(later_watermark.size())));
    replay.mutable_metadata()->set_produced_time_unix_ms(1);
    const auto text = replay.SerializeAsString();
    const auto replayed = std::as_bytes(std::span(text.data(), text.size()));

    EXPECT_TRUE(arrakis::streaming::same_late_trade(stored, replayed));
    EXPECT_FALSE(arrakis::streaming::same_late_trade(stored, serialize(89, raw, 1'800'000'065'000LL)));
    EXPECT_FALSE(arrakis::streaming::same_late_trade(stored, serialize(88, other_raw, 1'800'000'065'000LL)));
    const std::vector<std::byte> unreadable{std::byte{0xff}};
    EXPECT_FALSE(arrakis::streaming::same_late_trade(unreadable, unreadable));
}

TEST(OffsetCommitFrontierTest, HoldsPartitionUntilBarIsDurable) {
    arrakis::streaming::OffsetCommitFrontier frontier;
    const arrakis::streaming::KafkaRecord first{"market.raw.trades", "XLK", {}, 2, 100};
    const arrakis::streaming::KafkaRecord later{"market.raw.trades", "SPY", {}, 2, 101};

    frontier.observe(first);
    frontier.hold("XLK:bar:1", first.partition, first.offset);
    EXPECT_TRUE(frontier.ready().empty());
    frontier.observe(later);
    EXPECT_TRUE(frontier.ready().empty());

    frontier.release("XLK:bar:1");
    const auto ready = frontier.ready();
    ASSERT_EQ(ready.size(), 1U);
    EXPECT_EQ(ready.front().partition, 2);
    EXPECT_EQ(ready.front().next_offset, 102);
    frontier.mark_committed(ready.front());
    EXPECT_TRUE(frontier.ready().empty());
}

TEST(OffsetCommitFrontierTest, CommitsPartitionsIndependently) {
    arrakis::streaming::OffsetCommitFrontier frontier;
    const arrakis::streaming::KafkaRecord held{"market.raw.trades", "XLK", {}, 0, 40};
    const arrakis::streaming::KafkaRecord ready_record{"market.raw.trades", "SPY", {}, 1, 8};

    frontier.observe(held);
    frontier.hold("XLK:bar:1", held.partition, held.offset);
    frontier.observe(ready_record);
    const auto ready = frontier.ready();

    ASSERT_EQ(ready.size(), 1U);
    EXPECT_EQ(ready.front().partition, 1);
    EXPECT_EQ(ready.front().next_offset, 9);
}

TEST(OffsetCommitFrontierTest, AcceptsReplayFromCommittedPositionWithoutRegressingFrontier) {
    arrakis::streaming::OffsetCommitFrontier frontier;
    frontier.observe({"market.raw.trades", "XLK", {}, 0, 10});
    const auto first_ready = frontier.ready();
    ASSERT_EQ(first_ready.size(), 1U);
    EXPECT_EQ(first_ready.front().next_offset, 11);
    frontier.mark_committed(first_ready.front());

    frontier.observe({"market.raw.trades", "XLK", {}, 0, 12});
    frontier.observe({"market.raw.trades", "XLK", {}, 0, 11});
    const auto replay_ready = frontier.ready();
    ASSERT_EQ(replay_ready.size(), 1U);
    EXPECT_EQ(replay_ready.front().next_offset, 13);
}

TEST(OffsetCommitFrontierTest, RejectsReplayBehindCommittedPosition) {
    arrakis::streaming::OffsetCommitFrontier frontier;
    frontier.observe({"market.raw.trades", "XLK", {}, 0, 10});
    const auto ready = frontier.ready();
    ASSERT_EQ(ready.size(), 1U);
    frontier.mark_committed(ready.front());

    EXPECT_THROW(frontier.observe({"market.raw.trades", "XLK", {}, 0, 9}), std::invalid_argument);
}

TEST(OffsetCommitFrontierTest, IdentifiesOnlyItsOwnCommittedReplays) {
    arrakis::streaming::OffsetCommitFrontier frontier;
    const auto record = [](std::int32_t partition, std::int64_t offset) {
        return arrakis::streaming::KafkaRecord{"market.bars.5m", "XLK", {}, partition, offset};
    };
    EXPECT_FALSE(frontier.already_committed(record(0, 10)));
    frontier.observe(record(0, 10));
    frontier.hold("bar", 0, 10);
    frontier.observe(record(0, 11));
    EXPECT_FALSE(frontier.already_committed(record(0, 10)));  // delivered, not durable

    frontier.release("bar");
    frontier.mark_committed({0, 12});
    EXPECT_TRUE(frontier.already_committed(record(0, 10)));
    EXPECT_TRUE(frontier.already_committed(record(0, 11)));
    EXPECT_FALSE(frontier.already_committed(record(0, 12)));
    EXPECT_FALSE(frontier.already_committed(record(0, 9)));   // never delivered here
    EXPECT_FALSE(frontier.already_committed(record(1, 10)));
}

TEST(OffsetCommitFrontierTest, RejectsOffsetWhoseNextPositionWouldOverflow) {
    arrakis::streaming::OffsetCommitFrontier frontier;
    const arrakis::streaming::KafkaRecord last_offset{
        "market.raw.trades", "XLK", {}, 0, std::numeric_limits<std::int64_t>::max()};
    EXPECT_THROW(frontier.observe(last_offset), std::invalid_argument);
}

TEST(KafkaOffsetTest, ComputesNextOffsetWithoutSignedOverflow) {
    EXPECT_EQ(arrakis::streaming::checked_next_offset(std::numeric_limits<std::int64_t>::max() - 1),
              std::numeric_limits<std::int64_t>::max());
    EXPECT_THROW(static_cast<void>(arrakis::streaming::checked_next_offset(
                     std::numeric_limits<std::int64_t>::max())),
                 std::invalid_argument);
    EXPECT_THROW(static_cast<void>(arrakis::streaming::checked_next_offset(-1)), std::invalid_argument);
}

TEST(OffsetCommitFrontierTest, FailsClosedAtPendingWorkBound) {
    arrakis::streaming::OffsetCommitFrontier frontier(1);
    frontier.observe({"market.raw.trades", "XLK", {}, 0, 10});
    frontier.hold("XLK:bar:1", 0, 10);
    frontier.observe({"market.raw.trades", "SPY", {}, 0, 11});
    EXPECT_EQ(frontier.held_key_count(), 1U);
    EXPECT_THROW(frontier.hold("SPY:bar:1", 0, 11), std::runtime_error);
    frontier.release("XLK:bar:1");
    EXPECT_EQ(frontier.held_key_count(), 0U);
    EXPECT_NO_THROW(frontier.hold("SPY:bar:1", 0, 11));
}

TEST(WatermarkCandidateTest, MissingClockInvalidatesPriorReceiveObservation) {
    using Candidate = arrakis::streaming::WatermarkCandidate;
    Candidate candidate({Candidate::Policy::feed_idleness, 100'000U, 10U, "clock-A"});
    static_cast<void>(candidate.on_trade("A", 1'000U, 1'000U, "clock-A"));
    static_cast<void>(candidate.on_trade("A", 2'000U, 0U, "", false));
    const auto advances = candidate.on_trade("B", 3'000U, 1'000'000U, "clock-A");
    EXPECT_TRUE(std::none_of(advances.begin(), advances.end(), [](const auto& advance) {
        return advance.symbol == "A" && advance.reason == Candidate::Advance::Reason::feed_idleness;
    }));
    const auto restored = candidate.snapshot();
    const auto a = std::find_if(restored.symbols.begin(), restored.symbols.end(),
        [](const auto& state) { return state.symbol == "A"; });
    ASSERT_NE(a, restored.symbols.end());
    EXPECT_FALSE(a->has_receive_time);
    EXPECT_EQ(a->last_receive_monotonic_ns, 0U);
}

TEST(WatermarkCandidateTest, IdlePromotionPrecedesResumedTradeClassification) {
    using Candidate = arrakis::streaming::WatermarkCandidate;
    Candidate candidate({Candidate::Policy::feed_idleness, 5'000U, 5'000'000'000U, "clock-A"});
    arrakis::bar_aggregator::BarAggregator aggregator(60, 5, 15, std::chrono::seconds(1));
    const auto apply = [&](const arrakis::market::NormalizedTrade& trade) {
        const auto advances = candidate.on_trade(trade.symbol, trade.source_timestamp_unix_ms,
            trade.source_receive_monotonic_ns, trade.source_clock_domain);
        for (const auto& advance : advances)
            static_cast<void>(aggregator.advanceWatermarkForSymbol(advance.symbol, advance.watermark_ms));
        return aggregator.onTrade(trade);
    };
    auto first = arrakis::market::NormalizedTrade{"a-1", "finnhub", "A", 10.0, 1.0,
        60'020U, {}, {}, 1U};
    first.source_receive_monotonic_ns = 1'000'000'000U;
    first.source_clock_domain = "clock-A";
    static_cast<void>(apply(first));
    auto max = arrakis::market::NormalizedTrade{"a-2", "finnhub", "A", 11.0, 1.0,
        120'010U, {}, {}, 2U};
    max.source_receive_monotonic_ns = 3'000'000'000U;
    max.source_clock_domain = "clock-A";
    static_cast<void>(apply(max));
    EXPECT_EQ(aggregator.watermarkForSymbol("A"), 115'010U);
    auto other = arrakis::market::NormalizedTrade{"b-1", "finnhub", "B", 20.0, 1.0,
        500'000U, {}, {}, 3U};
    other.source_receive_monotonic_ns = 9'000'000'000U;
    other.source_clock_domain = "clock-A";
    static_cast<void>(apply(other));
    EXPECT_EQ(aggregator.watermarkForSymbol("A"), 120'010U);
    auto resumed = arrakis::market::NormalizedTrade{"a-3", "finnhub", "A", 12.0, 1.0,
        60'020U, {}, {}, 4U};
    resumed.source_receive_monotonic_ns = 10'000'000'000U;
    resumed.source_clock_domain = "clock-A";
    static_cast<void>(apply(resumed));
    const auto late = aggregator.drainLateTrades();
    ASSERT_EQ(late.size(), 1U);
    EXPECT_EQ(late.front().trade.event_id, "a-3");
}

}  // namespace
