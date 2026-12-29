#include "arrakis/news/aggregation.hpp"
#include "arrakis/news/feature_schema.hpp"
#include "arrakis/news/market_features.hpp"
#include "arrakis/news/market_window.hpp"
#include "arrakis/news/sector_membership.hpp"
#include "arrakis/news/themes.hpp"
#include "arrakis/news/xlk_membership.hpp"

#include <algorithm>
#include <filesystem>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace {
std::int64_t utc_ms(const int year, const unsigned month, const unsigned day, const unsigned hour) {
    using namespace std::chrono;
    const sys_days date{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
    return duration_cast<milliseconds>((date + hours{hour}).time_since_epoch()).count();
}
}  // namespace

TEST(MarketWindowTest, UsesNewYorkMidnightAcrossStandardAndDaylightTime) {
    EXPECT_EQ(arrakis::news::eastern_midnight_unix_ms("2026-01-15"), utc_ms(2026, 1, 15, 5));
    EXPECT_EQ(arrakis::news::eastern_midnight_unix_ms("2026-07-15"), utc_ms(2026, 7, 15, 4));
    EXPECT_EQ(arrakis::news::eastern_midnight_unix_ms("2026-03-08"), utc_ms(2026, 3, 8, 5));
    EXPECT_EQ(arrakis::news::eastern_midnight_unix_ms("2026-11-01"), utc_ms(2026, 11, 1, 4));
    EXPECT_THROW(static_cast<void>(arrakis::news::eastern_midnight_unix_ms("2026-02-30")), std::invalid_argument);
}

TEST(MarketWindowTest, DerivesEachLiveLowerBoundFromItsOwnTradingDate) {
    const arrakis::news::MarketWindow first{1, "2026-11-30", "", false};
    const arrakis::news::MarketWindow next{1, "2026-12-01", "", false};
    const auto first_start = arrakis::news::market_window_start_unix_ms(first);
    const auto next_start = arrakis::news::market_window_start_unix_ms(next);
    EXPECT_LT(first_start, next_start);
    EXPECT_EQ(next_start - first_start, std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::hours{24}).count());
    EXPECT_EQ(arrakis::news::market_window_start_unix_ms(next, first_start), first_start);
}

TEST(MarketWindowTest, RegularSessionIsOpenOnlyDuringNewYorkTradingHours) {
    using namespace std::chrono;
    const auto at = [](const int day, const int utc_hour, const int utc_minute) {
        return arrakis::news::regular_session_open(arrakis::news::market_window_at(
            time_point_cast<milliseconds>(sys_days{year{2026} / 12 / std::chrono::day{static_cast<unsigned>(day)}} +
                                          hours{utc_hour} + minutes{utc_minute})));
    };
    EXPECT_FALSE(at(28, 14, 29));  // 09:29 Monday
    EXPECT_TRUE(at(28, 14, 30));
    EXPECT_TRUE(at(28, 20, 59));
    EXPECT_FALSE(at(28, 21, 0));   // 16:00
    EXPECT_FALSE(at(27, 16, 0));   // Sunday
}

TEST(MarketWindowTest, KnowsScheduledExchangeHolidaysAndEarlyCloses) {
    using namespace std::chrono;
    const std::vector<year_month_day> holidays{
        2026y / 1 / 1, 2026y / 1 / 19, 2026y / 2 / 16, 2026y / 4 / 3, 2026y / 5 / 25,
        2026y / 6 / 19, 2026y / 7 / 3, 2026y / 9 / 7, 2026y / 11 / 26, 2026y / 12 / 25,
        2027y / 1 / 1, 2027y / 1 / 18, 2027y / 2 / 15, 2027y / 3 / 26, 2027y / 5 / 31,
        2027y / 6 / 18, 2027y / 7 / 5, 2027y / 9 / 6, 2027y / 11 / 25, 2027y / 12 / 24};
    std::vector<year_month_day> found;
    for (sys_days date{2026y / 1 / 1}; date <= sys_days{2027y / 12 / 31}; date += days{1})
        if (arrakis::news::us_market_holiday(date)) found.emplace_back(date);
    EXPECT_EQ(found, holidays);
    EXPECT_FALSE(arrakis::news::us_market_holiday(2021y / 12 / 31));  // New Year's Day 2022 was a Saturday

    std::vector<year_month_day> early;
    for (sys_days date{2025y / 1 / 1}; date <= sys_days{2027y / 12 / 31}; date += days{1})
        if (arrakis::news::us_market_early_close(date)) early.emplace_back(date);
    EXPECT_EQ(early, (std::vector<year_month_day>{2025y / 7 / 3, 2025y / 11 / 28, 2025y / 12 / 24,
                                                  2026y / 11 / 27, 2026y / 12 / 24, 2027y / 11 / 26}));

    const auto open_at = [](const sys_days date, const hours utc_hour) {
        return arrakis::news::regular_session_open(
            arrakis::news::market_window_at(time_point_cast<milliseconds>(date + utc_hour)));
    };
    EXPECT_FALSE(open_at(2027y / 1 / 1, hours{16}));
    EXPECT_TRUE(open_at(2026y / 12 / 24, hours{17}));   // 12:00
    EXPECT_FALSE(open_at(2026y / 12 / 24, hours{18}));  // 13:00
}

