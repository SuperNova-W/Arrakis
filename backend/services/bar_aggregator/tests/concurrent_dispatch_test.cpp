#include "arrakis/bar_aggregator/concurrent_dispatch.hpp"
#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/bar_aggregator/hybrid_commands.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/streaming/transaction_recovery.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;

struct Record {
  std::int32_t partition{};
  std::int64_t offset{};
  std::int64_t value{};
};

struct PauseEvent {
  std::int32_t partition{};
  bool paused{};
};

void record_pause(void *context, const std::int32_t partition,
                  const bool paused) {
  static_cast<std::vector<PauseEvent> *>(context)->push_back(
      {partition, paused});
}

struct AggregationRecord {
  std::int32_t partition{};
  std::int64_t offset{};
  std::string symbol;
  arrakis::market::NormalizedTrade trade;
};

struct FakePollThreadConsumer {
  std::vector<std::string> &operations;

  void seek(const std::string &topic, const std::int32_t partition,
            const std::int64_t offset) {
    operations.push_back("seek:" + topic + ":" + std::to_string(partition) +
                         ":" + std::to_string(offset));
  }
};

struct FakeHybridPartitionState {
  std::uint64_t assignment_epoch{};
  std::int64_t checkpoint_next_offset{};
};

struct FakeHybridRecord {
  std::int32_t partition{};
  std::int64_t offset{};
};

using BarOutputs =
    std::map<std::int32_t, std::vector<std::string>>;

template <typename Record>
std::vector<Record> interleave_partition_records(
    const std::map<std::int32_t, std::vector<Record>> &partitions,
    std::mt19937_64 &random) {
  std::map<std::int32_t, std::size_t> next;
  std::vector<std::int32_t> active;
  std::size_t total{};
  for (const auto &[partition, records] : partitions) {
    next.emplace(partition, 0U);
    active.push_back(partition);
    total += records.size();
  }
  std::vector<Record> interleaved;
  interleaved.reserve(total);
  while (!active.empty()) {
    std::uniform_int_distribution<std::size_t> choose(0U, active.size() - 1U);
    const auto index = choose(random);
    const auto partition = active[index];
    auto &position = next.at(partition);
    interleaved.push_back(partitions.at(partition)[position++]);
    if (position == partitions.at(partition).size())
      active.erase(active.begin() + static_cast<std::ptrdiff_t>(index));
  }
  return interleaved;
}

void append_bar_signature(std::vector<std::string> &outputs,
                          const arrakis::bar_aggregator::MarketBar &bar) {
  std::ostringstream signature;
  signature.precision(17);
  signature << bar.interval << '|' << bar.event_id << '|' << bar.symbol << '|'
            << bar.bar_start.time_since_epoch().count() << '|' << bar.open << '|'
            << bar.high << '|' << bar.low << '|' << bar.close << '|'
            << bar.volume << '|' << bar.trade_count;
  for (const auto &id : bar.trade_event_ids)
    signature << '|' << id.event_id << ':' << id.source_offset;
  outputs.push_back(signature.str());
}

