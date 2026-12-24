#pragma once

#include "arrakis/market/finnhub_message.hpp"

#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace arrakis::market {

struct NormalizedTrade {
    std::string event_id;
    std::string source;
    std::string symbol;
    double price{};
    double volume{};
    std::uint64_t source_timestamp_unix_ms{};
    std::vector<std::string> conditions;
    std::string correlation_id;
    std::uint64_t received_timestamp_unix_ms{};
    std::string source_occurrence_id;
    std::string legacy_content_event_id;
    std::string load_source;
    double replay_factor{1.0};
    std::uint64_t capture_receive_timestamp_unix_ms{};
    std::uint64_t replay_started_at_unix_ms{};
    std::int64_t replay_offset_ns{};
    std::uint64_t source_receive_monotonic_ns{};
    std::string source_clock_domain;
};

[[nodiscard]] NormalizedTrade normalize_trade(const TradeEvent& trade, std::string_view source, std::size_t sequence = 0);
[[nodiscard]] std::string finnhub_trade_occurrence_id(
    std::string_view capture_session_id, std::uint64_t record_index,
    std::uint64_t frame_index, std::size_t trade_index);
[[nodiscard]] std::string finnhub_receive_clock_domain(std::string_view source_session_id);
[[nodiscard]] std::vector<NormalizedTrade> normalize_finnhub_frame(
    std::string_view raw_frame, std::string_view source, std::string_view capture_session_id,
    std::uint64_t record_index, std::uint64_t frame_index,
    std::uint64_t received_timestamp_unix_ms,
    std::uint64_t source_receive_monotonic_ns = 0,
    std::string_view source_clock_domain = {});
[[nodiscard]] std::string semantic_trade_sha256(const NormalizedTrade& trade);

}  // namespace arrakis::market