TEST(MarketWindowTest, AlignsCurrentCutoffAndWeekendToTheLastTradingSession) {
    using namespace std::chrono;
    const auto during_session = arrakis::news::market_window_at(
        sys_time<milliseconds>{milliseconds{utc_ms(2026, 7, 17, 15)}});
    EXPECT_EQ(during_session.trading_date, "2026-07-17");
    EXPECT_EQ(during_session.cutoff_unix_ms, utc_ms(2026, 7, 17, 15));
    EXPECT_EQ(during_session.cutoff_iso, "2026-07-17T15:00:00Z");
    EXPECT_FALSE(during_session.session_closed);

    const auto after_close = arrakis::news::market_window_at(
        sys_time<milliseconds>{milliseconds{utc_ms(2026, 7, 17, 21)}});
    EXPECT_EQ(after_close.trading_date, "2026-07-17");
    EXPECT_EQ(after_close.cutoff_unix_ms, utc_ms(2026, 7, 17, 20));
    EXPECT_EQ(after_close.cutoff_iso, "2026-07-17T20:00:00Z");
    EXPECT_TRUE(after_close.session_closed);

    const auto weekend = arrakis::news::market_window_at(
        sys_time<milliseconds>{milliseconds{utc_ms(2026, 7, 18, 15)}});
    EXPECT_EQ(weekend.trading_date, "2026-07-17");
    EXPECT_EQ(weekend.cutoff_unix_ms, utc_ms(2026, 7, 17, 20));
    EXPECT_TRUE(weekend.session_closed);
}

TEST(FeatureSchemaTest, HashesTheExactOrderedFeatureNames) {
    EXPECT_EQ(arrakis::news::combined_feature_names_sha256(),
              "18245b973b202619d0aa9212eaf4d43ce58966e3b173fc66858760b915cf0830");
    EXPECT_EQ(arrakis::news::feature_names_sha256(arrakis::news::combined_feature_names()),
              arrakis::news::combined_feature_names_sha256());
}

TEST(SectorMembershipTest, AppliesOnlyFilingsAvailableBeforeTheTradingDate) {
    const auto resolver = arrakis::news::SectorMembershipResolver::from_csv_text(
        "sector,symbol,effective_from,available_from,effective_to,weight,source\n"
        "XLK,AAA,2019-12-31,2020-02-01,2099-12-31,1.25,SEC-2019q4\n"
        "XLK,BBB,2019-12-31,2020-02-01,2099-12-31,2.50,SEC-2019q4\n"
        "XLK,BBB,2020-03-31,2020-05-01,2099-12-31,3.00,SEC-2020q1\n"
        "XLF,CCC,2019-12-31,2020-02-01,2099-12-31,4.00,SEC-2019q4\n");

    EXPECT_FALSE(resolver.weight_available_before("XLK", "AAA", "2020-02-01").has_value());
    EXPECT_DOUBLE_EQ(*resolver.weight_available_before("XLK", "AAA", "2020-02-03"), 1.25);
    EXPECT_DOUBLE_EQ(*resolver.weight_available_before("XLK", "AAA", "2020-04-30"), 1.25);
    EXPECT_DOUBLE_EQ(*resolver.weight_available_before("XLK", "BBB", "2020-05-01"), 2.50);
    EXPECT_FALSE(resolver.weight_available_before("XLK", "AAA", "2020-05-04").has_value());
    EXPECT_DOUBLE_EQ(*resolver.weight_available_before("XLK", "BBB", "2020-05-04"), 3.00);
    EXPECT_DOUBLE_EQ(*resolver.weight_available_before("XLF", "CCC", "2020-02-03"), 4.00);
}

