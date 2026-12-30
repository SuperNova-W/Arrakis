#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/bar_aggregator/checkpoint_batch.hpp"
#include "arrakis/streaming/watermark.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using arrakis::bar_aggregator::HybridCheckpointBatchConfig;
using arrakis::bar_aggregator::HybridCheckpointMode;
using Clock = std::chrono::steady_clock;

TEST(HybridCheckpointBatchConfig, DefaultsToPerRecordAndRequiresBothBoundsForBatch) {
  const auto defaults = arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
      "per_record", "", "");
  EXPECT_EQ(defaults.mode, HybridCheckpointMode::per_record);
  EXPECT_THROW(arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
                   "batch", "", "10"),
               std::invalid_argument);
  EXPECT_THROW(arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
                   "batch", "8", ""),
               std::invalid_argument);
  EXPECT_THROW(arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
                   "batch", "10001", "10"),
               std::invalid_argument);
  const auto batch = arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
      "batch", "8", "250");
  EXPECT_EQ(batch.maximum_records, 8U);
  EXPECT_EQ(batch.maximum_delay, std::chrono::milliseconds(250));
}

TEST(HybridCheckpointBatch, FlushesAtRecordLimitAndDeadline) {
  const auto config = arrakis::bar_aggregator::parse_hybrid_checkpoint_batch_config(
      "batch", "3", "100");
  const auto opened = Clock::time_point{};
  EXPECT_FALSE(arrakis::bar_aggregator::hybrid_batch_flush_due(
      config, 2, opened, opened + std::chrono::milliseconds(99)));
  EXPECT_TRUE(arrakis::bar_aggregator::hybrid_batch_flush_due(
      config, 3, opened, opened + std::chrono::milliseconds(1)));
  EXPECT_TRUE(arrakis::bar_aggregator::hybrid_batch_flush_due(
      config, 1, opened, opened + std::chrono::milliseconds(100)));
}

TEST(HybridCheckpointBatch, IntraBatchRepeatedOccurrenceIsAnExactDuplicate) {
  arrakis::bar_aggregator::HybridBatchOccurrenceIndex index;
  EXPECT_FALSE(index.remember("occ-1", "XLK", std::string(64, 'a')));
  EXPECT_TRUE(index.remember("occ-1", "XLK", std::string(64, 'a')));
  EXPECT_THROW(index.remember("occ-1", "XLK", std::string(64, 'b')),
               std::runtime_error);
}

struct FoldResult final {
  std::vector<std::string> dispositions;
  std::vector<std::string> outputs;
};

void append_bar_signature(FoldResult &result,
                          const arrakis::bar_aggregator::MarketBar &bar) {
  std::ostringstream signature;
  signature.precision(17);
  signature << "bar/" << bar.interval << '/' << bar.event_id << '/' << bar.symbol
            << '/' << bar.open << '/' << bar.high << '/' << bar.low << '/'
            << bar.close << '/' << bar.volume << '/' << bar.trade_count;
  for (const auto &id : bar.trade_event_ids)
    signature << '/' << id.event_id << ':' << id.source_offset << ':'
              << id.semantic_payload_sha256;
  result.outputs.push_back(signature.str());
}

arrakis::market::NormalizedTrade make_trade(const std::string &id,
                                             const std::uint64_t time_ms,
                                             const double price) {
  arrakis::market::NormalizedTrade trade;
  trade.event_id = id;
  trade.source_occurrence_id = id;
  trade.source = "finnhub";
  trade.symbol = "XLK";
  trade.price = price;
  trade.volume = 1.0;
  trade.source_timestamp_unix_ms = time_ms;
  trade.received_timestamp_unix_ms = time_ms + 1U;
  return trade;
}

