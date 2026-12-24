#include "arrakis/market/normalization.hpp"

#include <gtest/gtest.h>

TEST(FinnhubOccurrenceId, LiveConstructionMatchesCaptureReplayCoordinates) {
    constexpr std::string_view raw =
        R"({"type":"trade","data":[{"s":"XLK","p":71.0,"v":2,"t":1703791801000,"c":["@"]}]})";
    constexpr std::string_view session = "session-fixture-1";
    constexpr std::uint64_t frame_index = 7;
    const auto replayed = arrakis::market::normalize_finnhub_frame(
        raw, "finnhub", session, frame_index, frame_index, 1703791801000);
    ASSERT_EQ(replayed.size(), 1U);
    EXPECT_EQ(replayed.front().event_id,
              arrakis::market::finnhub_trade_occurrence_id(session, frame_index, frame_index, 0));
    EXPECT_EQ(replayed.front().event_id, "session-fixture-1:7:7:0");
    EXPECT_NE(replayed.front().legacy_content_event_id, replayed.front().event_id);
}

TEST(FinnhubOccurrenceId, PreservesOriginalReceiveClockAcrossReplay) {
    constexpr std::string_view raw =
        R"({"type":"trade","data":[{"s":"XLK","p":71.0,"v":2,"t":1703791801000,"c":["@"]}]})";
    constexpr std::string_view session = "capture-session-a";
    constexpr std::uint64_t monotonic_ns = 987654321ULL;
    const auto clock_domain = arrakis::market::finnhub_receive_clock_domain(session);
    const auto received = arrakis::market::normalize_finnhub_frame(
        raw, "finnhub", session, 12, 12, 1703791801000, monotonic_ns, clock_domain);
    ASSERT_EQ(received.size(), 1U);
    EXPECT_EQ(received.front().source_receive_monotonic_ns, monotonic_ns);
    EXPECT_EQ(received.front().source_clock_domain, "finnhub-receive-v1:capture-session-a");
    EXPECT_EQ(arrakis::market::finnhub_receive_clock_domain(session), received.front().source_clock_domain);
}

TEST(FinnhubOccurrenceId, IdenticalContentAtDifferentFrameCoordinatesStaysDistinct) {
    const auto first = arrakis::market::finnhub_trade_occurrence_id("session", 10, 10, 0);
    const auto redelivery = arrakis::market::finnhub_trade_occurrence_id("session", 10, 10, 0);
    const auto next_occurrence = arrakis::market::finnhub_trade_occurrence_id("session", 11, 11, 0);
    EXPECT_EQ(first, redelivery);
    EXPECT_NE(first, next_occurrence);
}
