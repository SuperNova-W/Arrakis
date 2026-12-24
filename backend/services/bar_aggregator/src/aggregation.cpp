#include "arrakis/bar_aggregator/aggregation.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <stdexcept>

namespace arrakis::bar_aggregator {
namespace {
std::chrono::sys_time<std::chrono::milliseconds> timestamp(std::uint64_t value) {
    return std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{value}};
}
std::string bar_key(std::string_view symbol, std::uint64_t start) {
    return std::string(symbol) + ":" + std::to_string(start);
}
std::uint64_t interval_ms(std::string_view interval) {
    return interval == "5m" ? 300000U : 60000U;
}
template <typename State>
BarAggregatorBarState export_bar_state(const State& state) {
    return {state.symbol, state.interval, state.bar_start_ms, state.open, state.high, state.low,
        state.close, state.volume, state.trade_count, state.first_trade_time_ms,
        state.last_trade_time_ms, state.finalized, state.trade_event_ids,
        state.source_min_received_timestamp_unix_ms, state.source_max_received_timestamp_unix_ms};
}
}

BarAggregator::BarAggregator(std::int64_t interval_seconds, std::int64_t allowed_lateness_seconds,
                             std::size_t deduplication_window_minutes, std::chrono::milliseconds clock_tick,
                             std::size_t maximum_deduplication_entries,
                             const bool retain_deduplication_cache)
    : bar_interval_seconds_(interval_seconds), allowed_lateness_seconds_(allowed_lateness_seconds),
      deduplication_window_minutes_(deduplication_window_minutes), clock_tick_(clock_tick),
      maximum_deduplication_entries_(maximum_deduplication_entries),
      retain_deduplication_cache_(retain_deduplication_cache) {
    if (bar_interval_seconds_ != 60 || allowed_lateness_seconds_ < 0 ||
        bar_interval_seconds_ > std::numeric_limits<std::int64_t>::max() / 1000 ||
        deduplication_window_minutes_ == 0 || clock_tick_.count() <= 0 ||
        deduplication_window_minutes_ > std::numeric_limits<std::uint64_t>::max() / 60000U ||
        (retain_deduplication_cache_ && maximum_deduplication_entries_ == 0)) {
        throw std::invalid_argument("invalid bar aggregator configuration");
    }
}

std::chrono::sys_time<std::chrono::milliseconds> BarAggregator::floorMinute(std::uint64_t value) const {
    const auto interval_ms = static_cast<std::uint64_t>(bar_interval_seconds_) * 1000U;
    return timestamp((value / interval_ms) * interval_ms);
}

std::string BarAggregator::buildBarId(const std::string& symbol, std::uint64_t start) const {
    return symbol + ":1m:" + std::to_string(start);
}

MarketBar BarAggregator::finalizeBar(const BarState& state) const {
    const auto end = state.bar_start_ms + interval_ms(state.interval);
    const auto bar_id = state.symbol + ":" + state.interval + ":" + std::to_string(state.bar_start_ms);
    return MarketBar{bar_id, state.symbol, state.interval,
        timestamp(state.bar_start_ms), timestamp(end), state.open, state.high, state.low, state.close,
        state.volume, state.trade_count, timestamp(state.first_trade_time_ms), timestamp(state.last_trade_time_ms),
        true, state.trade_event_ids, state.source_min_received_timestamp_unix_ms,
        state.source_max_received_timestamp_unix_ms};
}