TEST(SectorMembershipTest, RejectsInvalidWeightsAndNonSentinelIntervals) {
    EXPECT_THROW(
        static_cast<void>(arrakis::news::SectorMembershipResolver::from_csv_text(
            "sector,symbol,effective_from,available_from,effective_to,weight,source\n"
            "XLK,AAA,2020-01-01,2020-01-02,2099-12-31,101,SEC\n")),
        std::runtime_error);
    EXPECT_THROW(
        static_cast<void>(arrakis::news::SectorMembershipResolver::from_csv_text(
            "sector,symbol,effective_from,available_from,effective_to,weight,source\n"
            "XLK,AAA,2020-01-01,2020-01-02,2021-01-01,1,SEC\n")),
        std::runtime_error);
}

TEST(SectorMembershipTest, LoadsTheVersionedSECHistoryAndRejectsStaleSnapshots) {
    const auto history = arrakis::news::SectorMembershipResolver::from_csv(
        std::filesystem::path{ARRAKIS_BACKEND_SOURCE_DIR} /
        "data/metadata/sector_holdings_history.csv");
    EXPECT_NE(history.latest_snapshot("XLK"), nullptr);
    const auto aapl_weight = history.weight_available_before("XLK", "AAPL", "2020-03-01");
    ASSERT_TRUE(aapl_weight.has_value());
    EXPECT_NEAR(*aapl_weight, 19.71343990177, 1.0e-10);
    EXPECT_EQ(history.snapshot_available_before("XLK", "2024-06-01"), nullptr);
    EXPECT_EQ(history.snapshot_available_before("XLK", "2020-02-31"), nullptr);
}

TEST(NewsPointInTimeTest, ExcludesArticlesAfterCutoff) {
    arrakis::news::Article before; before.article_id = "before"; before.published_at_unix_ms = 100;
    arrakis::news::Article after = before; after.article_id = "after"; after.published_at_unix_ms = 101;
    EXPECT_TRUE(arrakis::news::eligible_at_cutoff(before, 100));
    EXPECT_FALSE(arrakis::news::eligible_at_cutoff(after, 100));
}

TEST(NewsAggregationTest, IsDeterministicAndProducesFixedVector) {
    arrakis::news::EnrichedArticle item;
    item.article.article_id = "article-1"; item.article.published_at_unix_ms = 100; item.article.normalized_content_hash = "hash"; item.article.source_id = "source"; item.sector_related = true;
    item.feature.article_id = "article-1"; item.feature.positive_probability = 0.7; item.feature.neutral_probability = 0.2; item.feature.negative_probability = 0.1; item.feature.sentiment_score = 0.6; item.feature.pooled_embedding = {1, 2, 3};
    const auto first = arrakis::news::aggregate_daily("2026-07-28", 200, {item});
    const auto second = arrakis::news::aggregate_daily("2026-07-28", 200, {item});
    EXPECT_EQ(first.values.size(), 27);
    EXPECT_EQ(first.to_json(), second.to_json());
    EXPECT_DOUBLE_EQ(first.values[4], 0.6);
    EXPECT_EQ(first.coverage_status, "complete");
}

TEST(NewsAggregationTest, EmptyNewsIsExplicit) {
    const auto result = arrakis::news::aggregate_daily("2026-07-28", 200, {});
    EXPECT_EQ(result.coverage_status, "empty");
    EXPECT_EQ(result.values[0], 0.0);
}