void finalize_partition(
    arrakis::bar_aggregator::BarAggregator &aggregator,
    const std::string &symbol, const std::uint64_t maximum_event_time_ms,
    std::vector<std::string> &outputs) {
  const auto minute_bars = aggregator.advanceWatermarkForSymbol(
      symbol, maximum_event_time_ms + 360'000U);
  for (const auto &bar : minute_bars)
    append_bar_signature(outputs, bar);
  const auto five_minute_bars = aggregator.drainCompletedFiveMinuteBars();
  for (const auto &bar : five_minute_bars)
    append_bar_signature(outputs, bar);
  std::sort(outputs.begin(), outputs.end());
}

TEST(ConcurrentDispatchTest, BoundedQueueRejectsWhenFullAndDrainsAfterClose) {
  arrakis::bar_aggregator::BoundedQueue<int> queue(1U);
  ASSERT_TRUE(queue.try_push(1));
  EXPECT_FALSE(queue.try_push(2));
  EXPECT_EQ(queue.size(), 1U);
  EXPECT_EQ(queue.pop_for(1ms), 1);
  queue.close();
  EXPECT_FALSE(queue.try_push(3));
  EXPECT_FALSE(queue.pop_for(1ms).has_value());
}

TEST(ConcurrentDispatchTest, WorkerConfigurationIsStrictAndDocumentsQueueDefault) {
  const auto defaults = arrakis::bar_aggregator::parse_hybrid_worker_config(
      std::nullopt, std::nullopt);
  EXPECT_EQ(defaults.worker_count, 1U);
  EXPECT_EQ(defaults.queue_capacity, 64U);
  const auto concurrent = arrakis::bar_aggregator::parse_hybrid_worker_config(
      std::string_view{"6"}, std::string_view{"17"});
  EXPECT_EQ(concurrent.worker_count, 6U);
  EXPECT_EQ(concurrent.queue_capacity, 17U);
  EXPECT_THROW(static_cast<void>(
                   arrakis::bar_aggregator::parse_hybrid_worker_config(
                       std::string_view{"7"}, std::nullopt)),
               std::invalid_argument);
  EXPECT_THROW(static_cast<void>(
                   arrakis::bar_aggregator::parse_hybrid_worker_config(
                       std::string_view{"2x"}, std::nullopt)),
               std::invalid_argument);
  EXPECT_THROW(static_cast<void>(
                   arrakis::bar_aggregator::parse_hybrid_worker_config(
                       std::string_view{""}, std::nullopt)),
               std::invalid_argument);
  EXPECT_THROW(static_cast<void>(
                   arrakis::bar_aggregator::parse_hybrid_worker_config(
                       std::string_view{"2"}, std::string_view{"0"})),
               std::invalid_argument);
}

TEST(ConcurrentDispatchTest, WorkerPoolDrainsAcceptedWorkBeforeJoining) {
  arrakis::bar_aggregator::PartitionWorkerPool workers(2U, 2U);
  std::mutex mutex;
  std::vector<std::int32_t> completed;
  std::atomic<bool> release{false};
  ASSERT_TRUE(workers.dispatch(0, [&] {
    while (!release.load(std::memory_order_acquire))
      std::this_thread::yield();
    std::lock_guard lock(mutex);
    completed.push_back(10);
  }));
  ASSERT_TRUE(workers.dispatch(1, [&] {
    std::lock_guard lock(mutex);
    completed.push_back(11);
  }));
  release.store(true, std::memory_order_release);
  workers.shutdown();
  std::sort(completed.begin(), completed.end());
  EXPECT_EQ(completed, (std::vector<std::int32_t>{10, 11}));
}

TEST(ConcurrentDispatchTest, WorkerPoolExposesHandlerFailureToPollThread) {
  arrakis::bar_aggregator::PartitionWorkerPool workers(1U, 1U);
  ASSERT_TRUE(workers.dispatch(0, [] {
    throw std::runtime_error("synthetic worker failure");
  }));
  for (int attempt = 0; attempt < 100; ++attempt) {
    try {
      workers.rethrow_failure();
    } catch (const std::runtime_error &error) {
      EXPECT_STREQ(error.what(), "synthetic worker failure");
      return;
    }
    std::this_thread::sleep_for(1ms);
  }
  FAIL() << "worker failure did not reach the poll thread";
}

TEST(ConcurrentDispatchTest, SerialCommitterStopsAfterACommitFailure) {
  arrakis::bar_aggregator::SerialCommitter committer(2U);
  ASSERT_TRUE(committer.submit([] {
    throw std::runtime_error("synthetic committer failure");
  }));
  for (int attempt = 0; attempt < 100; ++attempt) {
    try {
      committer.rethrow_failure();
    } catch (const std::runtime_error& error) {
      EXPECT_STREQ(error.what(), "synthetic committer failure");
      return;
    }
    std::this_thread::sleep_for(1ms);
  }
  FAIL() << "committer failure did not reach the poll thread";
}

TEST(ConcurrentDispatchTest,
     AbortableCommitterFailureRoutesRewindToPollThread) {
  using arrakis::bar_aggregator::HybridConsumerCommand;
  using arrakis::streaming::KafkaTransactionException;
  using arrakis::streaming::KafkaTransactionErrorFlags;

  arrakis::bar_aggregator::SerialCommitter committer(1U);
  std::promise<std::vector<HybridConsumerCommand>> recovery_commands;
  auto recovered = recovery_commands.get_future();
  ASSERT_TRUE(committer.submit([&] {
    try {
      throw KafkaTransactionException("synthetic abortable transaction",
                                      KafkaTransactionErrorFlags{false, true,
                                                                 false});
    } catch (const KafkaTransactionException& error) {
      if (error.action() !=
          arrakis::streaming::KafkaTransactionRecoveryAction::abort_and_rewind) {
        recovery_commands.set_exception(std::make_exception_ptr(
            std::runtime_error("synthetic committer error was not abortable")));
        return;
      }
      const auto plan = arrakis::streaming::plan_kafka_abort_rewind(
          true, 41, 10, 43);
      recovery_commands.set_value(
          {arrakis::bar_aggregator::Rewind{3, plan.rewind_offset}});
    }
  }));

  const auto commands = recovered.get();
  std::vector<std::string> poller_operations;
  FakePollThreadConsumer poller{poller_operations};
  arrakis::bar_aggregator::execute_hybrid_consumer_commands(
      poller, "synthetic-trades", commands,
      [](const arrakis::bar_aggregator::CommitRequest&) {
        FAIL() << "abort recovery must not submit a commit command";
      });
  EXPECT_EQ(poller_operations,
            (std::vector<std::string>{"seek:synthetic-trades:3:41"}));
}

TEST(ConcurrentDispatchTest, WorkerCountsAndCheckpointModesPreserveRandomizedOutput) {
  constexpr std::int32_t kPartitions = 6;
  constexpr std::int64_t kRecordsPerPartition = 80;
  std::mt19937_64 random(0xB0A7EDULL);
  std::uniform_int_distribution<std::int64_t> values(-1000, 1000);
  std::vector<Record> input;
  for (std::int64_t offset = 0; offset < kRecordsPerPartition; ++offset)
    for (std::int32_t partition = 0; partition < kPartitions; ++partition)
      input.push_back({partition, offset, values(random)});
  std::shuffle(input.begin(), input.end(), random);

  std::map<std::int32_t, std::vector<Record>> ordered;
  for (const auto& record : input)
    ordered[record.partition].push_back(record);
  for (auto& [partition, records] : ordered) {
    static_cast<void>(partition);
    std::sort(records.begin(), records.end(), [](const auto& left, const auto& right) {
      return left.offset < right.offset;
    });
  }
  const auto interleaved = interleave_partition_records(ordered, random);

  using Output = std::map<std::int32_t,
                          std::vector<std::pair<std::int64_t, std::int64_t>>>;
  Output reference;
  for (const auto& [partition, records] : ordered) {
    std::int64_t sum{};
    for (const auto& record : records) {
      sum += record.value;
      reference[partition].emplace_back(record.offset, sum);
    }
  }

  for (const auto worker_count : {2U, 3U, 6U}) {
    for (const bool batch_mode : {false, true}) {
      arrakis::bar_aggregator::PartitionWorkerPool workers(worker_count, 1024U,
                                                           1U);
      std::vector<std::map<std::int32_t, std::int64_t>> sums(worker_count);
      std::vector<Output> outputs(worker_count);
      std::vector<std::map<std::int32_t, std::vector<Record>>> batches(
          worker_count);
      for (const auto& record : interleaved) {
        const auto worker = static_cast<std::size_t>(record.partition) %
                            worker_count;
        ASSERT_TRUE(workers.dispatch(record.partition,
            [&, record, worker, batch_mode] {
              auto consume = [&](const Record& next) {
                auto& sum = sums[worker][record.partition];
                sum += next.value;
                outputs[worker][record.partition].emplace_back(next.offset,
                                                               sum);
              };
              if (!batch_mode) {
                consume(record);
                return;
              }
              auto& batch = batches[worker][record.partition];
              batch.push_back(record);
              if (batch.size() == 32U) {
                for (const auto& item : batch)
                  consume(item);
                batch.clear();
              }
            }));
      }
      if (batch_mode)
        for (std::int32_t partition = 0; partition < kPartitions; ++partition) {
          const auto worker = static_cast<std::size_t>(partition) %
                              worker_count;
          ASSERT_TRUE(workers.dispatch(partition, [&, partition, worker] {
            auto& batch = batches[worker][partition];
            auto& sum = sums[worker][partition];
            for (const auto& item : batch) {
              sum += item.value;
              outputs[worker][partition].emplace_back(item.offset, sum);
            }
            batch.clear();
          }));
        }
      workers.shutdown();
      Output concurrent;
      for (const auto& worker_outputs : outputs)
        for (const auto& [partition, records] : worker_outputs)
          concurrent.emplace(partition, records);
      EXPECT_EQ(concurrent, reference)
          << "workers=" << worker_count << " batch_mode=" << batch_mode;
    }
  }
}

TEST(ConcurrentDispatchTest, FullWorkerQueuePausesPartitionAndResumesInOrder) {
  arrakis::bar_aggregator::PartitionDispatcher<int> dispatcher(1U, 1U, 1U);
  std::vector<PauseEvent> events;
  ASSERT_TRUE(dispatcher.dispatch(7, 10, record_pause, &events));
  ASSERT_TRUE(dispatcher.dispatch(7, 11, record_pause, &events));
  EXPECT_EQ(dispatcher.pending_count(), 1U);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.front().partition, 7);
  EXPECT_TRUE(events.front().paused);
  EXPECT_FALSE(dispatcher.dispatch(7, 12, record_pause, &events));

  EXPECT_EQ(dispatcher.queue(0U).pop_for(1ms), 10);
  dispatcher.drain_pending(record_pause, &events);
  ASSERT_EQ(events.size(), 2U);
  EXPECT_FALSE(events.back().paused);
  EXPECT_EQ(dispatcher.pending_count(), 0U);
  EXPECT_EQ(dispatcher.queue(0U).pop_for(1ms), 11);
}