void BarAggregator::addCompletedMinuteToFiveMinute(const MarketBar& bar) {
    const auto five_start = (static_cast<std::uint64_t>(bar.bar_start.time_since_epoch().count()) / 300000U) * 300000U;
    if (five_start > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - 300000U)
        throw std::overflow_error("five-minute window end exceeds the signed timestamp range");
    const auto key = bar_key(bar.symbol, five_start);
    auto [it, inserted] = active_five_minute_bars_.try_emplace(key, BarState{bar.symbol, "5m", five_start,
        bar.open, bar.high, bar.low, bar.close, bar.volume, bar.trade_count,
        static_cast<std::uint64_t>(bar.first_trade_time.time_since_epoch().count()),
        static_cast<std::uint64_t>(bar.last_trade_time.time_since_epoch().count()), false,
        bar.trade_event_ids, bar.source_min_received_timestamp_unix_ms,
        bar.source_max_received_timestamp_unix_ms});
    if (bar.source_min_received_timestamp_unix_ms > 0 &&
        (it->second.source_min_received_timestamp_unix_ms == 0 ||
         bar.source_min_received_timestamp_unix_ms < it->second.source_min_received_timestamp_unix_ms)) {
        it->second.source_min_received_timestamp_unix_ms = bar.source_min_received_timestamp_unix_ms;
    }
    it->second.source_max_received_timestamp_unix_ms = std::max(
        it->second.source_max_received_timestamp_unix_ms, bar.source_max_received_timestamp_unix_ms);
    if (!inserted) {
        auto& state = it->second;
        if (state.trade_count > std::numeric_limits<std::uint64_t>::max() - bar.trade_count ||
            !std::isfinite(state.volume + bar.volume)) {
            throw std::overflow_error("five-minute aggregate count or volume overflow");
        }
        state.high = std::max(state.high, bar.high);
        state.low = std::min(state.low, bar.low);
        state.volume += bar.volume;
        state.trade_count += bar.trade_count;
        if (static_cast<std::uint64_t>(bar.first_trade_time.time_since_epoch().count()) < state.first_trade_time_ms) {
            state.first_trade_time_ms = static_cast<std::uint64_t>(bar.first_trade_time.time_since_epoch().count());
            state.open = bar.open;
        }
        if (static_cast<std::uint64_t>(bar.last_trade_time.time_since_epoch().count()) > state.last_trade_time_ms) {
            state.last_trade_time_ms = static_cast<std::uint64_t>(bar.last_trade_time.time_since_epoch().count());
            state.close = bar.close;
        }
        state.trade_event_ids.insert(state.trade_event_ids.end(), bar.trade_event_ids.begin(), bar.trade_event_ids.end());
    }
}

