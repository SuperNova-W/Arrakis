#include "arrakis/database/postgres.hpp"
#include "arrakis/serialization/serialization.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <unistd.h>

namespace {
TEST(AggregationCheckpointApi, PersistsAndRecoversScopedOccurrenceOutputAndActiveState) {
    auto database = arrakis::database::PostgresPool(arrakis::database::database_config_from_environment());
    const auto unique = std::to_string(::getpid()) + "-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    arrakis::database::AggregationCheckpointKey key;
    key.stream_id = "checkpoint-api-smoke:" + unique;
    key.consumer_group = "checkpoint-api-group";
    key.input_topic = "market.raw.trades";
    key.partition = 0;
    key.initial_next_offset = 0;
    key.owner_token = "owner-one";
    key.config_fingerprint = std::string(64, 'a');
    ASSERT_EQ(database.claim_aggregation_partition(key), 1);
    arrakis::bar_aggregator::BarAggregator aggregator(60, 0, 15, std::chrono::seconds(1));

    const auto minute = std::chrono::duration_cast<std::chrono::minutes>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto start = static_cast<std::uint64_t>(minute) * 60000U;
    arrakis::market::NormalizedTrade first;
    first.event_id = "capture:" + unique + ":0";
    first.source = "finnhub";
    first.symbol = "XLK";
    first.price = 101.1234567890123;
    first.volume = 0.1;
    first.source_timestamp_unix_ms = start + 1000U;
    first.received_timestamp_unix_ms = start + 1100U;
    first.source_occurrence_id = first.event_id;
    const auto first_digest = arrakis::market::semantic_trade_sha256(first);
    EXPECT_FALSE(database.aggregation_occurrence_exists(
        key, first.event_id, first.symbol, first_digest));
    static_cast<void>(aggregator.onTrade(first, 0));
    const auto one_minute = aggregator.advanceWatermarkForSymbol("XLK", start + 60000U);
    ASSERT_EQ(one_minute.size(), 1U);
    const auto symbol_state = arrakis::bar_aggregator::BarAggregatorSymbolState{
        "XLK", start + 1000U, start + 60000U};
    const auto output_payload = arrakis::streaming::serialize_bar(one_minute.front());
    const std::vector<arrakis::database::BarOutput> outputs{{
        one_minute.front().event_id, "market.bars.1m", "XLK", output_payload}};
    database.persist_aggregation_transition(key, 1, 0, symbol_state, first,
        arrakis::streaming::serialize_trade(first), first_digest, 0, false,
        one_minute, {}, outputs, {first.event_id});
    EXPECT_TRUE(database.aggregation_occurrence_exists(
        key, first.event_id, first.symbol, first_digest));
    EXPECT_THROW(static_cast<void>(database.aggregation_occurrence_exists(
        key, first.event_id, "XLF", first_digest)), std::runtime_error);
    EXPECT_THROW(static_cast<void>(database.aggregation_occurrence_exists(
        key, first.event_id, first.symbol, std::string(64, 'b'))),
        std::runtime_error);

    auto restored = database.load_aggregation_checkpoint(key, 100U, 1024U * 1024U);
    ASSERT_EQ(restored.processed_next_offset, 1);
    ASSERT_EQ(restored.symbols.size(), 1U);
    EXPECT_EQ(restored.symbols.front().watermark_ms, start + 60000U);
    EXPECT_TRUE(restored.unfinalized_trade_payloads.empty());
    const auto seeds = database.incomplete_five_minute_seed_bars(key);
    ASSERT_EQ(seeds.size(), 1U);
    ASSERT_EQ(seeds.front().trade_event_ids.size(), 1U);
    EXPECT_EQ(seeds.front().trade_event_ids.front().event_id, first.event_id);
    EXPECT_EQ(seeds.front().trade_event_ids.front().source_offset, 0);
    EXPECT_EQ(seeds.front().trade_event_ids.front().received_time_ms, first.received_timestamp_unix_ms);
    const auto pending = database.pending_aggregation_outputs(key, 1, 10U);
    ASSERT_EQ(pending.size(), 1U);
    EXPECT_EQ(pending.front().output.event_id, one_minute.front().event_id);
    database.mark_aggregation_outputs_published(key, {one_minute.front().event_id});
    EXPECT_TRUE(database.pending_aggregation_outputs(key, 1, 10U).empty());

    arrakis::market::NormalizedTrade late;
    late.event_id = "capture:" + unique + ":late";
    late.source = "finnhub";
    late.symbol = "XLK";
    late.price = 102.0;
    late.volume = 0.2;
    late.source_timestamp_unix_ms = start + 2000U;
    late.received_timestamp_unix_ms = start + 2100U;
    late.source_occurrence_id = late.event_id;
    ASSERT_TRUE(aggregator.onTrade(late, 1).empty());
    const auto late_records = aggregator.drainLateTrades();
    ASSERT_EQ(late_records.size(), 1U);
    const auto late_id = "late:" + unique;
    const auto late_payload = arrakis::streaming::serialize_late_trade(
        late, late_records.front().reason, key.input_topic, key.partition, 1,
        "XLK", {}, static_cast<std::int64_t>(start),
        static_cast<std::int64_t>(start + 60000U),
        static_cast<std::int64_t>(start + 60000U));
    database.persist_aggregation_transition(
        key, 2, 1, symbol_state, late,
        arrakis::streaming::serialize_trade(late),
        arrakis::market::semantic_trade_sha256(late), 1, false, {}, {},
        {{late_id, "market.late.trades", late_id, late_payload}}, {}, {}, "{}",
        arrakis::database::AdmissionDisposition::late_side_output,
        late_records.front().reason);
    database.advance_duplicate_aggregation_checkpoint(key, 3, 2, first,
                                                      first_digest, 2);
    const auto admissions = database.aggregation_admissions(key, 2);
    ASSERT_EQ(admissions.size(), 3U);
    EXPECT_EQ(admissions[0].disposition,
              arrakis::database::AdmissionDisposition::admitted_to_bar);
    EXPECT_EQ(admissions[1].disposition,
              arrakis::database::AdmissionDisposition::late_side_output);
    EXPECT_EQ(admissions[2].disposition,
              arrakis::database::AdmissionDisposition::exact_duplicate);

    arrakis::market::NormalizedTrade active;
    active.event_id = "capture:" + unique + ":active";
    active.source = "finnhub";
    active.symbol = "XLK";
    active.price = 103.0;
    active.volume = 0.3;
    active.source_timestamp_unix_ms = start + 61000U;
    active.received_timestamp_unix_ms = start + 61100U;
    active.source_occurrence_id = active.event_id;
    EXPECT_TRUE(aggregator.onTrade(active, 3).empty());
    static_cast<void>(
        aggregator.advanceWatermarkForSymbol("XLK", start + 61000U));
    const arrakis::bar_aggregator::BarAggregatorSymbolState active_state{
        "XLK", start + 61000U, start + 61000U};
    database.persist_aggregation_transition(
        key, 4, 3, active_state, active,
        arrakis::streaming::serialize_trade(active),
        arrakis::market::semantic_trade_sha256(active), 3, true, {}, {}, {},
        {});
    EXPECT_THROW(
        static_cast<void>(database.load_aggregation_checkpoint(key, 10U, 1U)),
        std::runtime_error);
    const auto active_checkpoint =
        database.load_aggregation_checkpoint(key, 10U, 1024U * 1024U);
    ASSERT_EQ(active_checkpoint.unfinalized_trade_payloads.size(), 1U);
    ASSERT_EQ(active_checkpoint.unfinalized_source_offsets.size(), 1U);
    EXPECT_EQ(active_checkpoint.unfinalized_source_offsets.front(), 3);

    auto conflict = first;
    conflict.price += 1.0;
    EXPECT_THROW(database.persist_aggregation_transition(
                     key, 5, 4, symbol_state, conflict,
                     arrakis::streaming::serialize_trade(conflict),
                     arrakis::market::semantic_trade_sha256(conflict), 4, false,
                     {}, {}, {}, {}),
                 std::runtime_error);
    EXPECT_EQ(database.load_aggregation_checkpoint(key, 10U, 1024U * 1024U)
                  .processed_next_offset,
              4);
    database.persist_aggregation_auxiliary_transition(
        key, 5, 4,
        {"dead-letter:" + unique,
         "dead-letter.events",
         "dead-letter:" + unique,
         {std::byte{0x01}}},
        arrakis::database::AdmissionDisposition::rejected_malformed,
        "invalid normalized trade protobuf", "malformed:" + unique);
    const auto all_admissions = database.aggregation_admissions(key, 4);
    ASSERT_EQ(all_admissions.size(), 5U);
    for (std::size_t index = 0; index < all_admissions.size(); ++index) {
        EXPECT_EQ(all_admissions[index].source_offset,
                  static_cast<std::int64_t>(index));
    }
    EXPECT_EQ(all_admissions.back().disposition,
              arrakis::database::AdmissionDisposition::rejected_malformed);
    EXPECT_EQ(all_admissions.back().occurrence_id, "malformed:" + unique);

    // Replaying the already checkpointed offset with a different disposition
    // must fail the prior-offset CAS before the admission upsert can run.
    EXPECT_THROW(database.persist_aggregation_transition(
                     key, 1, 0, symbol_state, first,
                     arrakis::streaming::serialize_trade(first), first_digest,
                     0, false, {}, {}, {}, {}, {}, "{}",
                     arrakis::database::AdmissionDisposition::late_side_output,
                     "conflicting replay disposition"),
                 std::runtime_error);
    const auto after_replay = database.aggregation_admissions(key, 4);
    ASSERT_EQ(after_replay.size(), 5U);
    EXPECT_EQ(after_replay.front().source_offset, 0);
    EXPECT_EQ(after_replay.front().disposition,
              arrakis::database::AdmissionDisposition::admitted_to_bar);

    auto stale_key = key;
    stale_key.owner_token = "owner-two";
    EXPECT_EQ(database.claim_aggregation_partition(stale_key), 2);
    EXPECT_THROW(database.advance_duplicate_aggregation_checkpoint(
                     key, 5, 4, first, first_digest, 4),
                 std::runtime_error);
}

TEST(AggregationCheckpointApi, BatchCasAndUncommittedTailReplay) {
    auto database = arrakis::database::PostgresPool(
        arrakis::database::database_config_from_environment());
    const auto unique = std::to_string(::getpid()) + "-batch-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    arrakis::database::AggregationCheckpointKey key;
    key.stream_id = "checkpoint-batch-api:" + unique;
    key.consumer_group = "checkpoint-batch-api-group";
    key.input_topic = "market.raw.trades";
    key.partition = 0;
    key.initial_next_offset = 0;
    key.owner_token = "batch-owner-one";
    key.config_fingerprint = std::string(64, 'b');
    ASSERT_EQ(database.claim_aggregation_partition(key), 1);

    arrakis::market::NormalizedTrade first;
    first.event_id = "capture:" + unique + ":first";
    first.source_occurrence_id = first.event_id;
    first.source = "finnhub";
    first.symbol = "XLK";
    first.price = 123.45;
    first.volume = 2.0;
    first.source_timestamp_unix_ms = 1'700'000'001'000ULL;
    first.received_timestamp_unix_ms = first.source_timestamp_unix_ms + 5U;
    const auto payload = arrakis::streaming::serialize_trade(first);
    const auto digest = arrakis::market::semantic_trade_sha256(first);
    arrakis::database::AggregationCheckpointBatch batch;
    for (const auto offset : {0, 1}) {
        arrakis::database::AggregationCheckpointBatchRecord record;
        record.source_offset = offset;
        record.trade = first;
        record.normalized_trade_payload = payload;
        record.semantic_payload_sha256 = digest;
        record.disposition = offset == 0
            ? arrakis::database::AdmissionDisposition::admitted_to_bar
            : arrakis::database::AdmissionDisposition::exact_duplicate;
        record.disposition_reason = offset == 0
            ? "accepted into event-time aggregation"
            : "captured occurrence already admitted at an earlier source offset";
        batch.records.push_back(std::move(record));
    }
    batch.all_symbol_states.push_back({"XLK", first.source_timestamp_unix_ms,
                                       first.source_timestamp_unix_ms});
    batch.watermark_candidate_state = "{}";
    batch.outputs.push_back({{"batch-output:" + unique, "market.bars.1m",
                              "XLK", {std::byte{0x01}}}, 1});

    // A process crash before the batch transaction leaves the durable frontier
    // unchanged; replaying the tail then submits the same records.
    ASSERT_EQ(database.load_aggregation_checkpoint(key, 10U, 1024U * 1024U)
                  .processed_next_offset,
              0);
    EXPECT_TRUE(database.aggregation_admissions(key, 1).empty());
    database.persist_aggregation_batch_transition(key, 2, 0, batch);
    const auto committed = database.load_aggregation_checkpoint(
        key, 10U, 1024U * 1024U);
    EXPECT_EQ(committed.processed_next_offset, 2);
    ASSERT_EQ(database.aggregation_admissions(key, 1).size(), 2U);
    EXPECT_EQ(database.aggregation_admissions(key, 1)[1].disposition,
              arrakis::database::AdmissionDisposition::exact_duplicate);
    ASSERT_EQ(database.pending_aggregation_outputs(key, 2, 10U).size(), 1U);

    arrakis::database::AggregationCheckpointBatch stale = batch;
    stale.records.front().source_offset = 2;
    stale.records.resize(1U);
    EXPECT_THROW(database.persist_aggregation_batch_transition(key, 3, 0, stale),
                 std::runtime_error);
    EXPECT_EQ(database.load_aggregation_checkpoint(key, 10U, 1024U * 1024U)
                  .processed_next_offset,
              2);
    EXPECT_EQ(database.aggregation_admissions(key, 2).size(), 2U);

    arrakis::market::NormalizedTrade tail = first;
    tail.event_id += ":tail";
    tail.source_occurrence_id = tail.event_id;
    tail.source_timestamp_unix_ms += 60'000U;
    tail.received_timestamp_unix_ms += 60'000U;
    arrakis::database::AggregationCheckpointBatch tail_batch;
    arrakis::database::AggregationCheckpointBatchRecord tail_record;
    tail_record.source_offset = 2;
    tail_record.trade = tail;
    tail_record.normalized_trade_payload = arrakis::streaming::serialize_trade(tail);
    tail_record.semantic_payload_sha256 =
        arrakis::market::semantic_trade_sha256(tail);
    tail_record.disposition_reason = "accepted into event-time aggregation";
    tail_batch.records.push_back(std::move(tail_record));
    tail_batch.all_symbol_states.push_back(
        {"XLK", tail.source_timestamp_unix_ms, tail.source_timestamp_unix_ms});
    tail_batch.watermark_candidate_state = "{}";
    EXPECT_EQ(database.load_aggregation_checkpoint(key, 10U, 1024U * 1024U)
                  .processed_next_offset,
              2);
    database.persist_aggregation_batch_transition(key, 3, 2, tail_batch);
    EXPECT_EQ(database.load_aggregation_checkpoint(key, 10U, 1024U * 1024U)
                  .processed_next_offset,
              3);
}

TEST(LateTradeIntentApi, AcceptsReplayAndRejectsDifferentSourceRecord) {
    auto database = arrakis::database::PostgresPool(arrakis::database::database_config_from_environment());
    const auto unique = std::to_string(::getpid()) + "-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    arrakis::market::NormalizedTrade trade;
    trade.event_id = "late-replay:" + unique;
    trade.source = "finnhub";
    trade.symbol = "XLK";
    trade.price = 101.5;
    trade.volume = 1.0;
    trade.source_timestamp_unix_ms = now;
    trade.received_timestamp_unix_ms = now + 1U;
    const auto id = "bar-aggregator:late:" + unique;
    const auto intent = [&](const arrakis::market::NormalizedTrade& source, std::int64_t watermark) {
        return arrakis::database::BarOutput{id, "market.late.trades", id,
            arrakis::streaming::serialize_late_trade(source, "finalized", "market.raw.trades", 0, 7, "XLK",
                arrakis::streaming::serialize_trade(source), 0, 60'000, watermark)};
    };
    const auto occurrence = [](const arrakis::market::NormalizedTrade& source) {
        return arrakis::bar_aggregator::DeduplicationEntry{source.symbol, source.event_id,
            source.source_timestamp_unix_ms, arrakis::market::semantic_trade_sha256(source)};
    };
    EXPECT_TRUE(database.persist_late_trade_intent(occurrence(trade), intent(trade, 65'000)));
    // Crash before publication: the replay has a new watermark and is still pending.
    EXPECT_TRUE(database.persist_late_trade_intent(occurrence(trade), intent(trade, 99'000)));
    database.mark_bar_outputs_published({id});
    // Crash before the offset commit: the replay is accepted and not published again.
    EXPECT_FALSE(database.persist_late_trade_intent(occurrence(trade), intent(trade, 120'000)));

    auto other = trade;
    other.event_id += ":other";
    other.price = 102.5;
    EXPECT_THROW(static_cast<void>(
        database.persist_late_trade_intent(occurrence(other), intent(other, 65'000))), std::runtime_error);
}
} // namespace
