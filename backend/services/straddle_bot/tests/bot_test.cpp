#include "arrakis/straddle/bot.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace {
using namespace arrakis::straddle;

PairQuote quote(const std::string& date, double strike, double delta, double bid, double ask) {
    return {date, "NFLX", "2027-02-19", strike, delta, bid / 2, ask / 2, bid / 2, ask / 2};
}
Forecast forecast(double ratio) {
    return {"NFLX", "2027-01-21", "2027-01-20", "2027-01-21", "2027-01-22", "2027-02-19", ratio, "test"};
}

class BookTest : public ::testing::Test {
protected:
    void SetUp() override {
        file_ = std::filesystem::temp_directory_path() / ("straddle_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + ".jsonl");
        std::filesystem::remove(file_);
    }
    void TearDown() override { std::filesystem::remove(file_); }
    Book book() { return Book(file_, {"NFLX", "TSLA"}, Settings{}); }
    std::filesystem::path file_;
};

TEST(Decide, BuysOnlyWhenTheGuessBeatsTheAskAndMargin) {
    const auto q = quote("2027-01-21", 90, .5, 9.8, 10.2);
    // Mid 10, half spread 0.2, needed: ratio * 10 - 0.2 > 10.2 * 1.02 = 10.404
    EXPECT_EQ(decide({}, 10'000, 1.06, q).contracts, 0);
    EXPECT_EQ(decide({}, 10'000, 1.07, q).contracts, 1);
    EXPECT_EQ(decide({}, 10'000, 1.0, q).reason, "options already price in the move");
}

TEST(Decide, RejectsWideSpreadsMissingQuotesAndUnaffordableTrades) {
    EXPECT_EQ(decide({}, 10'000, 3.0, quote("d", 90, .5, 8, 10)).reason, "too expensive to trade");
    EXPECT_EQ(decide({}, 10'000, 3.0, quote("d", 90, .5, 0, 10)).reason, "no usable quote");
    EXPECT_EQ(decide({}, 1'000, 3.0, quote("d", 90, .5, 9.8, 10.2)).contracts, 0);
    EXPECT_EQ(decide({}, 10'000, std::nan(""), quote("d", 90, .5, 9.8, 10.2)).reason, "no usable forecast");
}

TEST(Decide, SizesByAccountShare) { EXPECT_EQ(decide({}, 10'000, 2.0, quote("d", 90, .5, 1.98, 2.02)).contracts, 4); }

TEST(AtTheMoney, PicksDeltaNearestHalfForThatExpiry) {
    std::vector<PairQuote> qs{quote("2027-01-21", 85, .62, 9, 9.2), quote("2027-01-21", 90, .52, 9, 9.2), quote("2027-01-22", 91, .5, 9, 9.2)};
    ASSERT_TRUE(at_the_money(qs, "2027-01-21", "NFLX", "2027-02-19"));
    EXPECT_EQ(at_the_money(qs, "2027-01-21", "NFLX", "2027-02-19")->strike, 90);
    EXPECT_FALSE(at_the_money(qs, "2027-01-21", "NFLX", "2027-02-26"));
}

TEST_F(BookTest, WholeTradeAndReplayGiveTheSameAccount) {
    auto b = book();
    EXPECT_TRUE(b.record_forecast(forecast(1.5)));
    EXPECT_FALSE(b.record_forecast(forecast(1.9)));
    b.settle("2027-01-21", {quote("2027-01-21", 90, .5, 9.8, 10.2)});
    EXPECT_NEAR(b.accounts().at("NFLX").cash, 10'000 - 1020 - 1.3, 1e-9);
    b.settle("2027-01-22", {quote("2027-01-22", 90, .9, 14.0, 14.4)});
    const auto& a = b.accounts().at("NFLX");
    EXPECT_NEAR(a.cash, 10'000 + 380 - 2.6, 1e-9);
    EXPECT_NEAR(a.realized, 377.4, 1e-9);
    EXPECT_EQ(a.wins, 1);
    auto again = book();
    EXPECT_NEAR(again.accounts().at("NFLX").cash, a.cash, 1e-9);
    again.settle("2027-01-21", {quote("2027-01-21", 90, .5, 9.8, 10.2)});
    again.settle("2027-01-22", {quote("2027-01-22", 90, .9, 14.0, 14.4)});
    EXPECT_EQ(again.accounts().at("NFLX").trades, 1);
    EXPECT_EQ(again.accounts().at("TSLA").cash, 10'000);
}

TEST_F(BookTest, MissingExitStrikeUsesTheCautiousEstimate) {
    auto b = book();
    b.record_forecast(forecast(1.5));
    b.settle("2027-01-21", {quote("2027-01-21", 90, .5, 9.8, 10.2)});
    b.settle("2027-01-22", {quote("2027-01-22", 105, .5, 14.0, 14.4)});  // stock near 105, so worth 15 exercised
    EXPECT_TRUE(b.accounts().at("NFLX").open.empty());
    EXPECT_NEAR(b.accounts().at("NFLX").realized, 1500 - 1020 - 2.6, 1e-9);
    EXPECT_EQ(b.accounts().at("NFLX").estimated, 1);
}

TEST_F(BookTest, MissingExitStrikeIsWorthAtLeastTheAtTheMoneyPair) {
    auto b = book();
    b.record_forecast(forecast(1.5));
    b.settle("2027-01-21", {quote("2027-01-21", 90, .5, 9.8, 10.2)});
    b.settle("2027-01-22", {quote("2027-01-22", 95, .5, 8.0, 8.4)});  // exercised it is worth only 5
    EXPECT_NEAR(b.accounts().at("NFLX").realized, 800 - 1020 - 2.6, 1e-9);
}

TEST_F(BookTest, NoExitPriceAtAllStaysOpenAndIsClosedLater) {
    auto b = book();
    b.record_forecast(forecast(1.5));
    b.settle("2027-01-21", {quote("2027-01-21", 90, .5, 9.8, 10.2)});
    b.settle("2027-01-22", {});
    EXPECT_EQ(b.accounts().at("NFLX").open.size(), 1U);
    EXPECT_NE(b.summary_json("2027-01-25").find("\"overdue\":true"), std::string::npos);
    b.settle("2027-01-25", {quote("2027-01-25", 90, .9, 0.0, 0.4)});
    EXPECT_NEAR(b.accounts().at("NFLX").realized, -1022.6, 1e-9);
}

TEST_F(BookTest, RefusesHindsightAndUnknownStocks) {
    auto b = book();
    auto f = forecast(1.5);
    f.as_of = "2027-01-21";
    EXPECT_THROW(b.record_forecast(f), std::invalid_argument);
    f = forecast(1.5);
    f.symbol = "XYZ";
    EXPECT_THROW(b.record_forecast(f), std::invalid_argument);
    EXPECT_FALSE(std::filesystem::exists(file_));
}

TEST_F(BookTest, MissedEntryDayIsSkippedNotFilledLater) {
    auto b = book();
    b.record_forecast(forecast(1.5));
    b.settle("2027-01-22", {quote("2027-01-22", 90, .5, 9.8, 10.2)});
    EXPECT_EQ(b.accounts().at("NFLX").skipped, 1);
    EXPECT_EQ(b.accounts().at("NFLX").cash, 10'000);
}

TEST_F(BookTest, PartialLedgerLineFailsClosed) {
    book().record_forecast(forecast(1.5));
    std::ofstream(file_, std::ios::app) << "{\"event\":\"op";
    EXPECT_THROW(book(), std::runtime_error);
}
}  // namespace