TEST(ConcurrentDispatchTest, ExhaustedPendingCapacityLeavesRecordWithPoller) {
  arrakis::bar_aggregator::PartitionDispatcher<int> dispatcher(1U, 1U, 1U);
  std::vector<PauseEvent> events;
  ASSERT_TRUE(dispatcher.dispatch(2, 10, record_pause, &events));
  ASSERT_TRUE(dispatcher.dispatch(2, 11, record_pause, &events));
  int retained_by_poller = 12;
  EXPECT_FALSE(dispatcher.dispatch(2, std::move(retained_by_poller),
                                   record_pause, &events));
  EXPECT_EQ(retained_by_poller, 12);
}

TEST(ConcurrentDispatchTest,
     PollThreadCommandsPreserveSingleThreadedDatabaseAndKafkaOrder) {
  constexpr std::uint64_t kEpoch = 17U;
  constexpr std::string_view kTopic = "synthetic-trades";
  std::mt19937_64 random(0x51A1CEULL);
  std::uniform_int_distribution<std::int32_t> partition_distribution(0, 5);
  std::uniform_int_distribution<std::int64_t> offset_distribution(0, 5000);
  std::uniform_int_distribution<std::int64_t> checkpoint_distribution(0, 5001);

  arrakis::bar_aggregator::HybridAssignmentSnapshot snapshot;
  snapshot.assignment_epoch = kEpoch;
  snapshot.assigned_partitions = {0, 1, 2, 3, 4, 5};

  for (int trial = 0; trial < 2000; ++trial) {
    const FakeHybridRecord record{partition_distribution(random),
                                  offset_distribution(random)};
    const auto initial_checkpoint = checkpoint_distribution(random);
    FakeHybridPartitionState old_state{kEpoch, initial_checkpoint};
    FakeHybridPartitionState new_state{kEpoch, initial_checkpoint};
    std::vector<std::string> old_operations;
    std::vector<std::string> new_operations;

    // This is the pre-command single-thread path: a stale record is sought;
    // otherwise PostgreSQL advances first and Kafka commits the next offset.
    if (record.offset < old_state.checkpoint_next_offset) {
      old_operations.push_back(
          "seek:" + std::string(kTopic) + ":" +
          std::to_string(record.partition) + ":" +
          std::to_string(old_state.checkpoint_next_offset));
    } else {
      old_state.checkpoint_next_offset = record.offset + 1;
      old_operations.push_back("postgres:" + std::to_string(record.offset));
      old_operations.push_back("kafka:" + std::to_string(record.offset + 1));
    }

    const auto commands = arrakis::bar_aggregator::process_hybrid_partition_record(
        record, snapshot, new_state,
        [&](const FakeHybridRecord &input,
            const arrakis::bar_aggregator::HybridAssignmentSnapshot &assignment,
            FakeHybridPartitionState &partition_state) {
          EXPECT_EQ(assignment.assignment_epoch, kEpoch);
          std::vector<arrakis::bar_aggregator::HybridConsumerCommand> emitted;
          if (input.offset < partition_state.checkpoint_next_offset) {
            emitted.emplace_back(arrakis::bar_aggregator::SeekTo{
                input.partition, partition_state.checkpoint_next_offset});
            return emitted;
          }
          partition_state.checkpoint_next_offset = input.offset + 1;
          new_operations.push_back("postgres:" + std::to_string(input.offset));
          emitted.emplace_back(arrakis::bar_aggregator::CommitRequest{
              input.partition, input.offset + 1, {}, false});
          return emitted;
        });
    FakePollThreadConsumer fake_consumer{new_operations};
    arrakis::bar_aggregator::execute_hybrid_consumer_commands(
        fake_consumer, std::string(kTopic), commands,
        [&](const arrakis::bar_aggregator::CommitRequest &request) {
          EXPECT_EQ(request.partition, record.partition);
          new_operations.push_back("kafka:" + std::to_string(request.next_offset));
        });

    EXPECT_EQ(new_state.checkpoint_next_offset, old_state.checkpoint_next_offset);
    EXPECT_EQ(new_operations, old_operations) << "trial=" << trial;
  }
}

