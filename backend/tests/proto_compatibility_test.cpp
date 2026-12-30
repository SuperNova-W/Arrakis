#include "trade_event.pb.h"
#include "trade_event_compat.pb.h"
#include "news_daily_features.pb.h"
#include "research_events_compat.pb.h"
#include "research_signal.pb.h"
#include "market_bar.pb.h"
#include "feature_event.pb.h"
#include "late_trade_event.pb.h"
#include "late_trade_event_compat.pb.h"

#include <gtest/gtest.h>

#include <string>

TEST(TradeEventSchemaCompatibilityTest, CurrentReaderAcceptsTheEarlierV1WireShape) {
    market::events::compat::v1::TradeEvent older;
    older.mutable_metadata()->set_event_id("fixture-1");
    older.mutable_metadata()->set_event_time_unix_ms(1'800'000'000'000);
    older.set_symbol("XLK");
    older.set_price(100.25);
    older.set_volume(7.0);
    older.set_source_timestamp_unix_ms(1'800'000'000'000);
    older.set_received_timestamp_unix_ms(1'800'000'000'010);
    older.set_source("fixture");

    std::string wire;
    ASSERT_TRUE(older.SerializeToString(&wire));

    market::events::v1::TradeEvent current;
    ASSERT_TRUE(current.ParseFromString(wire));
    EXPECT_EQ(current.metadata().event_id(), "fixture-1");
    EXPECT_EQ(current.symbol(), "XLK");
    EXPECT_DOUBLE_EQ(current.price(), 100.25);
    EXPECT_DOUBLE_EQ(current.volume(), 7.0);
    EXPECT_TRUE(current.trade_conditions().empty());
}

TEST(TradeEventSchemaCompatibilityTest, EarlierReaderIgnoresTheAdditiveCurrentField) {
    market::events::v1::TradeEvent current;
    current.mutable_metadata()->set_event_id("fixture-2");
    current.set_symbol("XLF");
    current.set_price(41.5);
    current.set_volume(3.0);
    current.set_source_timestamp_unix_ms(1'800'000'000'100);
    current.set_received_timestamp_unix_ms(1'800'000'000'110);
    current.set_source("fixture");
    current.add_trade_conditions("@P");

    std::string wire;
    ASSERT_TRUE(current.SerializeToString(&wire));

    market::events::compat::v1::TradeEvent older;
    ASSERT_TRUE(older.ParseFromString(wire));
    EXPECT_EQ(older.metadata().event_id(), "fixture-2");
    EXPECT_EQ(older.symbol(), "XLF");
    EXPECT_DOUBLE_EQ(older.price(), 41.5);
    EXPECT_DOUBLE_EQ(older.volume(), 3.0);
    EXPECT_EQ(older.source(), "fixture");
}

TEST(LateTradeEventSchemaCompatibilityTest, CurrentReaderAcceptsEarlierV1Shape) {
    market::events::compat::v1::LateTradeEvent older;
    older.mutable_metadata()->set_event_id("legacy-late-1");
    older.set_symbol("XLK");
    older.set_trade_event_id("trade-1");
    older.set_source_timestamp_unix_ms(1'800'000'000'000);
    older.set_reason("bar already finalized");
    std::string wire;
    ASSERT_TRUE(older.SerializeToString(&wire));
    market::events::v1::LateTradeEvent current;
    ASSERT_TRUE(current.ParseFromString(wire));
    EXPECT_EQ(current.metadata().event_id(), "legacy-late-1");
    EXPECT_EQ(current.symbol(), "XLK");
    EXPECT_TRUE(current.original_payload().empty());
    EXPECT_TRUE(current.source_topic().empty());
}

TEST(LateTradeEventSchemaCompatibilityTest, LegacyReaderIgnoresAdditiveSourceFields) {
    market::events::v1::LateTradeEvent current;
    current.mutable_metadata()->set_event_id("late-v2");
    current.set_symbol("XLK");
    current.set_trade_event_id("trade-2");
    current.set_source_timestamp_unix_ms(1'800'000'000'000);
    current.set_reason("finalized");
    current.set_original_payload("raw");
    current.set_source_topic("market.raw.trades");
    current.set_source_partition(2);
    current.set_source_offset(17);
    current.set_source_key("XLK");
    current.set_late_output_id("late-v2");
    current.set_finalized_window_start_unix_ms(1'800'000'000'000);
    current.set_finalized_window_end_unix_ms(1'800'000'060'000);
    current.set_watermark_unix_ms(1'800'000'065'000);
    std::string wire;
    ASSERT_TRUE(current.SerializeToString(&wire));
    market::events::compat::v1::LateTradeEvent older;
    ASSERT_TRUE(older.ParseFromString(wire));
    EXPECT_EQ(older.metadata().event_id(), "late-v2");
    EXPECT_EQ(older.trade_event_id(), "trade-2");
}