TEST(NewsThemeTest, FindsVersionedKeywordEvidenceWithoutSubstringMatches) {
    const auto themes = arrakis::news::extract_article_themes(
        "Cloud demand and AI chip sales rise",
        "<p>Large language model deployments lift data center spending.</p>");
    ASSERT_EQ(themes.size(), 3U);
    EXPECT_EQ(themes[0].theme, "artificial_intelligence");
    EXPECT_EQ(themes[0].matched_terms, (std::vector<std::string>{"ai", "large language model"}));
    EXPECT_EQ(themes[1].theme, "semiconductors");
    EXPECT_EQ(themes[1].matched_terms, (std::vector<std::string>{"chip"}));
    EXPECT_EQ(themes[2].theme, "cloud_computing");
    EXPECT_EQ(themes[2].matched_terms, (std::vector<std::string>{"cloud", "data center"}));
    EXPECT_TRUE(arrakis::news::extract_article_themes("The company said results improved", "").empty());
    EXPECT_EQ(arrakis::news::kNewsThemeMethodologyVersion, "headline-body-keyword-themes-v1");
}

TEST(NewsThemeTest, AggregatesDeterministicallyWithSupportingArticlesAndSentiment) {
    const auto first_themes = arrakis::news::extract_article_themes("Cloud demand grows", "");
    const auto second_themes = arrakis::news::extract_article_themes("AI workloads move to cloud", "");
    const auto aggregate = arrakis::news::aggregate_news_themes({
        {"article-b", 0.4, second_themes}, {"article-a", -0.2, first_themes}});
    ASSERT_EQ(aggregate.size(), 2U);
    EXPECT_EQ(aggregate[0].theme, "cloud_computing");
    EXPECT_EQ(aggregate[0].article_ids, (std::vector<std::string>{"article-a", "article-b"}));
    EXPECT_NEAR(aggregate[0].mean_sentiment_score, 0.1, 1.0e-12);
    EXPECT_EQ(aggregate[1].theme, "artificial_intelligence");
    EXPECT_EQ(aggregate[1].article_ids, (std::vector<std::string>{"article-b"}));
}

TEST(MarketFeatureTest, UsesRealVolatilityAndNonProxyRsi) {
    std::vector<arrakis::news::MarketDay> xlk_days;
    std::vector<arrakis::news::MarketDay> spy_days;
    for (int index = 0; index <= 14; ++index) {
        const auto date = "2020-01-" + std::string{index < 9 ? "0" : ""} + std::to_string(index + 1);
        const auto xlk_close = index == 14 ? 110.0 : 100.0;
        xlk_days.push_back({date, xlk_close, 1000.0});
        spy_days.push_back({date, 200.0, 2000.0});
    }

    const auto result = arrakis::news::market_feature_vector(xlk_days, spy_days, "2020-01-15");
    ASSERT_TRUE(result.has_value());
    ASSERT_EQ(result->size(), 9U);
    EXPECT_DOUBLE_EQ((*result)[6], 100.0);  // RSI reaches 100 with no losses.

    const auto last_log_return = std::log(1.1);
    const auto mean = last_log_return / 6.0;
    const auto expected_volatility = std::sqrt(
        ((last_log_return - mean) * (last_log_return - mean) + 5.0 * mean * mean) / 5.0);
    EXPECT_NEAR((*result)[3], expected_volatility, 1.0e-12);
    EXPECT_NE((*result)[6], std::clamp(50.0 + 10.0 * (*result)[0], 0.0, 100.0));
}

TEST(MarketFeatureTest, ConstantPricesProduceNeutralRsiAndZeroVolatility) {
    std::vector<arrakis::news::MarketDay> xlk_days;
    std::vector<arrakis::news::MarketDay> spy_days;
    for (int index = 0; index <= 14; ++index) {
        const auto date = "2020-02-" + std::string{index < 9 ? "0" : ""} + std::to_string(index + 1);
        xlk_days.push_back({date, 100.0, 1000.0});
        spy_days.push_back({date, 200.0, 2000.0});
    }
    const auto result = arrakis::news::market_feature_vector(xlk_days, spy_days, "2020-02-15");
    ASSERT_TRUE(result.has_value());
    EXPECT_DOUBLE_EQ((*result)[3], 0.0);
    EXPECT_DOUBLE_EQ((*result)[6], 50.0);
}

