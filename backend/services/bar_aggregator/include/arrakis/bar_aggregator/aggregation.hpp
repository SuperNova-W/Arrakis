#pragma once

#include "arrakis/market/normalization.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace arrakis::bar_aggregator {

struct TradeEventId {
    std::string event_id;
    std::uint64_t event_time_ms{};
    std::string semantic_payload_sha256;
    std::uint64_t received_time_ms{};
    std::int64_t source_offset{-1};
    friend bool operator==(const TradeEventId&, const TradeEventId&) = default;
};

struct MarketBar {
    std::string event_id;
    std::string symbol;
    std::string interval;
    std::chrono::sys_time<std::chrono::milliseconds> bar_start;
    std::chrono::sys_time<std::chrono::milliseconds> bar_end;
    double open{};
    double high{};
    double low{};
    double close{};
    double volume{};
    std::uint64_t trade_count{};
    std::chrono::sys_time<std::chrono::milliseconds> first_trade_time;
    std::chrono::sys_time<std::chrono::milliseconds> last_trade_time;
    bool finalized{};
    std::vector<TradeEventId> trade_event_ids{};
    std::uint64_t source_min_received_timestamp_unix_ms{};
    std::uint64_t source_max_received_timestamp_unix_ms{};
};

struct DeduplicationEntry {
    std::string symbol;
    std::string event_id;
    std::uint64_t event_time_ms{};
    std::string semantic_payload_sha256;
};

struct LateTrade {
    market::NormalizedTrade trade;
    std::string reason;
};

struct BarAggregatorBarState {
    std::string symbol;
    std::string interval;
    std::uint64_t bar_start_ms{};
    double open{};
    double high{};
    double low{};
    double close{};
    double volume{};
    std::uint64_t trade_count{};
    std::uint64_t first_trade_time_ms{};
    std::uint64_t last_trade_time_ms{};
    bool finalized{};
    std::vector<TradeEventId> trade_event_ids;
    std::uint64_t source_min_received_timestamp_unix_ms{};
    std::uint64_t source_max_received_timestamp_unix_ms{};
};

struct BarAggregatorSymbolState {
    std::string symbol;
    std::uint64_t maximum_event_time_ms{};
    std::uint64_t watermark_ms{};
};

struct BarAggregatorSnapshot {
    std::uint32_t version{1};
    std::int64_t bar_interval_seconds{};
    std::int64_t allowed_lateness_seconds{};
    std::size_t deduplication_window_minutes{};
    std::int64_t clock_tick_ms{};
    std::size_t maximum_deduplication_entries{};
    std::uint64_t watermark_ms{};
    std::vector<BarAggregatorSymbolState> symbols;
    std::vector<DeduplicationEntry> deduplication_entries;
    std::vector<BarAggregatorBarState> active_minute_bars;
    std::vector<BarAggregatorBarState> active_five_minute_bars;
    std::vector<MarketBar> completed_five_minute_bars;
    std::vector<LateTrade> pending_late_trades;
};

class DeduplicationIdentityConflict final : public std::runtime_error {
public:
    DeduplicationIdentityConflict()
        : std::runtime_error("trade occurrence ID was reused with a conflicting semantic payload") {}
};

class DeduplicationCapacityExceeded final : public std::runtime_error {
public:
    DeduplicationCapacityExceeded()
        : std::runtime_error("trade deduplication cache reached its configured capacity") {}
};

class BarAggregator {
public:
    BarAggregator(std::int64_t bar_interval_seconds,
                  std::int64_t allowed_lateness_seconds,
                  std::size_t deduplication_window_minutes,
                  std::chrono::milliseconds clock_tick,
                  std::size_t maximum_deduplication_entries = 1000000,
                  bool retain_deduplication_cache = true);

    [[nodiscard]] std::vector<MarketBar> onTrade(const market::NormalizedTrade& trade,
                                                  std::int64_t source_offset = -1);
    [[nodiscard]] std::vector<MarketBar> advanceWatermark(std::uint64_t watermark_timestamp_ms);
    [[nodiscard]] std::vector<MarketBar> advanceWatermarkForSymbol(
        std::string_view symbol, std::uint64_t watermark_timestamp_ms);
    [[nodiscard]] std::vector<MarketBar> drainCompletedFiveMinuteBars();
    [[nodiscard]] std::vector<LateTrade> drainLateTrades();
    void restoreDeduplicationEntries(const std::vector<DeduplicationEntry>& entries);
    void restoreCompletedMinuteBar(const MarketBar& bar);
    void restoreSymbolState(const BarAggregatorSymbolState& state);
    [[nodiscard]] BarAggregatorSnapshot snapshot() const;
    void restoreSnapshot(const BarAggregatorSnapshot& snapshot);
    [[nodiscard]] std::uint64_t maximumEventTimeForSymbol(std::string_view symbol) const noexcept;
    [[nodiscard]] std::uint64_t watermarkForSymbol(std::string_view symbol) const noexcept;
    [[nodiscard]] std::size_t duplicate_count() const noexcept { return duplicate_count_; }
    [[nodiscard]] std::size_t late_count() const noexcept { return late_count_; }
    [[nodiscard]] std::size_t deduplication_cache_size() const noexcept { return dedup_cache_.size(); }

private:
    struct BarState {
        std::string symbol;
        std::string interval;
        std::uint64_t bar_start_ms{};
        double open{};
        double high{};
        double low{};
        double close{};
        double volume{};
        std::uint64_t trade_count{};
        std::uint64_t first_trade_time_ms{};
        std::uint64_t last_trade_time_ms{};
        bool finalized{};
        std::vector<TradeEventId> trade_event_ids{};
        std::uint64_t source_min_received_timestamp_unix_ms{};
        std::uint64_t source_max_received_timestamp_unix_ms{};
    };
    [[nodiscard]] std::chrono::sys_time<std::chrono::milliseconds> floorMinute(std::uint64_t timestamp_ms) const;
    [[nodiscard]] std::string buildBarId(const std::string& symbol, std::uint64_t bar_start_ms) const;
    [[nodiscard]] MarketBar finalizeBar(const BarState& state) const;
    void addCompletedMinuteToFiveMinute(const MarketBar& bar);
    [[nodiscard]] std::vector<MarketBar> finalizeFiveMinuteBars();
    void prune_deduplication_cache(std::string_view symbol, std::uint64_t timestamp_ms);

    const std::int64_t bar_interval_seconds_;
    const std::int64_t allowed_lateness_seconds_;
    const std::size_t deduplication_window_minutes_;
    const std::chrono::milliseconds clock_tick_;
    const std::size_t maximum_deduplication_entries_;
    const bool retain_deduplication_cache_;
    std::unordered_map<std::string, BarState> active_bars_;
    struct DedupState {
        std::string symbol;
        std::uint64_t event_time_ms{};
        std::string semantic_payload_sha256;
    };
    std::unordered_map<std::string, DedupState> dedup_cache_;
    std::unordered_map<std::string, std::multimap<std::uint64_t, std::string>> dedup_by_symbol_time_;
    std::uint64_t watermark_ms_{};
    std::unordered_map<std::string, std::uint64_t> symbol_watermarks_;
    std::unordered_map<std::string, std::uint64_t> maximum_event_time_ms_;
    std::unordered_map<std::string, BarState> active_five_minute_bars_;
    std::vector<MarketBar> completed_five_minute_bars_;
    std::size_t duplicate_count_{};
    std::size_t late_count_{};
    std::vector<LateTrade> late_trades_;
};

}  // namespace arrakis::bar_aggregator
