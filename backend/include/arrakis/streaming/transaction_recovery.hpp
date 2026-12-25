#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace arrakis::streaming {

struct KafkaTransactionErrorFlags final {
    bool retriable{};
    bool abort_required{};
    bool fatal{};
};

enum class KafkaTransactionRecoveryAction {
    retry,
    abort_and_rewind,
    fail_closed,
};

[[nodiscard]] constexpr KafkaTransactionRecoveryAction classify_kafka_transaction_error(
    const KafkaTransactionErrorFlags flags) noexcept {
    if (flags.fatal) return KafkaTransactionRecoveryAction::fail_closed;
    if (flags.abort_required) return KafkaTransactionRecoveryAction::abort_and_rewind;
    if (flags.retriable) return KafkaTransactionRecoveryAction::retry;
    return KafkaTransactionRecoveryAction::fail_closed;
}

class KafkaTransactionException final : public std::runtime_error {
public:
    KafkaTransactionException(std::string message, const KafkaTransactionErrorFlags flags)
        : std::runtime_error(std::move(message)), flags_(flags),
          action_(classify_kafka_transaction_error(flags)) {}

    [[nodiscard]] KafkaTransactionErrorFlags flags() const noexcept { return flags_; }
    [[nodiscard]] KafkaTransactionRecoveryAction action() const noexcept { return action_; }

private:
    KafkaTransactionErrorFlags flags_;
    KafkaTransactionRecoveryAction action_;
};

struct KafkaAbortRewindPlan final {
    std::int64_t rewind_offset{};
    std::int64_t reconciliation_offset{};
};

// On an abortable transaction failure PostgreSQL can already be ahead. Rewind
// to Kafka's last committed position, then replay the durable PostgreSQL
// outbox/checkpoint to reconciliation_offset before reading new input.
[[nodiscard]] inline KafkaAbortRewindPlan plan_kafka_abort_rewind(
    const bool has_committed_offset, const std::int64_t committed_offset,
    const std::int64_t initial_offset, const std::int64_t postgres_checkpoint_offset) {
    if (committed_offset < 0 || initial_offset < 0 || postgres_checkpoint_offset < 0)
        throw std::invalid_argument("Kafka abort rewind offsets must be non-negative");
    const auto rewind_offset = has_committed_offset ? committed_offset : initial_offset;
    if (postgres_checkpoint_offset < rewind_offset)
        throw std::invalid_argument("PostgreSQL checkpoint trails Kafka committed offset during abort recovery");
    return {rewind_offset, postgres_checkpoint_offset};
}

}  // namespace arrakis::streaming