TEST(ConcurrentDispatchTest, PartitionUnitRejectsStaleAssignmentSnapshots) {
  arrakis::bar_aggregator::HybridAssignmentSnapshot snapshot;
  snapshot.assignment_epoch = 8U;
  snapshot.assigned_partitions = {2};
  FakeHybridPartitionState state{7U, 0};
  const FakeHybridRecord record{2, 0};
  EXPECT_THROW(
      static_cast<void>(arrakis::bar_aggregator::process_hybrid_partition_record(
          record, snapshot, state,
          [](const auto &, const auto &, auto &) {
            return std::vector<arrakis::bar_aggregator::HybridConsumerCommand>{};
          })),
      std::runtime_error);
}

TEST(ConcurrentDispatchTest, AssignmentSnapshotCachesMetadataForRecordEpoch) {
  arrakis::bar_aggregator::HybridAssignmentSnapshot cached;
  std::size_t captures{};
  const auto capture = [&] {
    ++captures;
    return arrakis::streaming::KafkaConsumerGroupMetadata{};
  };

  arrakis::bar_aggregator::refresh_hybrid_assignment_snapshot(
      cached, 4U, {3, 1, 2}, capture);
  ASSERT_TRUE(cached.group_metadata);
  const auto epoch_four_metadata = cached.group_metadata;
  const auto record_four_snapshot = cached;
  arrakis::bar_aggregator::refresh_hybrid_assignment_snapshot(
      cached, 4U, {2, 3, 1, 2}, capture);
  EXPECT_EQ(captures, 1U);
  EXPECT_EQ(cached.group_metadata, epoch_four_metadata);

  // A delayed commit keeps the snapshot captured when its record was
  // dispatched, even after the poll thread captures the next epoch.
  const auto delayed_commit_metadata = record_four_snapshot.group_metadata;
  arrakis::bar_aggregator::refresh_hybrid_assignment_snapshot(
      cached, 5U, {1, 2, 3}, capture);
  ASSERT_TRUE(cached.group_metadata);
  EXPECT_EQ(captures, 2U);
  EXPECT_NE(cached.group_metadata, delayed_commit_metadata);
  EXPECT_EQ(record_four_snapshot.assignment_epoch, 4U);
  EXPECT_EQ(record_four_snapshot.group_metadata, delayed_commit_metadata);
}