TEST(NewsDailyFeaturesSchemaCompatibilityTest, CurrentReaderAcceptsTheEarlierWireShape) {
    market::events::compat::v1::NewsDailyFeatures older;
    older.mutable_metadata()->set_event_id("daily-v1");
    older.mutable_metadata()->set_event_time_unix_ms(1'800'000'000'000);
    older.set_symbol("XLK");
    older.set_trading_date("2027-01-15");
    older.set_cutoff_unix_ms(1'800'000'000'000);
    older.set_window_start_unix_ms(1'799'971'200'000);
    older.set_run_kind("post_close");
    older.set_coverage_status("complete");
    older.set_article_count(1);
    older.set_feature_schema_hash("schema-v1");
    older.add_feature_names("sentiment_score");
    older.add_feature_values(0.25);

    std::string wire;
    ASSERT_TRUE(older.SerializeToString(&wire));
    market::events::v1::NewsDailyFeatures current;
    ASSERT_TRUE(current.ParseFromString(wire));
    EXPECT_EQ(current.metadata().event_id(), "daily-v1");
    EXPECT_EQ(current.symbol(), "XLK");
    EXPECT_EQ(current.feature_names(0), "sentiment_score");
    EXPECT_DOUBLE_EQ(current.feature_values(0), 0.25);
    EXPECT_TRUE(current.feature_names_sha256().empty());
}

TEST(NewsDailyFeaturesSchemaCompatibilityTest, EarlierReaderIgnoresTheAdditiveCurrentField) {
    market::events::v1::NewsDailyFeatures current;
    current.mutable_metadata()->set_event_id("daily-v2");
    current.set_symbol("XLF");
    current.set_trading_date("2027-01-15");
    current.add_feature_names("sentiment_score");
    current.add_feature_values(-0.5);
    current.set_feature_names_sha256("sha256-v2");

    std::string wire;
    ASSERT_TRUE(current.SerializeToString(&wire));
    market::events::compat::v1::NewsDailyFeatures older;
    ASSERT_TRUE(older.ParseFromString(wire));
    EXPECT_EQ(older.metadata().event_id(), "daily-v2");
    EXPECT_EQ(older.symbol(), "XLF");
    EXPECT_DOUBLE_EQ(older.feature_values(0), -0.5);
}

TEST(ResearchSignalSchemaCompatibilityTest, OlderReaderIgnoresAddedHoldingsAndThemeEvidence) {
    market::events::v1::ResearchSignal current;
    current.mutable_metadata()->set_event_id("signal-v2");
    current.set_symbol("XLK");
    current.set_trading_date("2027-01-15");
    current.set_direction("Neutral");
    current.set_probability_positive_return(0.52);
    current.set_feature_names_sha256("features-v2");
    current.set_holding_membership_status("partial_sec_nport_symbol_mapping");
    auto* holding = current.add_affected_holdings();
    holding->set_symbol("MSFT");
    holding->set_weight_percent(24.5);
    auto* theme = current.add_supporting_themes();
    theme->set_theme("cloud_computing");
    theme->set_label("Cloud computing");
    theme->add_article_ids("article-1");
    theme->add_matched_terms("cloud");
    theme->set_article_count(1);
    current.set_theme_methodology_version("headline-body-keyword-themes-v1");
    current.set_theme_coverage_status("available");

    std::string wire;
    ASSERT_TRUE(current.SerializeToString(&wire));
    market::events::compat::v1::ResearchSignal older;
    ASSERT_TRUE(older.ParseFromString(wire));
    EXPECT_EQ(older.metadata().event_id(), "signal-v2");
    EXPECT_EQ(older.symbol(), "XLK");
    EXPECT_EQ(older.direction(), "Neutral");
    EXPECT_DOUBLE_EQ(older.probability_positive_return(), 0.52);
    EXPECT_EQ(older.feature_names_sha256(), "features-v2");
}

