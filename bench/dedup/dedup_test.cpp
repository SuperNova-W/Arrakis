#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/streaming/bloom_exact_classification.hpp"
#include "arrakis/streaming/dedup_filter.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_set>

namespace {
arrakis::market::NormalizedTrade trade(std::string id, const std::uint64_t time) {
    arrakis::market::NormalizedTrade value;
    value.event_id = std::move(id);
    value.source = "finnhub";
    value.symbol = "XLK";
    value.price = 100.0;
    value.volume = 1.0;
    value.source_timestamp_unix_ms = time;
    return value;
}
}

TEST(DedupBenchmark, ProductionExactTtlSetSuppressesDuplicateWithinWindow) {
    arrakis::bar_aggregator::BarAggregator exact(60, 0, 1, std::chrono::milliseconds(1000), 100);
    EXPECT_EQ(exact.onTrade(trade("session:record:frame:trade-1", 1'700'000'000'000ULL)).size(), 0U);
    EXPECT_EQ(exact.onTrade(trade("session:record:frame:trade-1", 1'700'000'000'000ULL)).size(), 0U);
    EXPECT_EQ(exact.duplicate_count(), 1U);
    EXPECT_EQ(exact.deduplication_cache_size(), 1U);
}

TEST(DedupBenchmark, BloomExactClassificationNeverDropsUnseenValidIds) {
    using arrakis::streaming::BloomExactClassification;
    arrakis::streaming::RotatingBloomHint hint({1, 1, 1, 60'000, 17});
    std::unordered_set<std::string> exact_ledger;
    std::size_t admitted_never_seen = 0;
    std::size_t exact_confirmed_duplicates = 0;
    // Saturate the probabilistic hint so unseen IDs are likely to be positive.
    for (int i = 0; i < 100; ++i) hint.insert("seed:" + std::to_string(i), 1'700'000'000'000ULL);
    for (int i = 0; i < 100; ++i) {
        const auto id = "valid:" + std::to_string(i);
        const bool hint_positive = hint.maybe_contains(id, 1'700'000'000'000ULL);
        const bool exact_exists = exact_ledger.contains(id);
        const auto classification = arrakis::streaming::classify_bloom_exact_lookup(hint_positive, exact_exists);
        if (classification == BloomExactClassification::hint_positive_duplicate ||
            classification == BloomExactClassification::hint_negative_duplicate_miss) {
            ++exact_confirmed_duplicates;
            continue;
        }
        // Both hint outcomes still run the durable exact insert; a Bloom
        // positive with no exact hit is a false-positive lookup, not a drop.
        exact_ledger.insert(id);
        ++admitted_never_seen;
        hint.insert(id, 1'700'000'000'000ULL);
    }
    EXPECT_EQ(admitted_never_seen, 100U);
    EXPECT_EQ(exact_confirmed_duplicates, 0U);
    EXPECT_EQ(exact_ledger.size(), 100U);
}

TEST(DedupBenchmark, BloomHintCanExpireOldSliceWithoutChangingExactDecision) {
    arrakis::streaming::RotatingBloomHint hint({8, 8, 1, 60'000, 9});
    hint.insert("session:record:frame:trade-1", 60'000);
    EXPECT_TRUE(hint.maybe_contains("session:record:frame:trade-1", 60'001));
    EXPECT_FALSE(hint.maybe_contains("session:record:frame:trade-1", 180'000));
}