TEST(ConcurrentDispatchTest, PartitionAffinityPreservesOrderAndRandomizedOutputs) {
  constexpr std::int32_t kPartitionCount = 6;
  constexpr std::int64_t kRecordsPerPartition = 240;
  arrakis::bar_aggregator::PartitionDispatcher<Record> dispatcher(3U, 32U, 2400U);
  std::vector<Record> input;
  input.reserve(static_cast<std::size_t>(kPartitionCount * kRecordsPerPartition));
  std::mt19937_64 random(0xA22A615ULL);
  std::uniform_int_distribution<std::int64_t> value_distribution(-1000, 1000);
  for (std::int64_t offset = 0; offset < kRecordsPerPartition; ++offset) {
    for (std::int32_t partition = 0; partition < kPartitionCount; ++partition) {
      input.push_back({partition, offset, value_distribution(random)});
    }
  }
  std::shuffle(input.begin(), input.end(), random);

  // Kafka preserves order per partition. Random cross-partition input is
  // normalized to each partition's source order before enqueueing.
  std::map<std::int32_t, std::vector<Record>> partition_input;
  for (const auto &record : input)
    partition_input[record.partition].push_back(record);
  for (auto &[partition, records] : partition_input) {
    static_cast<void>(partition);
    std::sort(records.begin(), records.end(),
              [](const auto &left, const auto &right) {
                return left.offset < right.offset;
              });
  }
  std::map<std::int32_t,
           std::vector<std::pair<std::int64_t, std::int64_t>>>
      reference;
  for (const auto &[partition, records] : partition_input) {
    std::int64_t sum = 0;
    for (const auto &record : records) {
      sum += record.value;
      reference[partition].emplace_back(record.offset, sum);
    }
  }
  const auto interleaved = interleave_partition_records(partition_input, random);

  std::mutex outputs_mutex;
  std::map<std::int32_t, std::vector<std::pair<std::int64_t, std::int64_t>>>
      outputs;
  std::array<std::thread, 3> workers;
  for (std::size_t worker = 0; worker < workers.size(); ++worker) {
    workers[worker] = std::thread([&, worker] {
      std::map<std::int32_t, std::int64_t> worker_sums;
      while (auto record = dispatcher.queue(worker).wait_pop()) {
        auto &sum = worker_sums[record->partition];
        sum += record->value;
        std::lock_guard lock(outputs_mutex);
        outputs[record->partition].emplace_back(record->offset, sum);
      }
    });
  }

  std::vector<PauseEvent> ignored_events;
  std::size_t sent = 0U;
  for (const auto &record : interleaved) {
    auto pending_record = record;
    while (!dispatcher.dispatch(record.partition, std::move(pending_record),
                                record_pause, &ignored_events)) {
      dispatcher.drain_pending(record_pause, &ignored_events);
      std::this_thread::sleep_for(1ms);
    }
    ++sent;
    dispatcher.drain_pending(record_pause, &ignored_events);
  }
  ASSERT_EQ(sent, input.size());
  while (dispatcher.pending_count() != 0U) {
    dispatcher.drain_pending(record_pause, &ignored_events);
    std::this_thread::sleep_for(1ms);
  }
  dispatcher.close();
  for (auto &worker : workers)
    worker.join();
  EXPECT_EQ(outputs, reference);
}