FoldResult fold_sequence(
    const std::vector<arrakis::market::NormalizedTrade> &sequence,
    const std::size_t checkpoint_limit) {
  arrakis::bar_aggregator::BarAggregator aggregator(60, 0, 30,
                                                    std::chrono::seconds(1));
  arrakis::streaming::WatermarkCandidate::Config watermark_config;
  watermark_config.allowed_lateness_ms = 0;
  arrakis::streaming::WatermarkCandidate watermark(watermark_config);
  arrakis::bar_aggregator::HybridBatchOccurrenceIndex batch_index;
  std::unordered_map<std::string, std::string> durable_ids;
  std::vector<std::pair<std::string, std::string>> pending_ids;
  FoldResult result;
  std::int64_t source_offset = 0;

  const auto flush = [&] {
    for (const auto &entry : pending_ids)
      durable_ids.emplace(entry.first, entry.second);
    pending_ids.clear();
    batch_index.clear();
  };
  for (const auto &trade : sequence) {
    const auto digest = std::string(64, static_cast<char>('a' + (trade.event_id.back() % 20)));
    const auto in_batch = checkpoint_limit > 1U &&
        batch_index.remember(trade.event_id, trade.symbol, digest);
    const auto existing = durable_ids.find(trade.event_id);
    if (in_batch || existing != durable_ids.end()) {
      result.dispositions.push_back("exact_duplicate");
      ++source_offset;
      if (checkpoint_limit > 1U &&
          pending_ids.size() >= checkpoint_limit)
        flush();
      continue;
    }
    if (checkpoint_limit > 1U)
      pending_ids.emplace_back(trade.event_id, digest);
    else
      durable_ids.emplace(trade.event_id, digest);

    const auto advances = watermark.on_trade(
        trade.symbol, trade.source_timestamp_unix_ms, 0U, "", false);
    for (const auto &advance : advances) {
      const auto bars = aggregator.advanceWatermarkForSymbol(
          advance.symbol, advance.watermark_ms);
      for (const auto &bar : bars)
        append_bar_signature(result, bar);
    }
    for (const auto &bar : aggregator.drainCompletedFiveMinuteBars())
      append_bar_signature(result, bar);
    const auto late_before = aggregator.late_count();
    for (const auto &bar : aggregator.onTrade(trade, source_offset))
      append_bar_signature(result, bar);
    const auto late = aggregator.drainLateTrades();
    if (aggregator.late_count() != late_before) {
      EXPECT_FALSE(late.empty());
      result.dispositions.push_back("late_side_output");
      for (const auto &item : late)
        result.outputs.push_back("late/" + std::to_string(source_offset) +
                                 "/" + item.trade.event_id + "/" + item.reason);
    } else {
      result.dispositions.push_back("admitted_to_bar");
    }
    ++source_offset;
    if (checkpoint_limit > 1U && pending_ids.size() >= checkpoint_limit)
      flush();
  }
  if (checkpoint_limit > 1U) flush();
  return result;
}

TEST(HybridCheckpointBatch, SequentialDecisionsMatchPerRecordOnRandomizedDuplicateAndLateInput) {
  constexpr std::uint64_t base = 1'700'000'000'000ULL;
  std::mt19937 generator(20261205U);
  std::uniform_int_distribution<int> minute_distribution(0, 35);
  std::uniform_real_distribution<double> price_distribution(10.0, 250.0);
  std::vector<arrakis::market::NormalizedTrade> sequence;
  sequence.reserve(160U);
  for (int index = 0; index < 120; ++index) {
    const auto minute = index < 18 ? index * 2 : minute_distribution(generator);
    const auto id = "random-occurrence-" + std::to_string(index);
    sequence.push_back(make_trade(id, base + static_cast<std::uint64_t>(minute) * 60000U + 1000U,
                                  price_distribution(generator)));
    if (index % 13 == 0) sequence.push_back(sequence.back());
  }
  const auto baseline = fold_sequence(sequence, 1U);
  for (const auto limit : {2U, 3U, 8U, 32U}) {
    const auto batched = fold_sequence(sequence, limit);
    EXPECT_EQ(batched.dispositions, baseline.dispositions) << "batch size=" << limit;
    EXPECT_EQ(batched.outputs, baseline.outputs) << "batch size=" << limit;
  }
  EXPECT_TRUE(std::find(baseline.dispositions.begin(), baseline.dispositions.end(),
                        "exact_duplicate") != baseline.dispositions.end());
  EXPECT_TRUE(std::find(baseline.dispositions.begin(), baseline.dispositions.end(),
                        "late_side_output") != baseline.dispositions.end());
}

} // namespace
