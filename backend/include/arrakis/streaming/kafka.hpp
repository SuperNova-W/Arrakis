#pragma once

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <memory>
#include <map>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>
#include <functional>
#include "arrakis/streaming/transaction_recovery.hpp"

namespace arrakis::streaming {

class KafkaConsumer;

class KafkaConsumerGroupMetadata final {
public:
    KafkaConsumerGroupMetadata();
    ~KafkaConsumerGroupMetadata();
    KafkaConsumerGroupMetadata(const KafkaConsumerGroupMetadata&) = delete;
    KafkaConsumerGroupMetadata& operator=(const KafkaConsumerGroupMetadata&) = delete;
    KafkaConsumerGroupMetadata(KafkaConsumerGroupMetadata&&) noexcept;
    KafkaConsumerGroupMetadata& operator=(KafkaConsumerGroupMetadata&&) noexcept;

private:
    struct Impl;
    explicit KafkaConsumerGroupMetadata(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend class KafkaConsumer;
    friend class KafkaProducer;
};

[[nodiscard]] inline std::int64_t checked_next_offset(std::int64_t record_offset) {
    if (record_offset < 0 || record_offset == std::numeric_limits<std::int64_t>::max()) {
        throw std::invalid_argument("invalid Kafka record offset");
    }
    return record_offset + 1;
}

struct KafkaRecord {
    std::string topic;
    std::string key;
    std::vector<std::byte> payload;
    std::int32_t partition{};
    std::int64_t offset{};
};

struct KafkaConsumerLag {
    std::uint64_t messages{};
    std::uint32_t partitions{};
    std::uint32_t assigned_partitions{};
    std::map<std::int32_t, std::uint64_t> by_partition;
};

struct KafkaOffset final {
    std::string topic;
    std::int32_t partition{};
    std::int64_t next_offset{};
};

struct KafkaOffsetState final {
    bool has_committed_offset{};
    std::int64_t committed_offset{};
    std::int64_t retained_low_offset{};
    std::int64_t retained_high_offset{};
};

class KafkaProducer {
public:
    explicit KafkaProducer(std::string_view brokers, std::string_view client_id,
                           std::string_view transactional_id = {});
    ~KafkaProducer();
    KafkaProducer(const KafkaProducer&) = delete;
    KafkaProducer& operator=(const KafkaProducer&) = delete;

    void publish(std::string_view topic, std::string_view key, std::span<const std::byte> payload);
    // Observer runs when poll_events/flush serves the delivery report, which may
    // occur after the broker's actual ack. Never infer broker-only latency from it.
    void publish_observed(std::string_view topic, std::string_view key, std::span<const std::byte> payload,
                          std::function<void(bool)> observer);
    void ensure_topic(std::string_view topic, int partitions = 6, int replication_factor = -1);
    void poll_events(std::chrono::milliseconds timeout);
    void flush(std::chrono::milliseconds timeout);
    [[nodiscard]] bool transactional() const noexcept;
    void begin_transaction();
    void send_offsets_to_transaction(const KafkaConsumer& consumer,
                                     const std::vector<KafkaOffset>& offsets,
                                     std::chrono::milliseconds timeout);
    void send_offsets_to_transaction(const KafkaConsumerGroupMetadata& metadata,
                                     const std::vector<KafkaOffset>& offsets,
                                     std::chrono::milliseconds timeout);
    void commit_transaction(std::chrono::milliseconds timeout);
    void abort_transaction(std::chrono::milliseconds timeout);
    [[nodiscard]] bool usable() const noexcept;
    [[nodiscard]] std::uint64_t delivery_failures() const noexcept;
    [[nodiscard]] std::uint64_t delivery_observer_errors() const noexcept;
    [[nodiscard]] std::uint64_t queue_full_retries() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class KafkaConsumer {
public:
    KafkaConsumer(std::string_view brokers, std::string_view group, std::string_view topic,
                  bool read_committed = true);
    ~KafkaConsumer();
    KafkaConsumer(const KafkaConsumer&) = delete;
    KafkaConsumer& operator=(const KafkaConsumer&) = delete;

    [[nodiscard]] std::optional<KafkaRecord> poll(std::chrono::milliseconds timeout);
    bool commit(const KafkaRecord& record);
    bool commit_position(std::string_view topic, std::int32_t partition, std::int64_t next_offset);
    [[nodiscard]] KafkaOffsetState offset_state(std::string_view topic, std::int32_t partition) const;
    [[nodiscard]] std::int32_t topic_partition_count(std::string_view topic) const;
    void seek(std::string_view topic, std::int32_t partition, std::int64_t offset);
    [[nodiscard]] bool assigned() const noexcept;
    [[nodiscard]] std::vector<std::int32_t> assigned_partitions() const;
    [[nodiscard]] std::uint64_t assignment_epoch() const noexcept;
    // These consumer-control methods must be called by the thread that polls.
    [[nodiscard]] bool pause_partition(std::string_view topic,
                                       std::int32_t partition);
    [[nodiscard]] bool resume_partition(std::string_view topic,
                                        std::int32_t partition);
    [[nodiscard]] KafkaConsumerGroupMetadata capture_group_metadata() const;
    [[nodiscard]] std::uint64_t transient_errors() const noexcept;
    [[nodiscard]] std::uint64_t commit_deferrals() const noexcept;
    // Estimates lag from committed offsets and the consumer's cached broker
    // high watermarks for currently assigned partitions. Returns no value
    // until at least one partition has both values; partitions without a
    // usable cached watermark are excluded and counted separately.
    [[nodiscard]] std::optional<KafkaConsumerLag> estimated_lag();

private:
    friend class KafkaProducer;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace arrakis::streaming