namespace {
arrakis::news::EnrichedArticle article_at(std::string id, std::int64_t published_at_unix_ms) {
    arrakis::news::EnrichedArticle item;
    item.article.article_id = id;
    item.article.published_at_unix_ms = published_at_unix_ms;
    item.article.normalized_content_hash = "hash";
    item.article.source_id = "source";
    item.sector_related = true;
    item.holding_related = true;
    item.feature.article_id = std::move(id);
    item.feature.positive_probability = 0.5;
    item.feature.neutral_probability = 0.3;
    item.feature.negative_probability = 0.2;
    item.feature.sentiment_score = 0.3;
    item.feature.pooled_embedding = {1, 2, 3};
    return item;
}
}  // namespace

TEST(NewsPointInTimeTest, WindowBoundExcludesArticlesBeforeTheTradingDay) {
    const auto item = article_at("in-window", 500);
    EXPECT_TRUE(arrakis::news::eligible_in_window(item.article, 400, 600));
    EXPECT_FALSE(arrakis::news::eligible_in_window(item.article, 501, 600));
    EXPECT_FALSE(arrakis::news::eligible_in_window(item.article, 400, 499));
    // The lower bound is inclusive, so an article published exactly at the
    // window start belongs to that day.
    EXPECT_TRUE(arrakis::news::eligible_in_window(item.article, 500, 600));
}

TEST(NewsAggregationTest, WindowStartBoundsTheAggregateToOneTradingDay) {
    // Train/serve parity: build_xlk_combined_dataset groups training articles by
    // their own calendar date, so a training row aggregates exactly one day.
    // news-ingestion republishes NEWS_POLL_LOOKBACK_DAYS of history each run, so
    // without a lower bound the live article_count counts several days.
    const std::vector<arrakis::news::EnrichedArticle> articles{
        article_at("two-days-ago", 100),
        article_at("yesterday", 200),
        article_at("today-morning", 320),
        article_at("today-noon", 360),
    };

    const auto unbounded = arrakis::news::aggregate_daily("2026-07-28", 400, articles);
    EXPECT_DOUBLE_EQ(unbounded.values[0], 4.0);

    const auto bounded = arrakis::news::aggregate_daily("2026-07-28", 400, articles, 300);
    EXPECT_DOUBLE_EQ(bounded.values[0], 2.0);
    // abnormal_news_volume tracks the same count and must move with it.
    EXPECT_DOUBLE_EQ(bounded.values[11], 2.0);
}

TEST(NewsAggregationTest, DefaultWindowStartPreservesBatchBuilderBehaviour) {
    // The batch builder calls the three-argument overload. Its results must not
    // change: a default of 0 means "no lower bound".
    const std::vector<arrakis::news::EnrichedArticle> articles{
        article_at("a", 1), article_at("b", 2)};
    const auto implicit_bound = arrakis::news::aggregate_daily("2026-07-28", 400, articles);
    const auto explicit_zero = arrakis::news::aggregate_daily("2026-07-28", 400, articles, 0);
    EXPECT_EQ(implicit_bound.to_json(), explicit_zero.to_json());
}

// --- Point-in-time XLK membership -------------------------------------------

namespace {

// Three quarterly snapshots. ZZZ is present in the first two and then vanishes
// (a real deletion). GAPCO is present in the first, absent in the second, and
// back in the third (CSCO behaves exactly like this in the real file).
constexpr std::string_view kHistory =
    "symbol,effective_from,effective_to,weight,source\n"
    "AAPL,2019-09-30,2099-12-31,17.5,SEC-NPORT-2019q4\n"
    "AAPL,2019-09-30,2099-12-31,17.5,SEC-NPORT-2019q4\n"
    "ZZZ,2019-09-30,2099-12-31,2.0,SEC-NPORT-2019q4\n"
    "GAPCO,2019-09-30,2099-12-31,1.0,SEC-NPORT-2019q4\n"
    "AAPL,2019-12-31,2099-12-31,19.7,SEC-NPORT-2020q1\n"
    "ZZZ,2019-12-31,2099-12-31,1.5,SEC-NPORT-2020q1\n"
    "AAPL,2020-03-31,2099-12-31,19.4,SEC-NPORT-2020q2\n"
    "GAPCO,2020-03-31,2099-12-31,1.2,SEC-NPORT-2020q2\n";

arrakis::news::XlkMembershipResolver resolver() {
    return arrakis::news::XlkMembershipResolver::from_csv_text(kHistory);
}

std::vector<std::string> symbols_on(const std::string_view date) {
    const auto history = resolver();  // must outlive the returned reference
    std::vector<std::string> output;
    for (const auto& member : history.constituents_on(date)) output.push_back(member.symbol);
    return output;
}

}  // namespace

