#include "arrakis/database/postgres.hpp"
#include "arrakis/news/feature_schema.hpp"
#include "arrakis/news/market_window.hpp"
#include "arrakis/news/model_runtime.hpp"
#include "arrakis/news/sector_membership.hpp"
#include "arrakis/news/themes.hpp"
#include "arrakis/runtime/metrics.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "arrakis/observability/stage_trace.hpp"
#include "news_daily_features.pb.h"
#include "research_signal.pb.h"

#include <boost/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

volatile std::sig_atomic_t stop_requested = 0;

void request_stop(const int) { stop_requested = 1; }

std::string env(const char* name, std::string fallback = {}) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::move(fallback) : std::string(value);
}

std::vector<std::string> split_symbols(const std::string& value) {
    std::vector<std::string> result;
    std::string current;
    for (const char character : value) {
        if (character == ',' || character == ' ' || character == '\t' || character == '\n') {
            if (!current.empty()) {
                result.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(character);
        }
    }
    if (!current.empty()) result.push_back(std::move(current));
    std::sort(result.begin(), result.end());
    if (std::adjacent_find(result.begin(), result.end()) != result.end()) {
        throw std::invalid_argument("NEWS_PREDICTION_SYMBOLS contains a duplicate ETF");
    }
    return result;
}

std::int64_t unix_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string iso_from_ms(const std::int64_t value) {
    return arrakis::news::utc_iso_from_unix_ms(value);
}

struct DailyFeatureEvent final {
    std::string event_id;
    std::string symbol;
    std::string trading_date;
    std::int64_t cutoff_unix_ms{};
    std::int64_t produced_time_unix_ms{};
    std::int64_t window_start_unix_ms{};
    std::string run_kind;
    std::string coverage_status;
    int article_count{};
    std::vector<float> features;
};

DailyFeatureEvent parse_daily_feature_event(const std::span<const std::byte> payload,
                                             const std::vector<std::string>& expected_names) {
    if (payload.empty() || payload.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("daily feature event is empty or too large");
    }
    ::market::events::v1::NewsDailyFeatures event;
    if (!event.ParseFromArray(payload.data(), static_cast<int>(payload.size())) || !event.has_metadata()) {
        throw std::invalid_argument("daily feature event is not a valid NewsDailyFeatures protobuf");
    }
    if (event.metadata().schema_version() != "news-daily-features-v1" ||
        event.metadata().event_id().empty() || event.metadata().producer().empty()) {
        throw std::invalid_argument("daily feature event metadata is missing or has an unsupported schema version");
    }
    if (event.symbol().empty() || event.trading_date().empty() || event.cutoff_unix_ms() <= 0 ||
        event.window_start_unix_ms() <= 0 || event.window_start_unix_ms() > event.cutoff_unix_ms()) {
        throw std::invalid_argument("daily feature event has an invalid symbol, date, or publication window");
    }
    if (event.metadata().event_time_unix_ms() != event.cutoff_unix_ms()) {
        throw std::invalid_argument("daily feature event metadata time differs from the prediction cutoff");
    }
    if (event.run_kind() != "intraday" && event.run_kind() != "post_close") {
        throw std::invalid_argument("daily feature event run kind is unsupported");
    }
    if (event.coverage_status() != "complete" && event.coverage_status() != "partial" &&
        event.coverage_status() != "empty" && event.coverage_status() != "stale") {
        throw std::invalid_argument("daily feature event coverage status is unsupported");
    }
    if (event.coverage_status() == "stale") {
        throw std::invalid_argument("daily feature event is marked stale");
    }
    if (event.article_count() < 0 || event.feature_schema_hash() != arrakis::news::kCombinedFeatureSchemaHash ||
        event.feature_names_sha256() != arrakis::news::combined_feature_names_sha256() ||
        event.feature_names_size() != static_cast<int>(expected_names.size()) ||
        event.feature_values_size() != static_cast<int>(expected_names.size())) {
        throw std::invalid_argument("daily feature event does not match the active feature schema");
    }
    const auto expected_start = arrakis::news::eastern_midnight_unix_ms(event.trading_date());
    if (event.window_start_unix_ms() != expected_start) {
        throw std::invalid_argument("daily feature event window start does not match its New York trading date");
    }
    const auto close_unix_ms = expected_start + std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::hours{16}).count();
    if ((event.run_kind() == "post_close" && event.cutoff_unix_ms() < close_unix_ms) ||
        (event.run_kind() == "intraday" && event.cutoff_unix_ms() >= close_unix_ms)) {
        throw std::invalid_argument("daily feature event run kind and cutoff are inconsistent");
    }

    DailyFeatureEvent output;
    output.event_id = event.metadata().event_id();
    output.symbol = event.symbol();
    output.trading_date = event.trading_date();
    output.cutoff_unix_ms = event.cutoff_unix_ms();
    output.produced_time_unix_ms = event.metadata().produced_time_unix_ms();
    output.window_start_unix_ms = event.window_start_unix_ms();
    output.run_kind = event.run_kind();
    output.coverage_status = event.coverage_status();
    output.article_count = event.article_count();
    output.features.reserve(expected_names.size());
    for (std::size_t index = 0; index < expected_names.size(); ++index) {
        if (event.feature_names(static_cast<int>(index)) != expected_names[index]) {
            throw std::invalid_argument("daily feature event feature order differs from active model schema");
        }
        const auto value = event.feature_values(static_cast<int>(index));
        if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
            throw std::invalid_argument("daily feature event contains a non-finite or out-of-range value");
        }
        output.features.push_back(static_cast<float>(value));
    }
    return output;
}

