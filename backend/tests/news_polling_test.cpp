#include "arrakis/news/news_polling.hpp"

#include <gtest/gtest.h>

TEST(NewsPolling, SelectsTopWeightPollableHoldingsForSector) {
    const auto membership = arrakis::news::SectorMembershipResolver::from_csv_text(
        "sector,symbol,effective_from,available_from,effective_to,weight,source\n"
        "XLF,LOW,2026-01-01,2026-01-10,2099-12-31,2,fixture\n"
        "XLF,TOP,2026-01-01,2026-01-10,2099-12-31,9,fixture\n"
        "XLF,MID,2026-01-01,2026-01-10,2099-12-31,5,fixture\n"
        "XLF,BAD-P,2026-01-01,2026-01-10,2099-12-31,20,fixture\n");

    const auto selected = arrakis::news::select_news_poll_universe(membership, "XLF", "2026-01-11", 2);
    ASSERT_TRUE(selected.holdings_snapshot_found);
    ASSERT_EQ(selected.symbols.size(), 3U);
    EXPECT_EQ(selected.symbols[0], "XLF");
    EXPECT_EQ(selected.symbols[1], "TOP");
    EXPECT_EQ(selected.symbols[2], "MID");
    EXPECT_EQ(selected.skipped_non_pollable, 1U);
}

TEST(NewsPolling, DoesNotSelectHoldingsBeforeFilingOrFromStaleSnapshot) {
    const auto membership = arrakis::news::SectorMembershipResolver::from_csv_text(
        "sector,symbol,effective_from,available_from,effective_to,weight,source\n"
        "XLV,LLY,2026-01-01,2026-01-10,2099-12-31,10,fixture\n");

    const auto before_filing = arrakis::news::select_news_poll_universe(membership, "XLV", "2026-01-05", 20);
    EXPECT_FALSE(before_filing.holdings_snapshot_found);
    EXPECT_EQ(before_filing.symbols.size(), 1U);

    const auto fresh = arrakis::news::select_news_poll_universe(membership, "XLV", "2026-01-11", 20);
    EXPECT_TRUE(fresh.holdings_snapshot_found);
    EXPECT_EQ(fresh.symbols.size(), 2U);  // Exercise the constituents > 0 path.
    EXPECT_EQ(fresh.symbols.back(), "LLY");
}