TEST(XlkMembershipTest, ReturnsNothingBeforeTheFirstSnapshot) {
    // No survivorship fallback to current holdings: the answer is "unknown/empty",
    // never "whatever is in the fund today".
    EXPECT_TRUE(symbols_on("2019-09-29").empty());
    EXPECT_TRUE(symbols_on("2015-01-01").empty());
    EXPECT_FALSE(resolver().held_on("AAPL", "2019-09-29"));
    EXPECT_FALSE(resolver().governing_snapshot("2019-09-29").has_value());
    EXPECT_EQ(resolver().first_snapshot_date(), "2019-09-30");
}

TEST(XlkMembershipTest, SnapshotAppliesInclusiveFromItsEffectiveDate) {
    EXPECT_EQ(symbols_on("2019-09-30"), (std::vector<std::string>{"AAPL", "GAPCO", "ZZZ"}));
    EXPECT_EQ(resolver().governing_snapshot("2019-09-30").value(), "2019-09-30");
    EXPECT_EQ(resolver().governing_snapshot("2019-12-30").value(), "2019-09-30");
}

TEST(XlkMembershipTest, StrictLookupDoesNotUseSameDayFiling) {
    const auto history = resolver();
    EXPECT_TRUE(history.held_on("AAPL", "2019-09-30"));
    EXPECT_FALSE(history.held_strictly_before("AAPL", "2019-09-30"));
    EXPECT_EQ(history.governing_snapshot_strictly_before("2019-09-30"), std::nullopt);
    EXPECT_TRUE(history.held_strictly_before("AAPL", "2019-12-30"));
    EXPECT_EQ(
        history.governing_snapshot_strictly_before("2019-12-30").value(),
        "2019-09-30"
    );
    EXPECT_TRUE(history.held_strictly_before("ZZZ", "2020-01-02"));
    EXPECT_FALSE(history.held_strictly_before("GAPCO", "2020-01-02"));
}

TEST(XlkMembershipTest, NextSnapshotSupersedesOnItsOwnDate) {
    EXPECT_EQ(resolver().governing_snapshot("2019-12-31").value(), "2019-12-31");
    EXPECT_DOUBLE_EQ(resolver().weight_on("AAPL", "2019-12-30").value(), 17.5);
    EXPECT_DOUBLE_EQ(resolver().weight_on("AAPL", "2019-12-31").value(), 19.7);
}

TEST(XlkMembershipTest, DeletionTakesEffectAtTheNextSnapshotNotTheNextRowForThatSymbol) {
    // ZZZ's last row is 2019-12-31 with the 2099-12-31 sentinel. Trusting that
    // column, or extending the last per-symbol row forward, would keep ZZZ in
    // the fund forever.
    EXPECT_TRUE(resolver().held_on("ZZZ", "2019-12-31"));
    EXPECT_TRUE(resolver().held_on("ZZZ", "2020-03-30"));
    EXPECT_FALSE(resolver().held_on("ZZZ", "2020-03-31"));
    EXPECT_FALSE(resolver().held_on("ZZZ", "2026-08-08"));
}

TEST(XlkMembershipTest, ReentryLeavesARealGap) {
    // GAPCO is missing from the 2019-12-31 filing, so it is not a constituent
    // for that entire quarter even though it returns later.
    EXPECT_TRUE(resolver().held_on("GAPCO", "2019-09-30"));
    EXPECT_FALSE(resolver().held_on("GAPCO", "2019-12-31"));
    EXPECT_FALSE(resolver().held_on("GAPCO", "2020-03-30"));
    EXPECT_TRUE(resolver().held_on("GAPCO", "2020-03-31"));
}

