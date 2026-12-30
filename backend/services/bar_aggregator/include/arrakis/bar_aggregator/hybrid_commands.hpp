#pragma once

#include "arrakis/streaming/kafka.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace arrakis::bar_aggregator {

// Captured by the consumer-owning thread and passed read-only to partition
// processing. Kafka group metadata is move-only, so shared ownership lets a
// commit request retain the exact metadata captured for its input record.
struct HybridAssignmentSnapshot final {
  std::uint64_t assignment_epoch{};
  std::vector<std::int32_t> assigned_partitions;
  std::shared_ptr<const streaming::KafkaConsumerGroupMetadata> group_metadata;

  [[nodiscard]] bool owns(const std::int32_t partition) const {
    return std::find(assigned_partitions.begin(), assigned_partitions.end(),
                     partition) != assigned_partitions.end();
  }
};

// Refreshes the poll-thread snapshot only when librdkafka reports a new
// assignment epoch or the assigned partition set changed. Keeping the same
// shared metadata object for an epoch ensures every record dispatched under
// that assignment commits with the group metadata captured for that epoch.
template <typename MetadataCapture>
void refresh_hybrid_assignment_snapshot(HybridAssignmentSnapshot &snapshot,
                                        const std::uint64_t assignment_epoch,
                                        std::vector<std::int32_t> assigned,
                                        MetadataCapture &&capture_metadata) {
  std::sort(assigned.begin(), assigned.end());
  assigned.erase(std::unique(assigned.begin(), assigned.end()), assigned.end());
  if (snapshot.assignment_epoch == assignment_epoch &&
      snapshot.assigned_partitions == assigned &&
      (assigned.empty() || snapshot.group_metadata))
    return;

  snapshot.assignment_epoch = assignment_epoch;
  snapshot.assigned_partitions = std::move(assigned);
  snapshot.group_metadata.reset();
  if (!snapshot.assigned_partitions.empty())
    snapshot.group_metadata = std::make_shared<
        const streaming::KafkaConsumerGroupMetadata>(
        std::invoke(std::forward<MetadataCapture>(capture_metadata)));
}

struct SeekTo final {
  std::int32_t partition{};
  std::int64_t offset{};
};

struct Rewind final {
  std::int32_t partition{};
  std::int64_t offset{};
};

struct CommitRequest final {
  std::int32_t partition{};
  std::int64_t next_offset{};
  std::string trace_id;
  bool completes_batch{};
};

using HybridConsumerCommand = std::variant<SeekTo, Rewind, CommitRequest>;

template <typename Record, typename PartitionState, typename Processor>
[[nodiscard]] auto process_hybrid_partition_record(
    const Record &record, const HybridAssignmentSnapshot &snapshot,
    PartitionState &state, Processor &&processor)
    -> std::invoke_result_t<Processor, const Record &,
                            const HybridAssignmentSnapshot &, PartitionState &> {
  if (record.partition < 0 || !snapshot.owns(record.partition))
    throw std::runtime_error(
        "hybrid record is not covered by its poll-thread assignment snapshot");
  if (state.assignment_epoch != snapshot.assignment_epoch)
    throw std::runtime_error(
        "hybrid partition state does not match its assignment snapshot");
  return std::invoke(std::forward<Processor>(processor), record, snapshot,
                     state);
}

// Commands are applied only by the poll-thread executor. Rewind remains a
// distinct command so abort recovery is observable and testable separately
// from a stale-record seek.
template <typename Consumer, typename CommitHandler>
void execute_hybrid_consumer_commands(
    Consumer &consumer, const std::string &topic,
    const std::vector<HybridConsumerCommand> &commands,
    CommitHandler &&commit_handler) {
  for (const auto &command : commands) {
    std::visit(
        [&](const auto &operation) {
          using Operation = std::decay_t<decltype(operation)>;
          if constexpr (std::is_same_v<Operation, SeekTo>) {
            consumer.seek(topic, operation.partition, operation.offset);
          } else if constexpr (std::is_same_v<Operation, Rewind>) {
            consumer.seek(topic, operation.partition, operation.offset);
          } else {
            std::invoke(commit_handler, operation);
          }
        },
        command);
  }
}

} // namespace arrakis::bar_aggregator