TEST(ConcurrentDispatchTest,
     RandomizedPartitionedBarOutputsMatchSingleThreadedAggregation) {
  constexpr std::int32_t kPartitionCount = 6;
  constexpr std::int64_t kRecordsPerPartition = 160;
  constexpr std::uint64_t kStartTimeMs = 1'700'000'000'000U;
  const std::array<std::string, 6> symbols{
      "XLK", "XLF", "XLE", "XLI", "XLP", "XLV"};
  std::mt19937_64 random(0x20261206ULL);
  std::uniform_int_distribution<int> price_distribution(80, 240);
  std::uniform_int_distribution<int> volume_distribution(1, 100);
  std::uniform_int_distribution<std::uint64_t> jitter_distribution(0U, 999U);
  std::vector<AggregationRecord> shuffled;
  shuffled.reserve(static_cast<std::size_t>(kPartitionCount * kRecordsPerPartition));
  for (std::int32_t partition = 0; partition < kPartitionCount; ++partition) {
    for (std::int64_t offset = 0; offset < kRecordsPerPartition; ++offset) {
      const auto symbol = symbols[static_cast<std::size_t>(partition)];
      const auto event_time = kStartTimeMs +
          static_cast<std::uint64_t>(offset) * 5'000U + jitter_distribution(random);
      arrakis::market::NormalizedTrade trade;
      trade.event_id = "event-" + std::to_string(partition) + "-" +
                       std::to_string(offset);
      trade.source_occurrence_id = trade.event_id;
      trade.source = "synthetic";
      trade.symbol = symbol;
      trade.price = static_cast<double>(price_distribution(random)) / 10.0;
      trade.volume = static_cast<double>(volume_distribution(random));
      trade.source_timestamp_unix_ms = event_time;
      trade.received_timestamp_unix_ms = event_time + 3U;
      shuffled.push_back(
          {partition, offset, symbol, std::move(trade)});
    }
  }
  std::shuffle(shuffled.begin(), shuffled.end(), random);
  std::map<std::int32_t, std::vector<AggregationRecord>> by_partition;
  for (const auto &record : shuffled)
    by_partition[record.partition].push_back(record);
  for (auto &[partition, records] : by_partition) {
    static_cast<void>(partition);
    std::sort(records.begin(), records.end(),
              [](const auto &left, const auto &right) {
                return left.offset < right.offset;
              });
  }
  const auto interleaved = interleave_partition_records(by_partition, random);

  BarOutputs reference;
  for (const auto &[partition, records] : by_partition) {
    arrakis::bar_aggregator::BarAggregator aggregator(
        60, 0, 30, std::chrono::seconds(1));
    std::uint64_t maximum_event_time_ms{};
    std::vector<std::string> &partition_outputs = reference[partition];
    for (const auto &record : records) {
      static_cast<void>(aggregator.onTrade(record.trade, record.offset));
      maximum_event_time_ms =
          std::max(maximum_event_time_ms, record.trade.source_timestamp_unix_ms);
    }
    finalize_partition(aggregator, records.front().symbol,
                       maximum_event_time_ms, partition_outputs);
  }

  struct WorkerPartitionState {
    std::unique_ptr<arrakis::bar_aggregator::BarAggregator> aggregator;
    std::string symbol;
    std::uint64_t maximum_event_time_ms{};
    std::vector<AggregationRecord> buffered;
  };
  for (const auto worker_count : {2U, 3U, 6U}) {
    for (const bool batch_mode : {false, true}) {
      arrakis::bar_aggregator::PartitionWorkerPool workers(worker_count,
                                                           4096U, 1U);
      std::vector<std::map<std::int32_t, WorkerPartitionState>> worker_state(
          worker_count);
      const auto apply_record = [&](const std::size_t worker,
                                    const AggregationRecord& record) {
        auto& state = worker_state[worker][record.partition];
        if (!state.aggregator) {
          state.aggregator =
              std::make_unique<arrakis::bar_aggregator::BarAggregator>(
                  60, 0, 30, std::chrono::seconds(1));
          state.symbol = record.symbol;
        }
        static_cast<void>(state.aggregator->onTrade(record.trade,
                                                    record.offset));
        state.maximum_event_time_ms = std::max(
            state.maximum_event_time_ms,
            record.trade.source_timestamp_unix_ms);
      };

      for (const auto& record : interleaved) {
        const auto worker = static_cast<std::size_t>(record.partition) %
                            worker_count;
        ASSERT_TRUE(workers.dispatch(record.partition,
            [&, worker, record, batch_mode] {
              if (!batch_mode) {
                apply_record(worker, record);
                return;
              }
              auto& batch = worker_state[worker][record.partition].buffered;
              batch.push_back(record);
              if (batch.size() == 32U) {
                for (const auto& item : batch)
                  apply_record(worker, item);
                batch.clear();
              }
            }));
      }
      if (batch_mode)
        for (std::int32_t partition = 0; partition < kPartitionCount;
             ++partition) {
          const auto worker = static_cast<std::size_t>(partition) %
                              worker_count;
          ASSERT_TRUE(workers.dispatch(partition, [&, partition, worker] {
            auto& batch = worker_state[worker][partition].buffered;
            for (const auto& item : batch)
              apply_record(worker, item);
            batch.clear();
          }));
        }
      workers.shutdown();

      BarOutputs concurrent;
      for (auto& worker_partitions : worker_state) {
        for (auto& [partition, state] : worker_partitions) {
          finalize_partition(*state.aggregator, state.symbol,
                             state.maximum_event_time_ms,
                             concurrent[partition]);
        }
      }
      EXPECT_EQ(concurrent, reference)
          << "workers=" << worker_count << " batch_mode=" << batch_mode;
    }
  }
}