TEST(ResearchSignalSchemaCompatibilityTest, CurrentReaderAcceptsAnEarlierSignal) {
    market::events::compat::v1::ResearchSignal older;
    older.mutable_metadata()->set_event_id("signal-v1");
    older.set_symbol("XLF");
    older.set_trading_date("2027-01-15");
    older.set_direction("Bullish");
    older.set_model_direction("Bullish");
    older.set_probability_positive_return(0.61);
    older.mutable_article_citations()->Add()->set_article_id("article-1");

    std::string wire;
    ASSERT_TRUE(older.SerializeToString(&wire));
    market::events::v1::ResearchSignal current;
    ASSERT_TRUE(current.ParseFromString(wire));
    EXPECT_EQ(current.metadata().event_id(), "signal-v1");
    EXPECT_EQ(current.symbol(), "XLF");
    EXPECT_EQ(current.article_citations(0).article_id(), "article-1");
    EXPECT_TRUE(current.affected_holdings().empty());
    EXPECT_TRUE(current.supporting_themes().empty());
}

TEST(MarketBarSchemaCompatibilityTest, AdditiveReceiveBoundsAreBackwardCompatible) {
    market::events::v1::MarketBar current;
    current.mutable_metadata()->set_event_id("bar-v2");
    current.mutable_metadata()->set_schema_version("market-bar-v1");
    current.set_symbol("XLK");
    current.set_interval("5m");
    current.set_bar_start_unix_ms(1'800'000'000'000);
    current.set_bar_end_unix_ms(1'800'000'300'000);
    current.set_close(100.0);
    current.set_source_min_received_timestamp_unix_ms(1'800'000'010'000);
    current.set_source_max_received_timestamp_unix_ms(1'800'000'020'000);

    std::string wire;
    ASSERT_TRUE(current.SerializeToString(&wire));
    market::events::compat::v1::MarketBar earlier;
    ASSERT_TRUE(earlier.ParseFromString(wire));
    EXPECT_EQ(earlier.symbol(), "XLK");
    EXPECT_EQ(earlier.interval(), "5m");
    EXPECT_DOUBLE_EQ(earlier.close(), 100.0);

    market::events::compat::v1::MarketBar old_message;
    old_message.mutable_metadata()->set_event_id("bar-v1");
    old_message.set_symbol("XLF");
    old_message.set_interval("5m");
    old_message.set_close(40.0);
    ASSERT_TRUE(old_message.SerializeToString(&wire));
    market::events::v1::MarketBar current_reader;
    ASSERT_TRUE(current_reader.ParseFromString(wire));
    EXPECT_EQ(current_reader.symbol(), "XLF");
    EXPECT_EQ(current_reader.source_min_received_timestamp_unix_ms(), 0);
    EXPECT_EQ(current_reader.source_max_received_timestamp_unix_ms(), 0);
}

TEST(FeatureEventSchemaCompatibilityTest, AdditiveReceiveBoundsAreBackwardCompatible) {
    market::features::v1::FeatureEvent current;
    current.set_event_id("feature-v2");
    current.set_source_bar_event_id("XLK:5m:1800000000000");
    current.set_target_symbol("XLK");
    current.set_event_time_unix_ms(1'800'000'300'000);
    current.set_feature_version("sector-features-v1");
    current.set_feature_schema_hash("schema-v1");
    current.set_source_min_received_timestamp_unix_ms(1'800'000'010'000);
    current.set_source_max_received_timestamp_unix_ms(1'800'000'020'000);

    std::string wire;
    ASSERT_TRUE(current.SerializeToString(&wire));
    market::events::compat::v1::FeatureEvent earlier;
    ASSERT_TRUE(earlier.ParseFromString(wire));
    EXPECT_EQ(earlier.event_id(), "feature-v2");
    EXPECT_EQ(earlier.target_symbol(), "XLK");

    market::events::compat::v1::FeatureEvent old_message;
    old_message.set_event_id("feature-v1");
    old_message.set_target_symbol("XLF");
    old_message.set_feature_version("sector-features-v1");
    old_message.set_feature_schema_hash("schema-v1");
    ASSERT_TRUE(old_message.SerializeToString(&wire));
    market::features::v1::FeatureEvent current_reader;
    ASSERT_TRUE(current_reader.ParseFromString(wire));
    EXPECT_EQ(current_reader.event_id(), "feature-v1");
    EXPECT_EQ(current_reader.source_min_received_timestamp_unix_ms(), 0);
    EXPECT_EQ(current_reader.source_max_received_timestamp_unix_ms(), 0);
}
