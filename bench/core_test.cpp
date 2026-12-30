#include "core.hpp"
#include "arrakis/observability/stage_trace.hpp"
#include <gtest/gtest.h>
#include <random>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace arrakis::bench;
TEST(Schedule, StallDoesNotMoveSubsequentArrivals) {
    EXPECT_EQ(scheduled_ns(1000, 5, 1000), 5'001'000);
    EXPECT_EQ(scheduled_ns(1000, 6, 1000), 6'001'000);
    Histogram corrected, closed_loop;
    for (std::uint64_t i = 0; i < 100; ++i) {
        const auto intended = scheduled_ns(0, i, 1000);
        const auto actual = std::max(intended, std::int64_t{50'000'000});
        corrected.record_ns(actual + 1000 - intended);
        closed_loop.record_ns(1000);
    }
    EXPECT_GE(corrected.percentile_us(99), 49000);
    EXPECT_EQ(closed_loop.percentile_us(99), 1);
}
TEST(Schedule, SeededMonotonicityAndRationalOffsets) {
    std::mt19937_64 rng(42);
    for (int trial = 0; trial < 10000; ++trial) {
        const auto rate = 1 + rng() % 1'000'000'000;
        const auto index = rng() % 9'999'999;
        EXPECT_GT(scheduled_ns(100, index + 1, rate), scheduled_ns(100, index, rate));
        EXPECT_EQ(scheduled_ns(100, index, rate) - 100, static_cast<std::int64_t>(index * 1'000'000'000 / rate));
    }
}
TEST(Schedule, InvalidAndOverflowRejected) {
    EXPECT_THROW(scheduled_ns(0, 1, 0), std::invalid_argument);
    EXPECT_THROW(scheduled_ns(0, 10'000'001, 1), std::invalid_argument);
    EXPECT_THROW(scheduled_ns(std::numeric_limits<std::int64_t>::max(), 1, 1), std::overflow_error);
}
TEST(Hdr, EmptyInvalidZeroAndOverflowAreExplicit) {
    Histogram h;
    EXPECT_TRUE(h.json().at("p99_us").is_null());
    h.record_ns(0); h.record_ns(1); h.record_ns(-1);
    h.record_ns(std::numeric_limits<std::int64_t>::max());
    const auto result = h.json();
    EXPECT_EQ(result.at("count").as_int64(), 2);
    EXPECT_EQ(result.at("invalid").as_uint64(), 1);
    EXPECT_EQ(result.at("overflow").as_uint64(), 1);
    EXPECT_EQ(h.percentile_us(100), 1);
}
TEST(Hdr, QuantizationWithinDocumentedPrecision) {
    Histogram h;
    for (int i = 0; i < 1000; ++i) h.record_ns(123'456'000);
    EXPECT_GE(h.percentile_us(99), 123456);
    EXPECT_LT(h.percentile_us(99), 123456 * 1.002);
}
TEST(Trace, CapturesBothClockDomains) {
    const auto a = arrakis::observability::stage_stamp();
    const auto b = arrakis::observability::stage_stamp();
    EXPECT_GT(a.unix_ns, 0);
    EXPECT_GE(b.monotonic_ns, a.monotonic_ns);
}
TEST(Trace, ExternalTimestampHasNoHostMonotonicCoordinate) {
    const auto path = std::filesystem::temp_directory_path() / ("arrakis-external-trace-" + std::to_string(::getpid()));
    const auto* previous_path = std::getenv("ARRAKIS_STAGE_TRACE");
    const std::string saved_path = previous_path ? previous_path : "";
    ::setenv("ARRAKIS_STAGE_TRACE", path.c_str(), 1);
    {
        arrakis::observability::StageTrace trace;
        trace.mark_external("event", "exchange", "provider=finnhub/event_time", 1'700'000'000'000'000'000LL);
        trace.mark_watermark_passed("event", 60'000, 65'000);
    }
    if (previous_path) ::setenv("ARRAKIS_STAGE_TRACE", saved_path.c_str(), 1); else ::unsetenv("ARRAKIS_STAGE_TRACE");
    std::ifstream file(path);
    std::string line;
    ASSERT_TRUE(static_cast<bool>(std::getline(file, line)));
    const auto row = boost::json::parse(line).as_object();
    EXPECT_EQ(row.at("clock_domain").as_string(), "provider=finnhub/event_time");
    EXPECT_EQ(row.at("monotonic_ns").to_number<std::int64_t>(), 0);
    EXPECT_TRUE(row.at("external_time").as_bool());
    ASSERT_TRUE(static_cast<bool>(std::getline(file, line)));
    const auto watermark = boost::json::parse(line).as_object();
    EXPECT_EQ(watermark.at("stage").as_string(), "watermark_passed");
    EXPECT_EQ(watermark.at("event_window_end_ms").to_number<std::uint64_t>(), 60'000);
    EXPECT_EQ(watermark.at("watermark_event_time_ms").to_number<std::uint64_t>(), 65'000);
    file.close();
    std::filesystem::remove(path);
}
TEST(Trace, ConcurrentBoundedWritesPreserveEscapingAndSuppression) {
    // Environment is configured before starting any logger threads.
    const auto path = std::filesystem::temp_directory_path() / ("arrakis-trace-" + std::to_string(::getpid()));
    const auto* previous_path = std::getenv("ARRAKIS_STAGE_TRACE");
    const auto* previous_limit = std::getenv("ARRAKIS_STAGE_TRACE_LIMIT");
    const std::string saved_path = previous_path ? previous_path : "";
    const std::string saved_limit = previous_limit ? previous_limit : "";
    ::setenv("ARRAKIS_STAGE_TRACE", path.c_str(), 1);
    ::setenv("ARRAKIS_STAGE_TRACE_LIMIT", "2", 1);
    {
        arrakis::observability::StageTrace trace;
        std::jthread a([&] { for (int i = 0; i < 5; ++i) trace.mark("quoted\"id", "parse_complete"); });
        std::jthread b([&] { for (int i = 0; i < 5; ++i) trace.mark("quoted\"id", "parse_complete"); });
    }
    if (previous_path) ::setenv("ARRAKIS_STAGE_TRACE", saved_path.c_str(), 1); else ::unsetenv("ARRAKIS_STAGE_TRACE");
    if (previous_limit) ::setenv("ARRAKIS_STAGE_TRACE_LIMIT", saved_limit.c_str(), 1); else ::unsetenv("ARRAKIS_STAGE_TRACE_LIMIT");
    std::ifstream file(path);
    std::string line;
    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(static_cast<bool>(std::getline(file, line)));
        EXPECT_EQ(boost::json::parse(line).as_object().at("event_id").as_string(), "quoted\"id");
    }
    ASSERT_TRUE(static_cast<bool>(std::getline(file, line)));
    const auto summary = boost::json::parse(line).as_object();
    EXPECT_EQ(summary.at("suppressed").to_number<std::uint64_t>(), 8);
    EXPECT_EQ(summary.at("written").to_number<std::uint64_t>(), 2);
    file.close(); std::filesystem::remove(path);
}