std::vector<MarketBar> BarAggregator::finalizeFiveMinuteBars() {
    std::vector<MarketBar> result;
    for (auto it = active_five_minute_bars_.begin(); it != active_five_minute_bars_.end();) {
        const auto end = it->second.bar_start_ms + 300000U;
        const auto symbol_watermark = symbol_watermarks_.find(it->second.symbol);
        if (symbol_watermark != symbol_watermarks_.end() && symbol_watermark->second >= end) {
            result.push_back(finalizeBar(it->second));
            it = active_five_minute_bars_.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(result.begin(), result.end(), [](const MarketBar& left, const MarketBar& right) { return left.event_id < right.event_id; });
    return result;
}

void BarAggregator::prune_deduplication_cache(std::string_view symbol, std::uint64_t current) {
    const auto horizon = static_cast<std::uint64_t>(deduplication_window_minutes_) * 60U * 1000U;
    auto symbol_cache = dedup_by_symbol_time_.find(std::string(symbol));
    if (symbol_cache == dedup_by_symbol_time_.end()) return;
    auto& by_time = symbol_cache->second;
    while (!by_time.empty()) {
        const auto oldest = by_time.begin();
        if (current <= oldest->first || current - oldest->first <= horizon) break;
        dedup_cache_.erase(oldest->second);
        by_time.erase(oldest);
    }
    if (by_time.empty()) dedup_by_symbol_time_.erase(symbol_cache);
}

void BarAggregator::restoreDeduplicationEntries(const std::vector<DeduplicationEntry>& entries) {
    if (entries.size() > maximum_deduplication_entries_) {
        throw DeduplicationCapacityExceeded{};
    }
    for (const auto& entry : entries) {
        if (entry.symbol.empty() || entry.event_id.empty()) {
            throw std::invalid_argument("restored trade deduplication entry is missing its symbol or ID");
        }
        const auto& key = entry.event_id;
        if (const auto existing = dedup_cache_.find(key); existing != dedup_cache_.end()) {
            if (existing->second.symbol != entry.symbol) throw DeduplicationIdentityConflict{};
            if (!existing->second.semantic_payload_sha256.empty() &&
                !entry.semantic_payload_sha256.empty() &&
                existing->second.semantic_payload_sha256 != entry.semantic_payload_sha256) {
                throw DeduplicationIdentityConflict{};
            }
            continue;
        }
        if (dedup_cache_.size() >= maximum_deduplication_entries_) {
            throw DeduplicationCapacityExceeded{};
        }
        dedup_cache_.emplace(key, DedupState{entry.symbol, entry.event_time_ms, entry.semantic_payload_sha256});
        dedup_by_symbol_time_[entry.symbol].emplace(entry.event_time_ms, key);
    }
}

void BarAggregator::restoreCompletedMinuteBar(const MarketBar& bar) {
    if (!bar.finalized || bar.interval != "1m" || bar.symbol.empty() || bar.bar_start.time_since_epoch().count() < 0 ||
        !std::isfinite(bar.open) || !std::isfinite(bar.high) || !std::isfinite(bar.low) ||
        !std::isfinite(bar.close) || !std::isfinite(bar.volume) || bar.volume < 0.0 || bar.trade_count == 0) {
        throw std::invalid_argument("invalid persisted one-minute bar for five-minute recovery");
    }
    if (bar.trade_event_ids.size() != bar.trade_count) {
        throw std::invalid_argument("persisted one-minute bar has incomplete canonical trade identities");
    }
    addCompletedMinuteToFiveMinute(bar);
}

void BarAggregator::restoreSymbolState(const BarAggregatorSymbolState& state) {
    if (state.symbol.empty() || state.maximum_event_time_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        state.watermark_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument("invalid per-symbol recovery state");
    }
    maximum_event_time_ms_[state.symbol] = std::max(maximum_event_time_ms_[state.symbol], state.maximum_event_time_ms);
    symbol_watermarks_[state.symbol] = std::max(symbol_watermarks_[state.symbol], state.watermark_ms);
    watermark_ms_ = std::max(watermark_ms_, state.watermark_ms);
}

BarAggregatorSnapshot BarAggregator::snapshot() const {
    BarAggregatorSnapshot result;
    result.bar_interval_seconds = bar_interval_seconds_;
    result.allowed_lateness_seconds = allowed_lateness_seconds_;
    result.deduplication_window_minutes = deduplication_window_minutes_;
    result.clock_tick_ms = clock_tick_.count();
    result.maximum_deduplication_entries = maximum_deduplication_entries_;
    result.watermark_ms = watermark_ms_;
    for (const auto& [symbol, maximum] : maximum_event_time_ms_) {
        const auto it = symbol_watermarks_.find(symbol);
        result.symbols.push_back({symbol, maximum, it == symbol_watermarks_.end() ? 0U : it->second});
    }
    for (const auto& [symbol, watermark] : symbol_watermarks_) {
        if (!maximum_event_time_ms_.contains(symbol)) result.symbols.push_back({symbol, 0U, watermark});
    }
    std::sort(result.symbols.begin(), result.symbols.end(), [](const auto& a, const auto& b) { return a.symbol < b.symbol; });
    result.deduplication_entries.reserve(dedup_cache_.size());
    for (const auto& [key, state] : dedup_cache_) {
        result.deduplication_entries.push_back({state.symbol, key, state.event_time_ms,
                                                state.semantic_payload_sha256});
    }
    std::sort(result.deduplication_entries.begin(), result.deduplication_entries.end(), [](const auto& a, const auto& b) {
        return a.symbol == b.symbol ? a.event_id < b.event_id : a.symbol < b.symbol;
    });
    for (const auto& [_, state] : active_bars_) result.active_minute_bars.push_back(export_bar_state(state));
    for (const auto& [_, state] : active_five_minute_bars_) result.active_five_minute_bars.push_back(export_bar_state(state));
    std::sort(result.active_minute_bars.begin(), result.active_minute_bars.end(), [](const auto& a, const auto& b) {
        return a.symbol == b.symbol ? a.bar_start_ms < b.bar_start_ms : a.symbol < b.symbol;
    });
    std::sort(result.active_five_minute_bars.begin(), result.active_five_minute_bars.end(), [](const auto& a, const auto& b) {
        return a.symbol == b.symbol ? a.bar_start_ms < b.bar_start_ms : a.symbol < b.symbol;
    });
    result.completed_five_minute_bars = completed_five_minute_bars_;
    result.pending_late_trades = late_trades_;
    return result;
}

void BarAggregator::restoreSnapshot(const BarAggregatorSnapshot& state) {
    if (state.version != 1 || state.bar_interval_seconds != bar_interval_seconds_ ||
        state.allowed_lateness_seconds != allowed_lateness_seconds_ ||
        state.deduplication_window_minutes != deduplication_window_minutes_ ||
        state.clock_tick_ms != clock_tick_.count() ||
        state.maximum_deduplication_entries != maximum_deduplication_entries_ ||
        state.deduplication_entries.size() > maximum_deduplication_entries_) {
        throw std::invalid_argument("aggregator snapshot version, configuration, or capacity mismatch");
    }
    BarAggregator restored(bar_interval_seconds_, allowed_lateness_seconds_, deduplication_window_minutes_,
                           clock_tick_, maximum_deduplication_entries_);
    restored.watermark_ms_ = state.watermark_ms;
    std::unordered_set<std::string> symbols;
    for (const auto& symbol : state.symbols) {
        if (symbol.symbol.empty() || !symbols.insert(symbol.symbol).second) {
            throw std::invalid_argument("invalid or duplicate symbol state in aggregator snapshot");
        }
        restored.maximum_event_time_ms_[symbol.symbol] = symbol.maximum_event_time_ms;
        restored.symbol_watermarks_[symbol.symbol] = symbol.watermark_ms;
    }
    restored.restoreDeduplicationEntries(state.deduplication_entries);
    const auto import_bars = [](const std::vector<BarAggregatorBarState>& input, auto& output, std::string_view interval) {
        for (const auto& bar : input) {
            if (bar.symbol.empty() || bar.interval != interval || bar.trade_count == 0 || bar.finalized ||
                !std::isfinite(bar.open) || !std::isfinite(bar.high) || !std::isfinite(bar.low) ||
                !std::isfinite(bar.close) || !std::isfinite(bar.volume) || bar.volume < 0.0 ||
                bar.high < std::max(bar.open, bar.close) || bar.low > std::min(bar.open, bar.close) ||
                bar.first_trade_time_ms > bar.last_trade_time_ms || bar.trade_event_ids.size() != bar.trade_count) {
                throw std::invalid_argument("invalid active bar in aggregator snapshot");
            }
            const auto key = bar_key(bar.symbol, bar.bar_start_ms);
            if (!output.emplace(key, BarState{bar.symbol, bar.interval, bar.bar_start_ms, bar.open, bar.high, bar.low,
                    bar.close, bar.volume, bar.trade_count, bar.first_trade_time_ms, bar.last_trade_time_ms,
                    bar.finalized, bar.trade_event_ids, bar.source_min_received_timestamp_unix_ms,
                    bar.source_max_received_timestamp_unix_ms}).second) {
                throw std::invalid_argument("duplicate active bar in aggregator snapshot");
            }
        }
    };
    import_bars(state.active_minute_bars, restored.active_bars_, "1m");
    import_bars(state.active_five_minute_bars, restored.active_five_minute_bars_, "5m");
    restored.completed_five_minute_bars_ = state.completed_five_minute_bars;
    for (const auto& bar : restored.completed_five_minute_bars_) {
        if (!bar.finalized || bar.interval != "5m" || bar.symbol.empty() || bar.trade_count == 0 ||
            !std::isfinite(bar.open) || !std::isfinite(bar.high) || !std::isfinite(bar.low) ||
            !std::isfinite(bar.close) || !std::isfinite(bar.volume) || bar.volume < 0.0 ||
            bar.trade_event_ids.size() != bar.trade_count) {
            throw std::invalid_argument("invalid completed five-minute bar in aggregator snapshot");
        }
    }
    restored.late_trades_ = state.pending_late_trades;
    for (const auto& late : restored.late_trades_) {
        if (late.trade.symbol.empty() || late.trade.event_id.empty() || late.reason.empty() ||
            !std::isfinite(late.trade.price) || late.trade.price <= 0.0 ||
            !std::isfinite(late.trade.volume) || late.trade.volume < 0.0 ||
            late.trade.source_timestamp_unix_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            throw std::invalid_argument("invalid pending late trade in aggregator snapshot");
        }
    }
    active_bars_ = std::move(restored.active_bars_);
    dedup_cache_ = std::move(restored.dedup_cache_);
    dedup_by_symbol_time_ = std::move(restored.dedup_by_symbol_time_);
    watermark_ms_ = restored.watermark_ms_;
    symbol_watermarks_ = std::move(restored.symbol_watermarks_);
    maximum_event_time_ms_ = std::move(restored.maximum_event_time_ms_);
    active_five_minute_bars_ = std::move(restored.active_five_minute_bars_);
    completed_five_minute_bars_ = std::move(restored.completed_five_minute_bars_);
    duplicate_count_ = restored.duplicate_count_;
    late_count_ = restored.late_count_;
    late_trades_ = std::move(restored.late_trades_);
}

std::uint64_t BarAggregator::maximumEventTimeForSymbol(std::string_view symbol) const noexcept {
    const auto it = maximum_event_time_ms_.find(std::string(symbol));
    return it == maximum_event_time_ms_.end() ? 0U : it->second;
}

std::uint64_t BarAggregator::watermarkForSymbol(std::string_view symbol) const noexcept {
    const auto it = symbol_watermarks_.find(std::string(symbol));
    return it == symbol_watermarks_.end() ? 0U : it->second;
}

std::vector<MarketBar> BarAggregator::onTrade(const market::NormalizedTrade& trade, const std::int64_t source_offset) {
    if (trade.event_id.empty() || trade.symbol.empty()) return {};
    if (trade.source_timestamp_unix_ms == 0U ||
        trade.source_timestamp_unix_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        !std::isfinite(trade.price) || trade.price <= 0.0 ||
        !std::isfinite(trade.volume) || trade.volume < 0.0) {
        throw std::invalid_argument("trade is outside the event-time aggregation domain");
    }
    if (retain_deduplication_cache_) prune_deduplication_cache(trade.symbol, trade.source_timestamp_unix_ms);
    const auto& processing_id = trade.event_id;
    const std::string dedup_key = processing_id;
    const auto semantic_digest = market::semantic_trade_sha256(trade);
    if (retain_deduplication_cache_) if (const auto existing = dedup_cache_.find(dedup_key); existing != dedup_cache_.end()) {
        if (existing->second.symbol != trade.symbol) throw DeduplicationIdentityConflict{};
        if (!existing->second.semantic_payload_sha256.empty() &&
            existing->second.semantic_payload_sha256 != semantic_digest) {
            throw DeduplicationIdentityConflict{};
        }
        ++duplicate_count_;
        return {};
    }
    const auto start = static_cast<std::uint64_t>(floorMinute(trade.source_timestamp_unix_ms).time_since_epoch().count());
    const auto interval = static_cast<std::uint64_t>(bar_interval_seconds_) * 1000U;
    if (start > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - interval)
        throw std::overflow_error("trade bar window end exceeds the signed timestamp range");
    const auto end = start + interval;
    const auto key = bar_key(trade.symbol, start);
    if (const auto existing_bar = active_bars_.find(key); existing_bar != active_bars_.end() &&
        (existing_bar->second.trade_count == std::numeric_limits<std::uint64_t>::max() ||
         !std::isfinite(existing_bar->second.volume + trade.volume))) {
        throw std::overflow_error("one-minute aggregate count or volume overflow");
    }
    if (retain_deduplication_cache_ && dedup_cache_.size() >= maximum_deduplication_entries_) {
        throw DeduplicationCapacityExceeded{};
    }
    if (retain_deduplication_cache_) {
        dedup_cache_.emplace(dedup_key, DedupState{trade.symbol, trade.source_timestamp_unix_ms, semantic_digest});
        dedup_by_symbol_time_[trade.symbol].emplace(trade.source_timestamp_unix_ms, dedup_key);
    }
    maximum_event_time_ms_[trade.symbol] = std::max(maximum_event_time_ms_[trade.symbol], trade.source_timestamp_unix_ms);
    if (symbol_watermarks_[trade.symbol] >= end) {
        ++late_count_;
        late_trades_.push_back({trade, "bar already finalized"});
        return {};
    }
    auto [it, inserted] = active_bars_.try_emplace(key, BarState{trade.symbol, "1m", start, trade.price, trade.price, trade.price,
        trade.price, trade.volume, 1U, trade.source_timestamp_unix_ms, trade.source_timestamp_unix_ms, false});
    if (trade.received_timestamp_unix_ms > 0 &&
        (it->second.source_min_received_timestamp_unix_ms == 0 ||
         trade.received_timestamp_unix_ms < it->second.source_min_received_timestamp_unix_ms)) {
        it->second.source_min_received_timestamp_unix_ms = trade.received_timestamp_unix_ms;
    }
    it->second.source_max_received_timestamp_unix_ms = std::max(
        it->second.source_max_received_timestamp_unix_ms, trade.received_timestamp_unix_ms);
    if (!inserted) {
        auto& state = it->second;
        state.high = std::max(state.high, trade.price); state.low = std::min(state.low, trade.price);
        state.volume += trade.volume; ++state.trade_count;
        if (trade.source_timestamp_unix_ms < state.first_trade_time_ms) { state.first_trade_time_ms = trade.source_timestamp_unix_ms; state.open = trade.price; }
        if (trade.source_timestamp_unix_ms > state.last_trade_time_ms) { state.last_trade_time_ms = trade.source_timestamp_unix_ms; state.close = trade.price; }
    }
    it->second.trade_event_ids.push_back({processing_id, trade.source_timestamp_unix_ms, semantic_digest,
                                          trade.received_timestamp_unix_ms, source_offset});
    return {};
}

std::vector<MarketBar> BarAggregator::advanceWatermark(std::uint64_t watermark) {
    watermark_ms_ = std::max(watermark_ms_, watermark);
    for (const auto& [key, state] : active_bars_) symbol_watermarks_[state.symbol] = std::max(symbol_watermarks_[state.symbol], watermark_ms_);
    std::vector<MarketBar> result;
    for (auto it = active_bars_.begin(); it != active_bars_.end();) {
        const auto end = it->second.bar_start_ms + static_cast<std::uint64_t>(bar_interval_seconds_) * 1000U;
        if (end <= watermark_ms_) { result.push_back(finalizeBar(it->second)); it = active_bars_.erase(it); }
        else ++it;
    }
    std::sort(result.begin(), result.end(), [](const MarketBar& left, const MarketBar& right) {
        if (left.symbol != right.symbol) return left.symbol < right.symbol;
        return left.bar_start < right.bar_start;
    });
    for (const auto& bar : result) addCompletedMinuteToFiveMinute(bar);
    const auto five_minute = finalizeFiveMinuteBars();
    completed_five_minute_bars_.insert(completed_five_minute_bars_.end(), five_minute.begin(), five_minute.end());
    return result;
}

std::vector<MarketBar> BarAggregator::advanceWatermarkForSymbol(std::string_view symbol, std::uint64_t watermark) {
    watermark_ms_ = std::max(watermark_ms_, watermark);
    auto& effective_watermark = symbol_watermarks_[std::string(symbol)];
    effective_watermark = std::max(effective_watermark, watermark);
    std::vector<MarketBar> result;
    for (auto it = active_bars_.begin(); it != active_bars_.end();) {
        if (it->second.symbol != symbol) { ++it; continue; }
        const auto end = it->second.bar_start_ms + static_cast<std::uint64_t>(bar_interval_seconds_) * 1000U;
        if (end <= effective_watermark) { result.push_back(finalizeBar(it->second)); it = active_bars_.erase(it); }
        else ++it;
    }
    std::sort(result.begin(), result.end(), [](const MarketBar& left, const MarketBar& right) {
        if (left.symbol != right.symbol) return left.symbol < right.symbol;
        return left.bar_start < right.bar_start;
    });
    for (const auto& bar : result) addCompletedMinuteToFiveMinute(bar);
    const auto five_minute = finalizeFiveMinuteBars();
    completed_five_minute_bars_.insert(completed_five_minute_bars_.end(), five_minute.begin(), five_minute.end());
    return result;
}

std::vector<MarketBar> BarAggregator::drainCompletedFiveMinuteBars() {
    auto result = std::move(completed_five_minute_bars_);
    completed_five_minute_bars_.clear();
    return result;
}

std::vector<LateTrade> BarAggregator::drainLateTrades() { auto result = std::move(late_trades_); late_trades_.clear(); return result; }
}  // namespace arrakis::bar_aggregator