std::string direction_for(const double probability, const double threshold) {
    return probability >= threshold ? "Bullish" : "Bearish";
}

void commit_or_log(arrakis::streaming::KafkaConsumer& consumer,
                   const arrakis::streaming::KafkaRecord& record) {
    if (!consumer.commit(record)) {
        std::cerr << "{\"service\":\"news-prediction-service\",\"event\":\"offset_commit_deferred\",\"partition\":"
                  << record.partition << ",\"offset\":" << record.offset << "}\n";
    }
}

std::uint16_t metrics_port() {
    const auto value = env("NEWS_PREDICTION_METRICS_PORT", "9105");
    std::size_t parsed = 0;
    const auto port = std::stoul(value, &parsed);
    if (parsed != value.size() || port == 0 || port > std::numeric_limits<std::uint16_t>::max()) {
        throw std::invalid_argument("NEWS_PREDICTION_METRICS_PORT must be in [1,65535]");
    }
    return static_cast<std::uint16_t>(port);
}

boost::json::array to_json_strings(const std::vector<std::string>& values) {
    boost::json::array output;
    for (const auto& value : values) output.push_back(boost::json::value(value));
    return output;
}

}  // namespace

int main() {
    try {
        std::signal(SIGINT, request_stop);
        std::signal(SIGTERM, request_stop);

        const auto model_dir = std::filesystem::path{env("ARRAKIS_NEWS_MODEL_DIR", "deploy/news_models")};
        const auto symbols = split_symbols(env("NEWS_PREDICTION_SYMBOLS", env("NEWS_TARGET_SYMBOLS", "XLK")));
        if (symbols.empty()) throw std::invalid_argument("NEWS_PREDICTION_SYMBOLS must contain at least one ETF");
        const auto finbert_path = std::filesystem::path{
            env("ARRAKIS_FINBERT_ONNX_PATH", "models/finbert/model_with_pooled_embedding.onnx")};
        const auto tokenizer_path = std::filesystem::path{env("ARRAKIS_FINBERT_VOCAB_PATH", "models/finbert/vocab.txt")};
        const arrakis::news::FinbertArtifactIdentity finbert_identity{
            arrakis::news::artifact_sha256(finbert_path), arrakis::news::artifact_sha256(tokenizer_path),
            env("ARRAKIS_FINBERT_VERSION", "finbert-v1"),
            env("ARRAKIS_FINBERT_TOKENIZER_VERSION", "finbert-tokenizer-v1")};
        std::optional<arrakis::news::SectorMembershipResolver> sector_membership;
        const auto holdings_history = env("ARRAKIS_SECTOR_HOLDINGS_HISTORY");
        if (!holdings_history.empty()) {
            sector_membership.emplace(arrakis::news::SectorMembershipResolver::from_csv(holdings_history));
        }

        std::unordered_map<std::string, std::unique_ptr<arrakis::news::NewsXGBoostModel>> models;
        for (const auto& symbol : symbols) {
            const auto model_path = model_dir / (symbol + ".json");
            models.emplace(symbol, std::make_unique<arrakis::news::NewsXGBoostModel>(
                model_path, symbol, finbert_identity));
        }

        const auto brokers = env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092");
        const auto input_topic = env("NEWS_DAILY_FEATURES_TOPIC", "news.daily.features");
        const auto output_topic = env("RESEARCH_SIGNALS_TOPIC", "research.signals");
        const auto dead_letter_topic = env("NEWS_DEAD_LETTER_TOPIC", "dead-letter.events");
        arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
        arrakis::runtime::Metrics metrics;
        arrakis::runtime::MetricsServer metrics_server(metrics, metrics_port());
        arrakis::streaming::KafkaConsumer consumer(
            brokers, env("NEWS_PREDICTION_CONSUMER_GROUP", "news-prediction-v1"), input_topic);
        arrakis::streaming::KafkaProducer producer(brokers, "news-prediction-service-v1");
        producer.ensure_topic(output_topic, 6, 1);
        const auto expected_names = arrakis::news::combined_feature_names();

        const auto observe_input_to_checkpoint = [&](std::int64_t produced_timestamp_ms,
                                                     std::int64_t checkpoint_timestamp_ms) {
            if (produced_timestamp_ms <= 0 || produced_timestamp_ms > checkpoint_timestamp_ms) {
                metrics.increment("news_prediction_latency_unavailable_total");
                return;
            }
            const auto age_ms = static_cast<std::uint64_t>(checkpoint_timestamp_ms - produced_timestamp_ms);
            constexpr std::uint64_t maximum_observed_age_ms = 60ULL * 60ULL * 1000ULL;
            if (age_ms > maximum_observed_age_ms) {
                metrics.increment("news_prediction_latency_out_of_window_total");
                return;
            }
            metrics.observe_seconds("news_prediction_daily_feature_to_signal_checkpoint_seconds",
                                    static_cast<double>(age_ms) / 1000.0);
        };

        std::uint64_t processed = 0;
        std::uint64_t rejected = 0;
        std::cerr << "{\"service\":\"news-prediction-service\",\"event\":\"started\",\"model_count\":"
                  << models.size() << "}\n";
        while (stop_requested == 0) {
            const auto record = consumer.poll(std::chrono::milliseconds{1000});
            const auto consumed_at = arrakis::observability::stage_stamp();
            if (!record) continue;
            arrakis::runtime::ScopedMetricsTimer processing_timer(
                metrics, "news_prediction_processing_seconds");

            DailyFeatureEvent input;
            try {
                input = parse_daily_feature_event(record->payload, expected_names);
                if (!models.contains(input.symbol)) {
                    throw std::invalid_argument("daily feature event symbol is not configured for inference");
                }
            } catch (const std::exception& error) {
                const auto dead = arrakis::streaming::serialize_dead_letter(
                    "news-prediction-service", record->payload, "invalid_news_daily_features", error.what(),
                    unix_now_ms(), record->topic, record->partition, record->offset, record->key);
                const auto dead_event_id = "news-prediction-service:dead-letter:" + record->topic + ":" +
                    std::to_string(record->partition) + ":" + std::to_string(record->offset);
                producer.publish(dead_letter_topic, dead_event_id, dead);
                producer.flush(std::chrono::seconds{5});
                commit_or_log(consumer, *record);
                ++rejected;
                metrics.increment("news_prediction_records_rejected_total");
                std::cerr << "{\"service\":\"news-prediction-service\",\"event\":\"record_rejected\",\"offset\":"
                          << record->offset << ",\"error\":\"" << error.what() << "\"}\n";
                continue;
            }

            arrakis::observability::stage_trace().mark(
                input.event_id, "daily_feature_consume", {},
                consumed_at.unix_ns, consumed_at.monotonic_ns);
            auto &model = *models.at(input.symbol);
            const double probability = model.predict(input.features);
            arrakis::observability::stage_trace().mark(
                input.event_id, "xgboost_inference", "daily_feature_consume");
            // Same switch as the market API: show the forecast, keep it marked experimental.
            const char *enabled_flag = std::getenv("ARRAKIS_NEWS_MODEL_ENABLED");
            const bool publish_experimental =
                enabled_flag != nullptr && std::string_view{enabled_flag} == "true";
            const auto model_direction =
                direction_for(probability, model.threshold());
            const auto direction =
                (model.promotion_eligible() || publish_experimental) ? model_direction : "Neutral";
            const auto source_event_id =
                input.event_id + ":" + model.model_id();
            const auto generated_at_ms = unix_now_ms();
            const auto citations = database.news_articles_at_cutoff(
                input.symbol, input.window_start_unix_ms, input.cutoff_unix_ms, 20);

            ::market::events::v1::ResearchSignal signal;
            auto* metadata = signal.mutable_metadata();
            metadata->set_event_id(source_event_id);
            metadata->set_event_time_unix_ms(input.cutoff_unix_ms);
            metadata->set_produced_time_unix_ms(generated_at_ms);
            metadata->set_producer("news-prediction-service-v1");
            metadata->set_schema_version("research-signal-v1");
            signal.set_symbol(input.symbol);
            signal.set_trading_date(input.trading_date);
            signal.set_cutoff_unix_ms(input.cutoff_unix_ms);
            signal.set_window_start_unix_ms(input.window_start_unix_ms);
            signal.set_run_kind(input.run_kind);
            signal.set_coverage_status(input.coverage_status);
            signal.set_article_count(input.article_count);
            signal.set_model_validated(model.promotion_eligible());
            signal.set_model_id(model.model_id());
            signal.set_direction(direction);
            signal.set_model_direction(model_direction);
            signal.set_probability_positive_return(probability);
            signal.set_classification_threshold(model.threshold());
            signal.set_uncalibrated_signal_strength(std::abs(probability - model.threshold()));
            signal.set_feature_schema_hash(std::string{arrakis::news::kCombinedFeatureSchemaHash});
            signal.set_feature_names_sha256(arrakis::news::combined_feature_names_sha256());
            signal.set_finbert_version(finbert_identity.model_version);
            signal.set_tokenizer_version(finbert_identity.tokenizer_version);
            signal.set_confidence_calibrated(false);
            signal.set_research_only_disclaimer(
                "Research signals only. Not investment advice. No trades are executed by this platform.");

            boost::json::array article_json;
            boost::json::array mentioned_companies;
            std::vector<std::string> company_symbols;
            std::vector<arrakis::news::NewsThemeArticle> theme_articles;
            for (const auto& article : citations) {
                boost::json::array entities_json;
                std::vector<std::string> article_companies;
                for (const auto& entity : article.entities) {
                    if (entity.starts_with("company:")) {
                        const auto company = entity.substr(std::string{"company:"}.size());
                        article_companies.push_back(company);
                        company_symbols.push_back(company);
                        entities_json.push_back(boost::json::value(company));
                    }
                }
                auto extracted_themes = arrakis::news::extract_article_themes(article.headline, article.body);
                boost::json::array article_themes_json;
                for (const auto& theme : extracted_themes) {
                    boost::json::array terms;
                    for (const auto& term : theme.matched_terms) terms.emplace_back(term);
                    article_themes_json.emplace_back(boost::json::object{
                        {"theme", theme.theme}, {"label", theme.label}, {"matched_terms", std::move(terms)}});
                }
                theme_articles.push_back({article.article_id, article.sentiment_score, std::move(extracted_themes)});
                auto* citation = signal.add_article_citations();
                citation->set_article_id(article.article_id);
                citation->set_headline(article.headline);
                citation->set_canonical_url(article.canonical_url);
                citation->set_published_at_unix_ms(article.published_at.time_since_epoch().count());
                citation->set_source(article.source_id);
                citation->set_sentiment_score(article.sentiment_score);
                citation->set_positive_probability(article.positive_probability);
                citation->set_neutral_probability(article.neutral_probability);
                citation->set_negative_probability(article.negative_probability);
                for (const auto& company : article_companies) citation->add_company_symbols(company);
                article_json.push_back(boost::json::object{
                    {"article_id", article.article_id}, {"source", article.source_id},
                    {"headline", article.headline}, {"url", article.canonical_url},
                    {"published_at", iso_from_ms(article.published_at.time_since_epoch().count())},
                    {"sentiment_score", article.sentiment_score},
                    {"positive_probability", article.positive_probability},
                    {"neutral_probability", article.neutral_probability},
                    {"negative_probability", article.negative_probability},
                    {"entities", std::move(entities_json)},
                    {"themes", std::move(article_themes_json)}});
            }
            std::sort(company_symbols.begin(), company_symbols.end());
            company_symbols.erase(std::unique(company_symbols.begin(), company_symbols.end()), company_symbols.end());
            mentioned_companies = to_json_strings(company_symbols);

            const auto aggregated_themes = arrakis::news::aggregate_news_themes(theme_articles);
            const std::string theme_coverage_status = citations.empty()
                ? "no_eligible_articles"
                : (aggregated_themes.empty() ? "no_keyword_matches" : "available");
            signal.set_theme_methodology_version(std::string{arrakis::news::kNewsThemeMethodologyVersion});
            signal.set_theme_coverage_status(theme_coverage_status);
            boost::json::array dominant_themes_json;
            boost::json::array supporting_themes_json;
            for (const auto& theme : aggregated_themes) {
                dominant_themes_json.emplace_back(theme.theme);
                boost::json::array article_ids;
                for (const auto& article_id : theme.article_ids) article_ids.emplace_back(article_id);
                boost::json::array matched_terms;
                for (const auto& term : theme.matched_terms) matched_terms.emplace_back(term);
                supporting_themes_json.emplace_back(boost::json::object{
                    {"theme", theme.theme}, {"label", theme.label},
                    {"article_count", theme.article_ids.size()}, {"article_ids", std::move(article_ids)},
                    {"matched_terms", std::move(matched_terms)},
                    {"mean_sentiment_score", theme.mean_sentiment_score}});
                auto* protobuf_theme = signal.add_supporting_themes();
                protobuf_theme->set_theme(theme.theme);
                protobuf_theme->set_label(theme.label);
                for (const auto& article_id : theme.article_ids) protobuf_theme->add_article_ids(article_id);
                for (const auto& term : theme.matched_terms) protobuf_theme->add_matched_terms(term);
                protobuf_theme->set_mean_sentiment_score(theme.mean_sentiment_score);
                protobuf_theme->set_article_count(static_cast<std::int32_t>(theme.article_ids.size()));
            }

            const auto* latest_membership = sector_membership
                ? sector_membership->latest_snapshot(input.symbol) : nullptr;
            const auto* membership_snapshot = sector_membership
                ? sector_membership->snapshot_available_before(input.symbol, input.trading_date) : nullptr;
            std::map<std::string, std::pair<double, std::vector<std::string>>, std::less<>> matched_holdings;
            if (membership_snapshot != nullptr) {
                for (const auto& article : citations) {
                    for (const auto& entity : article.entities) {
                        if (!entity.starts_with("company:")) continue;
                        const auto company = entity.substr(std::string{"company:"}.size());
                        const auto holding = std::lower_bound(
                            membership_snapshot->holdings.begin(), membership_snapshot->holdings.end(), company,
                            [](const arrakis::news::SectorHolding& item, const std::string& symbol) {
                                return item.symbol < symbol;
                            });
                        if (holding == membership_snapshot->holdings.end() || holding->symbol != company) continue;
                        auto& match = matched_holdings[holding->symbol];
                        match.first = holding->weight_percent;
                        if (std::find(match.second.begin(), match.second.end(), article.article_id) == match.second.end()) {
                            match.second.push_back(article.article_id);
                        }
                    }
                }
            }
            boost::json::array affected_companies_json;
            boost::json::array affected_holdings_json;
            std::vector<std::string> affected_company_symbols;
            for (const auto& [company, match] : matched_holdings) {
                affected_company_symbols.push_back(company);
                boost::json::array article_ids;
                for (const auto& article_id : match.second) {
                    article_ids.push_back(boost::json::value(article_id));
                }
                affected_companies_json.push_back(boost::json::value(company));
                affected_holdings_json.push_back(boost::json::object{
                    {"symbol", company}, {"weight_percent", match.first}, {"article_ids", std::move(article_ids)}});
            }
            const bool stale_membership = membership_snapshot == nullptr && latest_membership != nullptr &&
                latest_membership->effective_from <= input.trading_date &&
                latest_membership->available_from < input.trading_date;
            const std::string membership_status = !sector_membership
                ? "membership_data_unavailable"
                : (membership_snapshot != nullptr ? "partial_sec_nport_symbol_mapping"
                   : (stale_membership ? "stale_sec_snapshot" : "no_pre_cutoff_sec_snapshot"));
            boost::json::object holdings_metadata{
                {"status", membership_status}, {"items", affected_holdings_json},
                {"symbol_mapping_complete", false}};
            if (membership_snapshot != nullptr) {
                holdings_metadata["source"] = "SEC N-PORT";
                holdings_metadata["effective_from"] = membership_snapshot->effective_from;
                holdings_metadata["available_from"] = membership_snapshot->available_from;
            } else if (stale_membership) {
                holdings_metadata["last_effective_from"] = latest_membership->effective_from;
                holdings_metadata["last_available_from"] = latest_membership->available_from;
            }

            signal.set_holding_membership_status(membership_status);
            signal.set_holding_symbol_mapping_complete(false);
            if (membership_snapshot != nullptr) {
                signal.set_holdings_effective_from(membership_snapshot->effective_from);
                signal.set_holdings_available_from(membership_snapshot->available_from);
            } else if (stale_membership) {
                signal.set_holdings_effective_from(latest_membership->effective_from);
                signal.set_holdings_available_from(latest_membership->available_from);
            }
            for (const auto& company : affected_company_symbols) {
                signal.add_affected_companies(company);
            }
            for (const auto& [company, match] : matched_holdings) {
                auto* holding = signal.add_affected_holdings();
                holding->set_symbol(company);
                holding->set_weight_percent(match.first);
                for (const auto& article_id : match.second) holding->add_article_ids(article_id);
            }

            boost::json::array feature_values;
            boost::json::object feature_json{
                {"schema", arrakis::news::kCombinedFeatureSchemaHash},
                {"feature_schema_sha256", arrakis::news::combined_feature_names_sha256()}};
            for (std::size_t index = 0; index < expected_names.size(); ++index) {
                const auto value = static_cast<double>(input.features[index]);
                feature_values.push_back(value);
                feature_json[expected_names[index]] = value;
            }
            feature_json["values"] = std::move(feature_values);

            const auto prediction_status = model.promotion_eligible() ? "validated" : "experimental";
            const std::string disclaimer{
                "Research signals only. Not investment advice. No trades are executed by this platform."};
            const auto cutoff_iso = iso_from_ms(input.cutoff_unix_ms);
            const auto window_start_iso = iso_from_ms(input.window_start_unix_ms);
            const auto generated_at = iso_from_ms(generated_at_ms);
            const boost::json::object prediction_json{
                {"direction", direction}, {"model_direction", model_direction},
                {"probability_positive_return", probability}, {"threshold", model.threshold()},
                {"uncalibrated_signal_strength", std::abs(probability - model.threshold())},
                {"model_id", model.model_id()}};
            const boost::json::object document{
                {"symbol", input.symbol}, {"date", input.trading_date},
                {"run_kind", input.run_kind}, {"window_start", window_start_iso},
                {"publication_cutoff", cutoff_iso}, {"generated_at", generated_at},
                {"coverage_status", input.coverage_status}, {"article_count", input.article_count},
                {"feature_schema_hash", arrakis::news::kCombinedFeatureSchemaHash},
                {"feature_names_sha256", arrakis::news::combined_feature_names_sha256()},
                {"features", std::move(feature_json)}, {"prediction", prediction_json},
                {"model_validated", model.promotion_eligible()}, {"prediction_status", prediction_status},
                {"confidence_calibrated", false}, {"signal_strength_definition", "uncalibrated distance from the model decision threshold"},
                {"dominant_themes", std::move(dominant_themes_json)},
                {"supporting_themes", std::move(supporting_themes_json)},
                {"theme_methodology_version", arrakis::news::kNewsThemeMethodologyVersion},
                {"theme_coverage_status", theme_coverage_status},
                {"mentioned_companies", std::move(mentioned_companies)},
                {"affected_companies", std::move(affected_companies_json)},
                {"affected_holdings", std::move(holdings_metadata)},
                {"articles", std::move(article_json)}, {"model_versions", {
                    {"xgboost", model.model_id()}, {"finbert", finbert_identity.model_version},
                    {"tokenizer", finbert_identity.tokenizer_version},
                    {"themes", arrakis::news::kNewsThemeMethodologyVersion}}},
                {"pipeline_run", source_event_id}, {"research_only_disclaimer", disclaimer}};
            const auto document_json = boost::json::serialize(document);
            database.persist_research_signal(
                source_event_id, input.symbol, input.trading_date, input.run_kind, cutoff_iso,
                window_start_iso, input.coverage_status, input.article_count, model.promotion_eligible(),
                arrakis::news::kCombinedFeatureSchemaHash, document_json);

            std::string serialized_signal;
            if (!signal.SerializeToString(&serialized_signal)) {
                throw std::runtime_error("could not serialize research signal protobuf");
            }
            producer.publish(output_topic, input.symbol,
                             std::as_bytes(std::span{serialized_signal.data(), serialized_signal.size()}));
            producer.flush(std::chrono::seconds{10});
            arrakis::observability::stage_trace().mark(source_event_id, "signal_emit", input.event_id);
            observe_input_to_checkpoint(input.produced_time_unix_ms, unix_now_ms());
            commit_or_log(consumer, *record);
            ++processed;
            metrics.increment("news_prediction_records_processed_total");
            std::cerr << "{\"service\":\"news-prediction-service\",\"event\":\"signal_published\",\"symbol\":\""
                      << input.symbol << "\",\"date\":\"" << input.trading_date << "\",\"model_id\":\""
                      << model.model_id() << "\",\"model_validated\":"
                      << (model.promotion_eligible() ? "true" : "false") << ",\"processed\":" << processed
                      << ",\"rejected\":" << rejected << "}\n";
        }
        producer.flush(std::chrono::seconds{10});
        std::cerr << "{\"service\":\"news-prediction-service\",\"event\":\"stopped\",\"processed\":"
                  << processed << ",\"rejected\":" << rejected << "}\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "{\"service\":\"news-prediction-service\",\"fatal\":\"" << error.what() << "\"}\n";
        return EXIT_FAILURE;
    }
}