TEST(ConcurrentDispatchTest, RebalanceQuiescesAcceptedWorkBeforeReturning) {
  arrakis::bar_aggregator::PartitionQuiescence quiescence;
  ASSERT_TRUE(quiescence.admit(2));
  std::promise<void> release_work;
  auto released = release_work.get_future();
  std::atomic<std::uint64_t> committer_pumps{};
  auto revoke = std::async(std::launch::async, [&] {
    quiescence.quiesce({2}, [&] {
      committer_pumps.fetch_add(1U, std::memory_order_relaxed);
    });
    return true;
  });

  bool revoke_visible = false;
  for (int attempt = 0; attempt < 100 && !revoke_visible; ++attempt) {
    if (!quiescence.admit(2)) {
      revoke_visible = true;
    } else {
      quiescence.complete(2);
      std::this_thread::sleep_for(1ms);
    }
  }
  ASSERT_TRUE(revoke_visible);
  EXPECT_EQ(revoke.wait_for(1ms), std::future_status::timeout);
  release_work.set_value();
  released.wait();
  quiescence.complete(2);
  EXPECT_TRUE(revoke.get());
  EXPECT_GT(committer_pumps.load(std::memory_order_relaxed), 0U);
  EXPECT_FALSE(quiescence.admit(2));
  quiescence.assign({2});
  EXPECT_TRUE(quiescence.admit(2));
  quiescence.complete(2);
}

} // namespace
