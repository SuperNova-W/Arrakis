#include "arrakis/bar_aggregator/aggregation.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
using arrakis::bar_aggregator::BarAggregator;
using arrakis::bar_aggregator::MarketBar;
using arrakis::market::NormalizedTrade;

struct Workload final {
    std::vector<NormalizedTrade> trades;
};

std::string canonical(const std::vector<MarketBar>& bars) {
    std::vector<const MarketBar*> ordered;
    ordered.reserve(bars.size());
    for (const auto& bar : bars) ordered.push_back(&bar);
    std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right) {
        return std::tie(left->interval, left->symbol, left->bar_start) <
               std::tie(right->interval, right->symbol, right->bar_start);
    });
    std::string out;
    for (const auto* bar : ordered) {
        out += bar->interval + ":" + bar->symbol + ":" +
            std::to_string(bar->bar_start.time_since_epoch().count()) + ":" +
            std::to_string(bar->bar_end.time_since_epoch().count()) + ":" +
            std::to_string(std::bit_cast<std::uint64_t>(bar->open)) + ":" +
            std::to_string(std::bit_cast<std::uint64_t>(bar->high)) + ":" +
            std::to_string(std::bit_cast<std::uint64_t>(bar->low)) + ":" +
            std::to_string(std::bit_cast<std::uint64_t>(bar->close)) + ":" +
            std::to_string(std::bit_cast<std::uint64_t>(bar->volume)) + ":" +
            std::to_string(bar->trade_count) + ":" +
            std::to_string(bar->first_trade_time.time_since_epoch().count()) + ":" +
            std::to_string(bar->last_trade_time.time_since_epoch().count()) + ":" +
            std::to_string(bar->source_min_received_timestamp_unix_ms) + ":" +
            std::to_string(bar->source_max_received_timestamp_unix_ms) + "\n";
        for (const auto& id : bar->trade_event_ids) {
            out += id.event_id + ":" + std::to_string(id.event_time_ms) + ":" +
                id.semantic_payload_sha256 + ":" + std::to_string(id.received_time_ms) + ":" +
                std::to_string(id.source_offset) + "\n";
        }
    }
    return out;
}

Workload make_workload(std::mt19937_64& random, std::uint64_t trial) {
    Workload workload;
    workload.trades.reserve(128U);
    const std::uint64_t base_ms = 1'800'000'000'000ULL + trial * 900'000ULL;
    constexpr std::array<const char*, 4> symbols{"XLK", "XLF", "XLE", "XLY"};
    for (std::uint64_t i = 0; i < 96U; ++i) {
        NormalizedTrade trade;
        trade.source = "snapshot-property";
        trade.symbol = symbols[random() % symbols.size()];
        trade.source_timestamp_unix_ms = base_ms + (random() % 12U) * 60'000ULL + (random() % 60'000ULL);
        trade.event_id = "trial:" + std::to_string(trial) + ":occurrence:" + std::to_string(i);
        trade.source_occurrence_id = trade.event_id;
        trade.price = 10.0 + static_cast<double>(random() % 100'000U) / 1000.0;
        trade.volume = static_cast<double>(random() % 1000U + 1U) / 1000.0;
        trade.received_timestamp_unix_ms = 1'700'000'000'000ULL + i;
        workload.trades.push_back(trade);
    }
    // Bounded disordered arrival across symbols, plus 12 identical source
    // occurrence redeliveries. Source receive timestamps remain the originals.
    std::shuffle(workload.trades.begin(), workload.trades.end(), random);
    for (std::size_t i = 0; i < 12U; ++i) workload.trades.push_back(workload.trades[i * 7U]);
    std::shuffle(workload.trades.begin(), workload.trades.end(), random);
    return workload;
}

std::vector<MarketBar> run(const Workload& workload, std::size_t checkpoint_after) {
    auto aggregator = std::make_unique<BarAggregator>(60, 0, 15, std::chrono::milliseconds(1), 256U);
    std::map<std::string, std::uint64_t> high_watermarks;
    std::map<std::string, std::uint64_t> watermarks;
    std::vector<MarketBar> output;
    const auto collect = [&](std::vector<MarketBar> bars, BarAggregator& state,
                             std::vector<MarketBar>& destination) {
        destination.insert(destination.end(), bars.begin(), bars.end());
        auto five = state.drainCompletedFiveMinuteBars();
        destination.insert(destination.end(), five.begin(), five.end());
        static_cast<void>(state.drainLateTrades());
    };
    bool restored = checkpoint_after == 0U;
    if (restored) {
        const auto checkpoint = aggregator->snapshot();
        aggregator = std::make_unique<BarAggregator>(60, 0, 15, std::chrono::milliseconds(1), 256U);
        aggregator->restoreSnapshot(checkpoint);
    }
    for (std::size_t i = 0; i < workload.trades.size(); ++i) {
        const auto& trade = workload.trades[i];
        static_cast<void>(aggregator->onTrade(trade, static_cast<std::int64_t>(i)));
        high_watermarks[trade.symbol] = std::max(high_watermarks[trade.symbol], trade.source_timestamp_unix_ms);
        const auto candidate = high_watermarks[trade.symbol] > 30'000U
            ? high_watermarks[trade.symbol] - 30'000U : 0U;
        watermarks[trade.symbol] = std::max(watermarks[trade.symbol], candidate);
        collect(aggregator->advanceWatermarkForSymbol(trade.symbol, watermarks[trade.symbol]), *aggregator, output);
        if (!restored && i + 1U == checkpoint_after) {
            const auto checkpoint = aggregator->snapshot();
            aggregator = std::make_unique<BarAggregator>(60, 0, 15, std::chrono::milliseconds(1), 256U);
            aggregator->restoreSnapshot(checkpoint);
            restored = true;
        }
    }
    for (const auto& [symbol, maximum] : high_watermarks) {
        const auto minute_end = (maximum / 60'000U) * 60'000U + 60'000U;
        const auto five_minute_end = (maximum / 300'000U) * 300'000U + 300'000U;
        const auto watermark = std::max(minute_end, five_minute_end);
        collect(aggregator->advanceWatermarkForSymbol(symbol, watermark), *aggregator, output);
    }
    return output;
}
}  // namespace

int main() {
    constexpr std::uint64_t seed = 0xA22A1C51ULL;
    std::mt19937_64 random(seed);
    constexpr std::size_t trials = 1000U;
    for (std::size_t i = 0; i < trials; ++i) {
        const auto workload = make_workload(random, static_cast<std::uint64_t>(i));
        const auto split = static_cast<std::size_t>(random() % (workload.trades.size() + 1U));
        const auto uninterrupted = canonical(run(workload, workload.trades.size() + 1U));
        const auto restored = canonical(run(workload, split));
        if (uninterrupted != restored) throw std::runtime_error("snapshot/restore changed canonical bars in trial " + std::to_string(i));
    }
    std::cout << "fast_in_memory_snapshot_restore_trials=" << trials
              << " seed=0xA22A1C51 events_per_trial=108 process_kills=0 service_trials=0\n";
}
