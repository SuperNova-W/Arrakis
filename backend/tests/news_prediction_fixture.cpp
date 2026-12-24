#include "arrakis/news/feature_schema.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "news_daily_features.pb.h"
#include "research_signal.pb.h"

#include <boost/json.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::vector<std::byte> bytes(const std::string& value) {
    const auto source = std::as_bytes(std::span{value.data(), value.size()});
    return {source.begin(), source.end()};
}
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    try {
        std::ifstream input(argv[2]);
        if (!input) throw std::runtime_error("could not open checked-in XGBoost feature fixture");
        const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto fixture = boost::json::parse(text).as_object();
        const auto& feature_object = fixture.at("features").as_object();
        const auto& values = feature_object.at("values").as_array();
        const auto expected_probability = fixture.at("expected_probability").to_number<double>();
        if (values.size() != arrakis::news::kCombinedFeatureCount) {
            throw std::runtime_error("checked-in feature fixture has the wrong schema size");
        }

        ::market::events::v1::NewsDailyFeatures event;
        auto* metadata = event.mutable_metadata();
        metadata->set_event_id("news-prediction-integration-fixture");
        metadata->set_producer("news-prediction-fixture");
        metadata->set_schema_version("news-daily-features-v1");
        const std::string trading_date(fixture.at("date").as_string());
        constexpr std::int64_t cutoff_unix_ms = 1703797200000LL;  // 2023-12-28 16:00 ET
        constexpr std::int64_t window_start_unix_ms = 1703739600000LL;  // 2023-12-28 00:00 ET
        metadata->set_event_time_unix_ms(cutoff_unix_ms);
        metadata->set_produced_time_unix_ms(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        event.set_symbol("XLK");
        event.set_trading_date(trading_date);
        event.set_cutoff_unix_ms(cutoff_unix_ms);
        event.set_window_start_unix_ms(window_start_unix_ms);
        event.set_run_kind("post_close");
        event.set_coverage_status("complete");
        event.set_article_count(1);
        event.set_feature_schema_hash(std::string{arrakis::news::kCombinedFeatureSchemaHash});
        event.set_feature_names_sha256(arrakis::news::combined_feature_names_sha256());
        const auto names = arrakis::news::combined_feature_names();
        for (std::size_t index = 0; index < names.size(); ++index) {
            event.add_feature_names(names[index]);
            event.add_feature_values(values[index].to_number<double>());
        }
        std::string serialized_event;
        if (!event.SerializeToString(&serialized_event)) throw std::runtime_error("daily feature serialization failed");

        const auto group = "news-prediction-fixture-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        arrakis::streaming::KafkaConsumer consumer(argv[1], group, "research.signals");
        arrakis::streaming::KafkaProducer producer(argv[1], "news-prediction-fixture");
        producer.publish("news.daily.features", "XLK:2023-12-28", bytes(serialized_event));
        producer.flush(std::chrono::seconds{10});

        for (int attempt = 0; attempt < 60; ++attempt) {
            const auto record = consumer.poll(std::chrono::seconds{1});
            if (!record) continue;
            ::market::events::v1::ResearchSignal signal;
            if (!signal.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size())) ||
                !signal.has_metadata()) {
                throw std::runtime_error("signal topic contained an invalid ResearchSignal protobuf");
            }
            if (signal.metadata().event_id() != "news-prediction-integration-fixture:XLK-finbert-xgboost-v1") {
                continue;
            }
            if (signal.symbol() != "XLK" || signal.trading_date() != trading_date ||
                signal.run_kind() != "post_close" || signal.model_validated() ||
                signal.direction() != "Neutral" || signal.confidence_calibrated() ||
                signal.feature_names_sha256() != arrakis::news::combined_feature_names_sha256() ||
                signal.article_citations_size() != 1 ||
                signal.holding_membership_status() != "partial_sec_nport_symbol_mapping" ||
                signal.holdings_effective_from() != "2023-09-30" ||
                signal.holdings_available_from() != "2023-11-27" ||
                signal.holding_symbol_mapping_complete() || signal.affected_companies_size() != 1 ||
                signal.affected_companies(0) != "MSFT" || signal.affected_holdings_size() != 1 ||
                signal.affected_holdings(0).symbol() != "MSFT" ||
                std::abs(signal.affected_holdings(0).weight_percent() - 22.83660438839) > 1.0e-8 ||
                signal.affected_holdings(0).article_ids_size() != 1 ||
                signal.affected_holdings(0).article_ids(0) != "citation-fixture" ||
                signal.theme_methodology_version() != "headline-body-keyword-themes-v1" ||
                signal.theme_coverage_status() != "available" || signal.supporting_themes_size() != 2 ||
                signal.supporting_themes(0).theme() != "cloud_computing" ||
                signal.supporting_themes(0).article_count() != 1 ||
                signal.supporting_themes(0).article_ids_size() != 1 ||
                signal.supporting_themes(0).article_ids(0) != "citation-fixture" ||
                signal.supporting_themes(0).matched_terms_size() != 1 ||
                signal.supporting_themes(0).matched_terms(0) != "cloud" ||
                signal.article_citations(0).article_id() != "citation-fixture" ||
                std::abs(signal.probability_positive_return() - expected_probability) > 1.0e-5) {
                throw std::runtime_error("published research signal differs from the checked model or cutoff fixture");
            }
            std::cout << "PASS: daily Protobuf features produced the checked experimental signal and cutoff citation\n";
            return 0;
        }
        throw std::runtime_error("timed out waiting for the research.signals Kafka output");
    } catch (const std::exception& error) {
        std::cerr << "news-prediction-fixture: " << error.what() << '\n';
        return 2;
    }
}