TEST(XlkMembershipTest, LastSnapshotIsCarriedForwardAndFlagged) {
    EXPECT_EQ(resolver().last_snapshot_date(), "2020-03-31");
    EXPECT_EQ(symbols_on("2026-08-08"), (std::vector<std::string>{"AAPL", "GAPCO"}));
    EXPECT_TRUE(resolver().is_extrapolated_forward("2020-03-31"));
    EXPECT_TRUE(resolver().is_extrapolated_forward("2026-08-08"));
    EXPECT_FALSE(resolver().is_extrapolated_forward("2020-03-30"));
}

TEST(XlkMembershipTest, IdenticalDuplicateRowsAreDedupedAndConflictsRejected) {
    EXPECT_EQ(std::ranges::count(symbols_on("2019-09-30"), "AAPL"), 1);
    EXPECT_THROW(
        static_cast<void>(arrakis::news::XlkMembershipResolver::from_csv_text(
            "symbol,effective_from,effective_to,weight,source\n"
            "AAPL,2019-09-30,2099-12-31,17.5,a\n"
            "AAPL,2019-09-30,2099-12-31,18.5,a\n"
        )),
        arrakis::news::MembershipDataError
    );
}

TEST(XlkMembershipTest, RejectsAnEffectiveToThatIsNotTheIgnoredSentinel) {
    // effective_to carries no information today. If it ever does, fail loudly
    // rather than keep ignoring it.
    EXPECT_THROW(
        static_cast<void>(arrakis::news::XlkMembershipResolver::from_csv_text(
            "symbol,effective_from,effective_to,weight,source\n"
            "AAPL,2019-09-30,2020-06-30,17.5,a\n"
        )),
        arrakis::news::MembershipDataError
    );
}

TEST(XlkMembershipTest, RejectsMalformedInput) {
    EXPECT_THROW(
        static_cast<void>(arrakis::news::XlkMembershipResolver::from_csv_text("wrong,header\n")),
        arrakis::news::MembershipDataError
    );
    EXPECT_THROW(
        static_cast<void>(arrakis::news::XlkMembershipResolver::from_csv_text(
            "symbol,effective_from,effective_to,weight,source\n"
        )),
        arrakis::news::MembershipDataError
    );
    EXPECT_THROW(
        static_cast<void>(arrakis::news::XlkMembershipResolver::from_csv_text(
            "symbol,effective_from,effective_to,weight,source\n"
            "AAPL,2019-9-30,2099-12-31,17.5,a\n"
        )),
        arrakis::news::MembershipDataError
    );
}

TEST(XlkMembershipTest, FiltersFilingArtifactTickersFromPolling) {
    EXPECT_TRUE(arrakis::news::is_pollable_ticker("MSFT"));
    EXPECT_TRUE(arrakis::news::is_pollable_ticker("NVDA"));
    EXPECT_FALSE(arrakis::news::is_pollable_ticker("HPE-PC"));
    EXPECT_FALSE(arrakis::news::is_pollable_ticker("ORCL-PD"));
    EXPECT_FALSE(arrakis::news::is_pollable_ticker(""));
}

TEST(XlkMembershipTest, ResolvesTheRealHoldingsFileWhenAvailable) {
    const auto path = arrakis::news::XlkMembershipResolver::default_history_path();
    if (!std::filesystem::exists(path)) GTEST_SKIP() << "holdings history not found at " << path;
    const auto history = arrakis::news::XlkMembershipResolver::from_csv(path);
    EXPECT_EQ(history.first_snapshot_date(), "2019-09-30");
    EXPECT_TRUE(history.constituents_on("2019-09-29").empty());
    EXPECT_EQ(history.constituents_on("2019-09-30").size(), 46);  // 47 rows, one AAPL duplicate
    EXPECT_TRUE(history.held_on("MSFT", "2019-09-30"));
    // CSCO is absent from the 2021-03-31 through 2021-12-31 filings.
    EXPECT_TRUE(history.held_on("CSCO", "2020-12-31"));
    EXPECT_FALSE(history.held_on("CSCO", "2021-06-30"));
    EXPECT_TRUE(history.held_on("CSCO", "2022-03-31"));
    // V and MA leave the fund after the 2022-12-31 filing and must not persist.
    EXPECT_TRUE(history.held_on("V", "2022-12-31"));
    EXPECT_FALSE(history.held_on("V", "2023-03-31"));
    EXPECT_FALSE(history.held_on("MA", "2023-03-31"));
}
