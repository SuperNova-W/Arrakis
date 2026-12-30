#pragma once

#include "arrakis/news/sector_membership.hpp"
#include "arrakis/news/xlk_membership.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace arrakis::news {

struct PollUniverse final {
    std::vector<std::string> symbols;  // ETF first, then highest-weight holdings.
    std::size_t skipped_non_pollable{};
    bool holdings_snapshot_found{};
};

// Keep provider calls bounded: the ETF feed plus the top-N pollable names by
// SEC-filed weight. A missing/stale snapshot never falls back to current data.
[[nodiscard]] inline PollUniverse select_news_poll_universe(
    const SectorMembershipResolver& membership, std::string_view etf,
    std::string_view trading_date, std::size_t max_constituents) {
    PollUniverse result;
    result.symbols.emplace_back(etf);
    const auto* snapshot = membership.snapshot_available_before(etf, trading_date);
    if (snapshot == nullptr) return result;
    result.holdings_snapshot_found = true;
    std::vector<SectorHolding> pollable;
    pollable.reserve(snapshot->holdings.size());
    for (const auto& holding : snapshot->holdings) {
        if (holding.symbol == etf) continue;
        if (!is_pollable_ticker(holding.symbol)) {
            ++result.skipped_non_pollable;
            continue;
        }
        pollable.push_back(holding);
    }
    std::sort(pollable.begin(), pollable.end(), [](const auto& left, const auto& right) {
        if (left.weight_percent != right.weight_percent)
            return left.weight_percent > right.weight_percent;
        return left.symbol < right.symbol;
    });
    const auto selected = std::min(max_constituents, pollable.size());
    result.symbols.reserve(selected + 1);
    for (std::size_t index = 0; index < selected; ++index)
        result.symbols.push_back(pollable[index].symbol);
    return result;
}

}  // namespace arrakis::news
