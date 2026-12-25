#pragma once

#include "arrakis/streaming/kafka.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace arrakis::streaming {

struct OffsetCommitPosition {
    std::int32_t partition{};
    std::int64_t next_offset{};
};

// Holds a partition's commit frontier behind work that is not durable yet.
// Logical keys (for example, symbol/minute bars) can hold several offsets and
// are released only after their output has been persisted.
class OffsetCommitFrontier {
public:
    explicit OffsetCommitFrontier(std::size_t maximum_held_keys = 1024)
        : maximum_held_keys_(maximum_held_keys) {
        if (maximum_held_keys_ == 0) {
            throw std::invalid_argument("maximum held Kafka work keys must be positive");
        }
    }

    // After a group rejoin the broker resumes from the position read at assignment.
    // Work released between that read and the first fetch can commit a later
    // position, so finished records arrive again. True only for offsets this
    // process delivered and then committed; callers must skip those records.
    [[nodiscard]] bool already_committed(const KafkaRecord& record) const {
        const auto state = partitions_.find(record.partition);
        return state != partitions_.end() && record.offset >= state->second.first_delivered_offset &&
               record.offset < state->second.committed_next_offset;
    }

    void observe(const KafkaRecord& record) {
        if (record.partition < 0) {
            throw std::invalid_argument("invalid Kafka record offset");
        }
        static_cast<void>(checked_next_offset(record.offset));
        auto [it, inserted] = partitions_.try_emplace(
            record.partition, PartitionState{record.offset, record.offset, record.offset});
        if (!inserted) {
            if (record.offset < it->second.committed_next_offset) {
                throw std::invalid_argument("Kafka replay moved behind the committed position");
            }
            // A rebalance may replay from the last committed position while the
            // process still has later, already-processed records in memory.
            it->second.latest_delivered_offset = std::max(
                it->second.latest_delivered_offset, record.offset);
        }
    }

    void hold(std::string_view key, std::int32_t partition, std::int64_t offset) {
        const auto partition_state = partitions_.find(partition);
        if (key.empty() || partition < 0 || offset < 0 || partition_state == partitions_.end() ||
            offset > partition_state->second.latest_delivered_offset) {
            throw std::invalid_argument("invalid held Kafka offset");
        }
        const auto key_string = std::string(key);
        auto existing = held_offsets_.find(key_string);
        if (existing == held_offsets_.end()) {
            if (held_offsets_.size() >= maximum_held_keys_) {
                throw std::runtime_error("Kafka pending-work limit reached; stopping for replay");
            }
            existing = held_offsets_.try_emplace(key_string).first;
        }
        auto& offsets = existing->second;
        const auto [it, inserted] = offsets.try_emplace(partition, offset);
        if (!inserted) it->second = std::min(it->second, offset);
    }

    void release(std::string_view key) {
        held_offsets_.erase(std::string(key));
    }

    [[nodiscard]] std::size_t held_key_count() const noexcept { return held_offsets_.size(); }
    [[nodiscard]] std::size_t maximum_held_keys() const noexcept { return maximum_held_keys_; }

    [[nodiscard]] std::vector<OffsetCommitPosition> ready() const {
        std::vector<OffsetCommitPosition> positions;
        for (const auto& [partition, state] : partitions_) {
            auto safe_next_offset = state.latest_delivered_offset + 1;
            for (const auto& [key, offsets] : held_offsets_) {
                static_cast<void>(key);
                const auto held = offsets.find(partition);
                if (held != offsets.end()) safe_next_offset = std::min(safe_next_offset, held->second);
            }
            if (safe_next_offset > state.committed_next_offset) {
                positions.push_back({partition, safe_next_offset});
            }
        }
        return positions;
    }

    void mark_committed(const OffsetCommitPosition& position) {
        const auto state = partitions_.find(position.partition);
        if (state == partitions_.end() || position.next_offset <= state->second.committed_next_offset) {
            throw std::invalid_argument("Kafka commit position is stale or unknown");
        }
        const auto safe = ready();
        const auto allowed = std::find_if(safe.begin(), safe.end(), [&](const auto& candidate) {
            return candidate.partition == position.partition && candidate.next_offset == position.next_offset;
        });
        if (allowed == safe.end()) throw std::invalid_argument("Kafka commit would pass held work");
        state->second.committed_next_offset = position.next_offset;
    }

private:
    struct PartitionState {
        std::int64_t latest_delivered_offset{};
        std::int64_t committed_next_offset{};
        std::int64_t first_delivered_offset{};
    };

    std::map<std::int32_t, PartitionState> partitions_;
    std::unordered_map<std::string, std::map<std::int32_t, std::int64_t>> held_offsets_;
    std::size_t maximum_held_keys_;
};

}  // namespace arrakis::streaming
