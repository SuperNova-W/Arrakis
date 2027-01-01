#pragma once

#include "arrakis/market/normalization.hpp"
#include "arrakis/bar_aggregator/aggregation.hpp"

#include <span>
#include <cstdint>
#include <vector>

namespace arrakis::streaming {

[[nodiscard]] std::vector<std::byte> serialize_trade(const market::NormalizedTrade& trade);
[[nodiscard]] market::NormalizedTrade deserialize_trade(std::span<const std::byte> bytes);
[[nodiscard]] std::vector<std::byte> serialize_bar(const bar_aggregator::MarketBar& bar);
[[nodiscard]] bar_aggregator::MarketBar deserialize_bar(std::span<const std::byte> bytes);
[[nodiscard]] std::vector<std::byte> serialize_late_trade(
    const market::NormalizedTrade& trade, std::string_view reason,
    std::string_view source_topic, std::int32_t source_partition,
    std::int64_t source_offset, std::string_view source_key,
    std::span<const std::byte> original_payload,
    std::int64_t finalized_window_start_ms, std::int64_t finalized_window_end_ms,
    std::int64_t watermark_ms);
// True when two serialized LateTradeEvents describe the same late source record.
// The production time and watermark are ignored because a replay changes them;
// any other difference, or an unreadable payload, is a mismatch.
[[nodiscard]] bool same_late_trade(std::span<const std::byte> left, std::span<const std::byte> right);
[[nodiscard]] std::vector<std::byte> serialize_dead_letter(std::string_view service, std::span<const std::byte> original,
                                                            std::string_view code, std::string_view description,
                                                            std::int64_t received_time_ms,
                                                            std::string_view source_topic = {},
                                                            std::int32_t source_partition = -1,
                                                            std::int64_t source_offset = -1,
                                                            std::string_view source_key = {});

}  // namespace arrakis::streaming
