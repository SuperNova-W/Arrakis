#include "arrakis/database/postgres.hpp"
#include "arrakis/market_api/live_market.hpp"
#include "arrakis/news/feature_schema.hpp"
#include "arrakis/news/finbert.hpp"
#include "arrakis/news/market_features.hpp"
#include "arrakis/news/model_runtime.hpp"
#include "arrakis/news/sector_membership.hpp"
#include "arrakis/news/themes.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "arrakis/streaming/offset_frontier.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/json.hpp>
#include <xgboost/c_api.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <map>
#include <span>
#include <thread>
#include <unordered_map>

namespace net = boost::asio;
namespace http = boost::beast::http;
namespace websocket = boost::beast::websocket;
using tcp = net::ip::tcp;
using arrakis::bar_aggregator::MarketBar;
using arrakis::market_api::LiveMarketStore;
using arrakis::market_api::LiveUpdate;

namespace {

std::atomic<std::uint64_t> request_sequence{0};

std::string live_bar_key(std::string_view symbol, std::uint64_t start_ms) {
    return std::string(symbol) + ":5m:" + std::to_string(start_ms);
}

struct RuntimeState {
    std::atomic<bool> kafka_consumer_running{false};
    std::atomic<std::uint64_t> kafka_records{0};
    std::atomic<std::uint64_t> kafka_rejected_records{0};
    std::atomic<std::uint64_t> kafka_commit_deferrals{0};
    std::atomic<std::uint64_t> api_requests{0};
    std::atomic<std::uint64_t> connection_errors{0};
};

std::string env(const char* name, std::string fallback = {}) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::move(fallback) : std::string(value);
}

bool env_true(const char* name) {
    const auto value = env(name, "false");
    return value == "1" || value == "true" || value == "TRUE" || value == "yes";
}

std::string file_sha256(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Unable to read model artifact for SHA-256: " + path.string());
    using DigestContext = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    DigestContext context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Unable to initialize model SHA-256: " + path.string());
    }
    std::array<char, 64U * 1024U> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) {
            throw std::runtime_error("Unable to update model SHA-256: " + path.string());
        }
    }
    if (input.bad()) throw std::runtime_error("Unable to finish reading model artifact: " + path.string());
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_length) != 1) {
        throw std::runtime_error("Unable to finalize model SHA-256: " + path.string());
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

using arrakis::news::NewsXGBoostModel;

struct NewsModelEntry final {
    std::unique_ptr<NewsXGBoostModel> model;
    std::string model_id;
    double threshold{0.5};
    bool promotion_eligible{};
};

class NewsModelRegistry final {
public:
    explicit NewsModelRegistry(const std::filesystem::path& model_dir,
                               const std::vector<arrakis::market_api::LiveEtf>& etfs,
                               const std::string& finbert_runtime_sha256,
                               const std::string& tokenizer_sha256,
                               const std::string& finbert_version,
                               const std::string& tokenizer_version) {
        if (model_dir.empty()) return;
        for (const auto& etf : etfs) {
            if (etf.category != "sector") continue;
            const auto path = model_dir / (etf.symbol + ".json");
            if (!std::filesystem::exists(path)) continue;
            try {
                if (finbert_runtime_sha256.empty() || tokenizer_sha256.empty())
                    throw std::runtime_error("news model FinBERT or tokenizer artifact checksum is unavailable");
                NewsModelEntry entry;
                entry.model = std::make_unique<NewsXGBoostModel>(
                    path, etf.symbol,
                    arrakis::news::FinbertArtifactIdentity{
                        finbert_runtime_sha256, tokenizer_sha256, finbert_version, tokenizer_version});
                entry.model_id = entry.model->model_id();
                entry.threshold = entry.model->threshold();
                entry.promotion_eligible = entry.model->promotion_eligible();
                if (entry.model_id.empty()) entry.model_id = etf.symbol + "-finbert-xgboost-v1";
                if (etf.symbol == "XLK" && std::getenv("ARRAKIS_XLK_NEWS_MODEL_PATH") != nullptr) {
                    // Preserve the published identifier for legacy single-XLK
                    // fixtures; the multi-sector registry uses manifest IDs.
                    entry.model_id = "xlk-finbert-xgboost-rebuilt-v2-hpo";
                }
                entries_.emplace(etf.symbol, std::move(entry));
            } catch (const std::exception& error) {
                std::cerr << "{\"service\":\"market-api\",\"event\":\"news_model_unavailable\",\"symbol\":\""
                          << etf.symbol << "\",\"error\":\"" << error.what() << "\"}\n";
            }
        }
    }

    [[nodiscard]] const NewsModelEntry* find(std::string_view symbol) const {
        const auto found = entries_.find(std::string(symbol));
        return found == entries_.end() ? nullptr : &found->second;
    }
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

private:
    std::unordered_map<std::string, NewsModelEntry> entries_;
};

class MarketXGBoostModel final {
public:
    explicit MarketXGBoostModel(const std::filesystem::path& path) {
        if (!std::filesystem::exists(path)) {
            throw std::runtime_error("Local market XGBoost artifact is missing: " + path.string());
        }
        if (XGBoosterCreate(nullptr, 0, &booster_) != 0 ||
            XGBoosterLoadModel(booster_, path.string().c_str()) != 0) {
            if (booster_ != nullptr) XGBoosterFree(booster_);
            booster_ = nullptr;
            throw std::runtime_error("Local market XGBoost artifact could not be loaded: " + path.string());
        }
    }

    ~MarketXGBoostModel() {
        if (booster_ != nullptr) XGBoosterFree(booster_);
    }

    MarketXGBoostModel(const MarketXGBoostModel&) = delete;
    MarketXGBoostModel& operator=(const MarketXGBoostModel&) = delete;

    [[nodiscard]] double predict(const std::vector<float>& features) const {
        if (features.size() != arrakis::news::kMarketFeatureCount) {
            throw std::runtime_error("Market XGBoost feature vector has the wrong length");
        }
        DMatrixHandle matrix = nullptr;
        if (XGDMatrixCreateFromMat(
                features.data(), 1, features.size(), std::numeric_limits<float>::quiet_NaN(), &matrix) != 0) {
            throw std::runtime_error("Unable to create market XGBoost feature matrix");
        }
        const char* config = R"({"type":0,"training":false,"iteration_begin":0,"iteration_end":0,"strict_shape":true})";
        const bst_ulong* shape = nullptr;
        bst_ulong dimensions = 0;
        const float* predictions = nullptr;
        const auto result = XGBoosterPredictFromDMatrix(
            booster_, matrix, config, &shape, &dimensions, &predictions);
        XGDMatrixFree(matrix);
        if (result != 0 || dimensions == 0 || shape == nullptr || predictions == nullptr) {
            throw std::runtime_error("Market XGBoost prediction failed");
        }
        return std::clamp(static_cast<double>(predictions[0]), 0.0, 1.0);
    }

private:
    BoosterHandle booster_{nullptr};
};

struct MarketModelEntry final {
    std::unique_ptr<MarketXGBoostModel> model;
    std::string model_id;
    bool promotion_eligible{};
};

class MarketModelRegistry final {
public:
    explicit MarketModelRegistry(const std::filesystem::path& model_dir,
                                 const std::vector<arrakis::market_api::LiveEtf>& etfs) {
        if (model_dir.empty()) return;
        for (const auto& etf : etfs) {
            auto model_path = model_dir / (etf.symbol + ".ubj");
            if (!std::filesystem::exists(model_path)) {
                model_path = model_dir / (etf.symbol + ".json");
            }
            if (!std::filesystem::exists(model_path)) continue;

            MarketModelEntry entry;
            try {
                const auto manifest_path = model_path.string() + ".manifest.json";
                if (!std::filesystem::exists(manifest_path)) {
                    throw std::runtime_error("market model manifest is missing");
                }
                std::ifstream manifest_input(manifest_path);
                const std::string manifest_text(
                    (std::istreambuf_iterator<char>(manifest_input)), std::istreambuf_iterator<char>());
                boost::system::error_code parse_error;
                const auto manifest = boost::json::parse(manifest_text, parse_error);
                if (parse_error || !manifest.is_object()) {
                    throw std::runtime_error("market model manifest is malformed");
                }
                const auto* symbol = manifest.as_object().if_contains("symbol");
                const auto* schema = manifest.as_object().if_contains("feature_schema_hash");
                if (symbol == nullptr || !symbol->is_string() || symbol->as_string() != etf.symbol ||
                    schema == nullptr || !schema->is_string() || schema->as_string() != "market-features-v1") {
                    throw std::runtime_error("market model manifest identity or schema mismatch");
                }
                if (const auto* model_id = manifest.as_object().if_contains("model_id");
                    model_id != nullptr && model_id->is_string()) {
                    entry.model_id = model_id->as_string().c_str();
                }
                if (const auto* promoted = manifest.as_object().if_contains("promotion_eligible");
                    promoted != nullptr && promoted->is_bool()) {
                    entry.promotion_eligible = promoted->as_bool();
                }
                entry.model = std::make_unique<MarketXGBoostModel>(model_path);
                if (entry.model_id.empty()) entry.model_id = etf.symbol + "-market-xgboost-v1";
                entries_.emplace(etf.symbol, std::move(entry));
            } catch (const std::exception& error) {
                std::cerr << "{\"service\":\"market-api\",\"event\":\"market_model_unavailable\",\"symbol\":\""
                          << etf.symbol << "\",\"error\":\"" << error.what() << "\"}\n";
            }
        }
    }

    [[nodiscard]] const MarketModelEntry* find(std::string_view symbol) const {
        const auto found = entries_.find(std::string(symbol));
        return found == entries_.end() ? nullptr : &found->second;
    }

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

private:
    std::unordered_map<std::string, MarketModelEntry> entries_;
};

std::vector<arrakis::news::MarketDay> market_days(
    const std::vector<arrakis::database::DailyMarketBar>& bars) {
    std::vector<arrakis::news::MarketDay> result;
    result.reserve(bars.size());
    for (const auto& bar : bars) result.push_back({bar.trading_date, bar.close, bar.volume});
    return result;
}

std::string json_string(const boost::json::value& value) {
    return boost::json::serialize(value);
}

std::string iso_time(std::chrono::sys_time<std::chrono::milliseconds> value) {
    const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(value);
    const std::time_t raw_time = std::chrono::system_clock::to_time_t(seconds);
    std::tm utc_time{};
#if defined(_WIN32)
    gmtime_s(&utc_time, &raw_time);
#else
    gmtime_r(&raw_time, &utc_time);
#endif
    std::ostringstream output;
    output << std::put_time(&utc_time, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

boost::json::object bar_json(const MarketBar& bar) {
    return { {"bar_id", bar.event_id}, {"symbol", bar.symbol}, {"interval", bar.interval},
        {"bar_start", iso_time(bar.bar_start)}, {"bar_end", iso_time(bar.bar_end)},
        {"open", bar.open}, {"high", bar.high}, {"low", bar.low}, {"close", bar.close},
        {"volume", bar.volume}, {"trade_count", bar.trade_count},
        {"first_trade_timestamp", iso_time(bar.first_trade_time)},
        {"last_trade_timestamp", iso_time(bar.last_trade_time)} };
}

boost::json::object error_json(std::string_view code, std::string_view message) {
    return {{"error", {{"code", code}, {"message", message}}}};
}

std::vector<std::string> split_path(std::string_view target) {
    const auto query_start = target.find('?');
    const auto path = target.substr(0, query_start);
    std::vector<std::string> output;
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = path.find('/', start);
        const auto part_end = end == std::string_view::npos ? path.size() : end;
        if (part_end > start) output.emplace_back(path.substr(start, part_end - start));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return output;
}

std::string query_value(std::string_view target, std::string_view key) {
    const auto start = target.find('?');
    if (start == std::string_view::npos) return {};
    std::string_view query = target.substr(start + 1);
    while (!query.empty()) {
        const auto amp = query.find('&');
        const auto item = query.substr(0, amp);
        const auto equals = item.find('=');
        if (equals != std::string_view::npos && item.substr(0, equals) == key) return std::string(item.substr(equals + 1));
        if (amp == std::string_view::npos) break;
        query.remove_prefix(amp + 1);
    }
    return {};
}

std::optional<std::chrono::sys_time<std::chrono::milliseconds>> parse_iso(std::string value) {
    if (value.empty()) return std::nullopt;
    if (!std::regex_match(value, std::regex(R"(\d{4}-\d{2}-\d{2}(T\d{2}:\d{2}:\d{2}(\.\d{1,3})?Z)?)"))) return std::nullopt;
    if (value.size() == 10) value += "T00:00:00Z";
    std::tm tm{};
    std::istringstream input(value.substr(0, 19));
    input >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
    if (input.fail()) return std::nullopt;
    const auto seconds = static_cast<std::int64_t>(timegm(&tm));
    return std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{seconds * 1000}};
}

std::optional<MarketBar> newest_bar(
    const arrakis::database::PostgresPool* database,
    const LiveMarketStore& market,
    std::string_view symbol,
    std::string_view interval) {
    auto newest = market.latest(symbol, interval);
    if (database != nullptr) {
        const auto persisted = database->latest_bar(symbol, interval);
        if (persisted && (!newest || persisted->bar_end > newest->bar_end)) newest = persisted;
    }
    return newest;
}

std::vector<MarketBar> merged_bars(
    const arrakis::database::PostgresPool* database,
    const LiveMarketStore& market,
    std::string_view symbol,
    std::string_view interval,
    std::optional<std::chrono::sys_time<std::chrono::milliseconds>> from,
    std::optional<std::chrono::sys_time<std::chrono::milliseconds>> to,
    std::size_t limit) {
    std::unordered_map<std::string, MarketBar> by_id;
    if (database != nullptr) {
        for (const auto& bar : database->bars(symbol, interval, from, to, limit)) {
            by_id.insert_or_assign(bar.event_id, bar);
        }
    }
    for (const auto& bar : market.bars(symbol, interval, from, to, limit)) {
        by_id.insert_or_assign(bar.event_id, bar);
    }
    std::vector<MarketBar> result;
    result.reserve(by_id.size());
    for (auto& [id, bar] : by_id) {
        static_cast<void>(id);
        result.push_back(std::move(bar));
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.bar_start < right.bar_start;
    });
    if (result.size() > limit) {
        result.erase(result.begin(), result.end() - static_cast<std::ptrdiff_t>(limit));
    }
    return result;
}

boost::json::object latest_payload(
    const arrakis::database::PostgresPool* database,
    const LiveMarketStore& market,
    std::string_view symbol) {
    const auto one = newest_bar(database, market, symbol, "1m");
    const auto five = newest_bar(database, market, symbol, "5m");
    const auto live_one = market.latest(symbol, "1m");
    const bool using_live = one && live_one && one->event_id == live_one->event_id;
    boost::json::object output{
        {"symbol", symbol},
        {"source", using_live ? "live-stream" : (database != nullptr ? "database-fallback" : "unavailable")},
    };
    if (one) output["one_minute"] = bar_json(*one); else output["one_minute"] = nullptr;
    if (five) output["five_minute"] = bar_json(*five); else output["five_minute"] = nullptr;
    return output;
}

boost::json::object live_update_json(const LiveUpdate& update) {
    return {
        {"type", "market_update"},
        {"sequence", update.sequence},
        {"trade", {
            {"event_id", update.trade.event_id},
            {"symbol", update.trade.symbol},
            {"price", update.trade.price},
            {"volume", update.trade.volume},
            {"timestamp", iso_time(std::chrono::sys_time<std::chrono::milliseconds>{
                std::chrono::milliseconds{update.trade.source_timestamp_unix_ms}})},
            {"source", update.trade.source},
        }},
        {"one_minute", bar_json(update.one_minute)},
        {"five_minute", bar_json(update.five_minute)},
    };
}

boost::json::object article_json(const arrakis::database::NewsArticle& article) {
    boost::json::array entities;
    for (const auto& entity : article.entities) entities.emplace_back(std::string_view{entity});
    return {{"article_id", article.article_id}, {"url", article.canonical_url}, {"source", article.source_id}, {"headline", article.headline}, {"body", article.body}, {"published_at", iso_time(article.published_at)}, {"retrieved_at", iso_time(article.retrieved_at)}, {"novelty_score", article.novelty_score}, {"positive_probability", article.positive_probability}, {"neutral_probability", article.neutral_probability}, {"negative_probability", article.negative_probability}, {"sentiment_score", article.sentiment_score}, {"entities", entities}};
}

boost::json::object news_json(
    const arrakis::database::NewsFeatureSnapshot& snapshot,
    const arrakis::news::SectorMembershipResolver* sector_membership) {
    boost::json::array articles;
    boost::json::array mentioned_companies;
    boost::json::array affected_companies;
    boost::json::array affected_holdings;
    boost::json::array dominant_themes;
    boost::json::array supporting_themes;
    std::vector<std::string> unique_companies;
    std::vector<arrakis::news::NewsThemeArticle> theme_articles;
    std::map<std::string, std::pair<double, std::vector<std::string>>, std::less<>> matched_holdings;
    const auto* latest_membership_snapshot = sector_membership == nullptr
        ? nullptr
        : sector_membership->latest_snapshot(snapshot.symbol);
    const auto* membership_snapshot = sector_membership == nullptr
        ? nullptr
        : sector_membership->snapshot_available_before(snapshot.symbol, snapshot.trading_date);
    for (const auto& article : snapshot.articles) {
        auto serialized_article = article_json(article);
        auto extracted_themes = arrakis::news::extract_article_themes(article.headline, article.body);
        boost::json::array article_theme_json;
        for (const auto& theme : extracted_themes) {
            boost::json::array terms;
            for (const auto& term : theme.matched_terms) terms.emplace_back(term);
            article_theme_json.emplace_back(boost::json::object{
                {"theme", theme.theme}, {"label", theme.label}, {"matched_terms", std::move(terms)}});
        }
        serialized_article["themes"] = std::move(article_theme_json);
        theme_articles.push_back({article.article_id, article.sentiment_score, std::move(extracted_themes)});
        articles.push_back(std::move(serialized_article));
        for (const auto& entity : article.entities) {
            if (std::find(unique_companies.begin(), unique_companies.end(), entity) == unique_companies.end()) {
                unique_companies.push_back(entity);
                mentioned_companies.emplace_back(std::string_view{entity});
            }
            if (membership_snapshot == nullptr) continue;
            const auto holding = std::lower_bound(
                membership_snapshot->holdings.begin(), membership_snapshot->holdings.end(), entity,
                [](const arrakis::news::SectorHolding& item, const std::string& symbol) {
                    return item.symbol < symbol;
                });
            if (holding == membership_snapshot->holdings.end() || holding->symbol != entity) continue;
            auto& match = matched_holdings[holding->symbol];
            match.first = holding->weight_percent;
            if (std::find(match.second.begin(), match.second.end(), article.article_id) == match.second.end()) {
                match.second.push_back(article.article_id);
            }
        }
    }
    for (const auto& [symbol, match] : matched_holdings) {
        affected_companies.emplace_back(symbol);
        boost::json::array article_ids;
        for (const auto& article_id : match.second) article_ids.emplace_back(article_id);
        affected_holdings.push_back({
            {"symbol", symbol}, {"weight_percent", match.first}, {"article_ids", article_ids}});
    }
    const auto aggregated_themes = arrakis::news::aggregate_news_themes(theme_articles);
    for (const auto& theme : aggregated_themes) {
        dominant_themes.emplace_back(theme.theme);
        boost::json::array article_ids;
        for (const auto& article_id : theme.article_ids) article_ids.emplace_back(article_id);
        boost::json::array matched_terms;
        for (const auto& term : theme.matched_terms) matched_terms.emplace_back(term);
        supporting_themes.emplace_back(boost::json::object{
            {"theme", theme.theme}, {"label", theme.label}, {"article_count", theme.article_ids.size()},
            {"article_ids", std::move(article_ids)}, {"matched_terms", std::move(matched_terms)},
            {"mean_sentiment_score", theme.mean_sentiment_score}});
    }
    const auto theme_coverage_status = snapshot.articles.empty()
        ? "no_eligible_articles"
        : (aggregated_themes.empty() ? "no_keyword_matches" : "available");
    const bool stale_membership = membership_snapshot == nullptr && latest_membership_snapshot != nullptr &&
        latest_membership_snapshot->effective_from <= snapshot.trading_date &&
        latest_membership_snapshot->available_from < snapshot.trading_date;
    const auto membership_status = sector_membership == nullptr
        ? "membership_data_unavailable"
        : (membership_snapshot != nullptr ? "partial_sec_nport_symbol_mapping"
           : (stale_membership ? "stale_sec_snapshot" : "no_pre_cutoff_sec_snapshot"));
    boost::json::object holdings_metadata{{"status", membership_status}, {"items", affected_holdings}};
    if (membership_snapshot != nullptr) {
        holdings_metadata["source"] = "SEC N-PORT";
        holdings_metadata["effective_from"] = membership_snapshot->effective_from;
        holdings_metadata["available_from"] = membership_snapshot->available_from;
        holdings_metadata["symbol_mapping_complete"] = false;
    } else if (stale_membership) {
        holdings_metadata["last_effective_from"] = latest_membership_snapshot->effective_from;
        holdings_metadata["last_available_from"] = latest_membership_snapshot->available_from;
    }
    boost::json::value features = boost::json::object{};
    boost::system::error_code error;
    if (!snapshot.features_json.empty()) {
        features = boost::json::parse(snapshot.features_json, error);
        if (error) features = boost::json::object{};
    }
    boost::json::value warnings = boost::json::array{};
    if (!snapshot.missing_source_warnings_json.empty()) {
        warnings = boost::json::parse(snapshot.missing_source_warnings_json, error);
        if (error) warnings = boost::json::array{};
    }
    boost::json::value feature_names_hash = nullptr;
    if (features.is_object()) {
        if (const auto* hash = features.as_object().if_contains("feature_schema_sha256");
            hash != nullptr && hash->is_string()) {
            feature_names_hash = *hash;
        }
    }
    return {
        {"symbol", snapshot.symbol}, {"date", snapshot.trading_date},
        {"publication_cutoff", snapshot.cutoff_timestamp},
        {"latest_eligible_article", snapshot.latest_eligible_article_at.empty()
            ? boost::json::value(nullptr) : boost::json::value(snapshot.latest_eligible_article_at)},
        {"coverage_status", snapshot.coverage_status.empty() ? "empty" : snapshot.coverage_status},
        {"feature_schema_hash", snapshot.feature_schema_hash}, {"feature_schema_sha256", feature_names_hash},
        {"features", features}, {"missing_source_warnings", warnings}, {"articles", articles},
        {"mentioned_companies", mentioned_companies}, {"affected_companies", affected_companies},
        {"affected_holdings", holdings_metadata}, {"dominant_themes", dominant_themes},
        {"supporting_themes", supporting_themes},
        {"theme_methodology_version", arrakis::news::kNewsThemeMethodologyVersion},
        {"theme_coverage_status", theme_coverage_status}, {"estimated_news_contribution", nullptr},
        {"model_versions", {{"finbert", "finbert-v1"}, {"tokenizer", "finbert-tokenizer-v1"},
            {"aggregation", "sector-combined-features-v1"},
            {"themes", arrakis::news::kNewsThemeMethodologyVersion},
            {"xgboost", "sector-finbert-xgboost-v1"}}},
        {"research_only_disclaimer", "Research signals only. Not investment advice. No trades are executed by this platform."}};
}

std::vector<float> news_feature_vector(const arrakis::database::NewsFeatureSnapshot& snapshot) {
    boost::system::error_code error;
    const auto parsed = boost::json::parse(snapshot.features_json, error);
    if (error || !parsed.is_object()) throw std::runtime_error("daily news features are missing or malformed");
    const auto* schema = parsed.as_object().if_contains("schema");
    if (schema == nullptr || !schema->is_string() || schema->as_string() != env("ARRAKIS_FEATURE_SCHEMA_HASH", std::string{arrakis::news::kCombinedFeatureSchemaHash})) throw std::runtime_error("daily news feature vector schema is missing or stale");
    const auto* names_hash = parsed.as_object().if_contains("feature_schema_sha256");
    if (names_hash == nullptr || !names_hash->is_string() ||
        names_hash->as_string() != arrakis::news::combined_feature_names_sha256()) {
        throw std::runtime_error("daily news feature-name SHA-256 is missing or mismatched");
    }
    const auto* values = parsed.as_object().if_contains("values");
    if (values == nullptr || !values->is_array() || values->as_array().size() != arrakis::news::kCombinedFeatureCount) throw std::runtime_error("daily news feature vector is missing or has the wrong length");
    std::vector<float> result;
    result.reserve(values->as_array().size());
    for (const auto& value : values->as_array()) {
        if (!value.is_double() && !value.is_int64() && !value.is_uint64()) throw std::runtime_error("daily news feature vector contains a non-numeric value");
        result.push_back(static_cast<float>(value.to_number<double>()));
    }
    return result;
}

boost::json::value route(
    const arrakis::database::PostgresPool* database,
    const LiveMarketStore& market,
    const NewsModelRegistry* news_models,
    const MarketModelRegistry* market_models,
    const arrakis::news::SectorMembershipResolver* sector_membership,
    bool model_validation_required,
    bool market_model_enabled,
    const arrakis::news::FinbertSession* finbert,
    const RuntimeState& runtime,
    std::string_view target,
    unsigned& status) {
    const auto path = split_path(target);
    // The prediction endpoint serves both the news-enhanced sector model and
    // the market-only candidate.  The export job can request the latter
    // explicitly so a loaded news registry does not shadow the market route.
    const bool market_prediction_requested = query_value(target, "model") == "market";
    const bool database_healthy = database != nullptr && database->healthy();
    const auto* fallback_database = database_healthy ? database : nullptr;
    if (target == "/health") return {
        {"status", "ok"},
        {"news_model_count", news_models == nullptr ? 0 : news_models->size()},
        {"market_model_count", market_models == nullptr ? 0 : market_models->size()},
    };
    if (target == "/ready") {
        const bool live_data_available = market.sequence() != 0;
        const bool ready = live_data_available || database_healthy;
        if (!ready) status = 503;
        return {
            {"status", ready ? "ready" : "not_ready"},
            {"market_stream", runtime.kafka_consumer_running.load() ? (live_data_available ? "live" : "listening") : "unavailable"},
            {"database_fallback", database_healthy ? "available" : "unavailable"},
            {"market_data_available", ready},
        };
    }
    if (target == "/api/v1/system/status") {
        std::optional<MarketBar> latest;
        bool live_data = false;
        const auto etfs = market.etfs();
        for (const auto& etf : etfs) {
            const auto live = market.latest(etf.symbol, "1m");
            live_data = live_data || live.has_value();
            const auto bar = newest_bar(fallback_database, market, etf.symbol, "1m");
            if (bar && (!latest || bar->bar_end > latest->bar_end)) latest = bar;
        }
        const auto now = std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::system_clock::now());
        const auto age = latest ? std::chrono::duration_cast<std::chrono::seconds>(now - std::chrono::time_point_cast<std::chrono::seconds>(latest->bar_end)).count() : -1;
        return {{"database", database_healthy ? "ml-ready" : "unavailable"}, {"market_data_source", live_data ? "finnhub-websocket-via-kafka+database" : (database_healthy ? "database-fallback" : "finnhub-websocket-via-kafka")}, {"market_data_status", latest ? (age <= 120 ? "fresh" : "stale") : "waiting_for_stream"}, {"latest_bar_end", latest ? boost::json::value(iso_time(latest->bar_end)) : boost::json::value(nullptr)}, {"latest_bar_age_seconds", latest ? boost::json::value(age) : boost::json::value(nullptr)}, {"active_etfs", etfs.size()}, {"ml_available", (news_models != nullptr && news_models->size() > 0) || (market_models != nullptr && market_models->size() > 0)}, {"news_model_count", news_models == nullptr ? 0 : news_models->size()}, {"market_model_count", market_models == nullptr ? 0 : market_models->size()}};
    }
    if (path.size() >= 5 && path[0] == "api" && path[1] == "v1" && path[2] == "etfs" && path[4] == "prediction" &&
        (market_prediction_requested || news_models == nullptr || news_models->find(path[3]) == nullptr)) {
        const auto symbol = path[3];
        if (!market.supports(symbol)) { status = 404; return error_json("UNKNOWN_ETF", "ETF is not in the configured universe."); }
        const auto date = query_value(target, "date");
        if (!std::regex_match(date, std::regex(R"(\d{4}-\d{2}-\d{2})"))) { status = 400; return error_json("INVALID_DATE", "date must be YYYY-MM-DD."); }
        if (market_models == nullptr || market_models->find(symbol) == nullptr) {
            status = 503;
            return error_json(
                model_validation_required ? "NO_VALIDATED_MODEL" : "MODEL_UNAVAILABLE",
                model_validation_required
                    ? "No validated research model is enabled; no fallback prediction is available."
                    : "No market model artifact is deployed for " + symbol + "."
            );
        }
        const auto* entry = market_models->find(symbol);
        // A candidate that has not cleared the chronological promotion gate is
        // still publishable when it is explicitly enabled -- the same bargain
        // ARRAKIS_NEWS_MODEL_ENABLED strikes for the sector documents below.
        // The provenance stays truthful either way: model_validated and
        // prediction_status report the gate, not the enable flag.
        if (!entry->promotion_eligible && !market_model_enabled) {
            status = 503;
            return error_json("NO_VALIDATED_MODEL", "A " + symbol + " model candidate is deployed, but it has not cleared the chronological promotion gate.");
        }
        if (!database_healthy) {
            status = 503;
            return error_json("ML_DATABASE_UNAVAILABLE", "The market feature database is unavailable.");
        }
        const auto cutoff = arrakis::database::session_close_unix_ms(date);
        const auto target_days = market_days(database->daily_market_bars(symbol, cutoff));
        const auto spy_days = market_days(database->daily_market_bars("SPY", cutoff));
        const auto market_values = arrakis::news::market_feature_vector(target_days, spy_days, date);
        if (!market_values.has_value()) {
            status = 409;
            return error_json("FEATURES_UNAVAILABLE", "Market history is insufficient for " + symbol + " on " + date + ".");
        }
        std::vector<float> features;
        features.reserve(market_values->size());
        for (const auto value : *market_values) features.push_back(static_cast<float>(value));
        const auto probability = entry->model->predict(features);
        const auto signal = probability > 0.55 ? "Bullish" : probability < 0.45 ? "Bearish" : "Neutral";
        return {{"symbol", symbol}, {"date", date}, {"publication_cutoff", iso_time(std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{cutoff}})}, {"coverage_status", "complete"}, {"feature_schema_hash", "market-features-v1"}, {"features", boost::json::object{}}, {"articles", boost::json::array{}}, {"prediction", {{"direction", signal}, {"probability_positive_return", probability}, {"threshold", 0.5}, {"model_id", entry->model_id}}}, {"model_validated", entry->promotion_eligible}, {"prediction_status", entry->promotion_eligible ? "validated" : "experimental"}, {"model_versions", {{"xgboost", entry->model_id}}}, {"research_only_disclaimer", "Research signals only. Not investment advice. No trades are executed by this platform."}};
    }
    if (!market_prediction_requested && path.size() >= 5 && path[0] == "api" && path[1] == "v1" && path[2] == "etfs" &&
        (path[4] == "news" || path[4] == "nlp-features" || path[4] == "insights" || path[4] == "prediction")) {
        const auto symbol = path[3];
        if (!market.supports(symbol)) { status = 404; return error_json("UNKNOWN_ETF", "ETF is not in the configured universe."); }
        const auto date = query_value(target, "date");
        if (!std::regex_match(date, std::regex(R"(\d{4}-\d{2}-\d{2})"))) { status = 400; return error_json("INVALID_DATE", "date must be YYYY-MM-DD."); }
        if (!database_healthy) {
            status = 503;
            return error_json("ML_DATABASE_UNAVAILABLE", "The ML feature database is unavailable; live market data is unaffected.");
        }
        const bool latest_on_or_before = query_value(target, "latest") == "true";
        // Context ETFs have no news snapshot; their published document is the record.
        if (path[4] == "insights" && (news_models == nullptr || news_models->find(symbol) == nullptr)) {
            const auto persisted = database->research_signal(symbol, date, latest_on_or_before);
            if (persisted) {
                boost::system::error_code parse_error;
                const auto document = boost::json::parse(persisted->document_json, parse_error);
                if (parse_error || !document.is_object()) {
                    status = 500;
                    return error_json("PERSISTED_SIGNAL_INVALID", "The stored research document is malformed.");
                }
                return document.as_object();
            }
        }
        const auto snapshot = database->news_snapshot(symbol, date, 20, latest_on_or_before);
        if (latest_on_or_before && snapshot.coverage_status.empty()) {
            status = 404;
            return error_json("FEATURES_UNAVAILABLE", "No stored research document exists on or before " + date + " for " + symbol + ".");
        }
        if (!snapshot.feature_schema_hash.empty() && snapshot.feature_schema_hash != env("ARRAKIS_FEATURE_SCHEMA_HASH", std::string{arrakis::news::kCombinedFeatureSchemaHash})) { status = 409; return error_json("FEATURE_SCHEMA_MISMATCH", "Stored news features do not match the active model schema."); }
        if (path[4] == "news" || path[4] == "nlp-features") return news_json(snapshot, sector_membership);
        const auto* model_entry = news_models == nullptr ? nullptr : news_models->find(symbol);
        if (model_entry != nullptr &&
            (path[4] == "insights" || path[4] == "prediction")) {
            const auto persisted = database->research_signal(symbol, date, latest_on_or_before);
            if (persisted && persisted->trading_date == snapshot.trading_date &&
                persisted->cutoff_timestamp == snapshot.cutoff_timestamp &&
                persisted->coverage_status == snapshot.coverage_status &&
                persisted->feature_schema_hash == snapshot.feature_schema_hash) {
                boost::system::error_code parse_error;
                const auto document_value = boost::json::parse(persisted->document_json, parse_error);
                if (parse_error || !document_value.is_object()) {
                    status = 500;
                    return error_json("PERSISTED_SIGNAL_INVALID", "The stored stream prediction document is malformed.");
                }
                const auto& document = document_value.as_object();
                const auto* document_symbol = document.if_contains("symbol");
                const auto* document_date = document.if_contains("date");
                const auto* prediction_value = document.if_contains("prediction");
                const auto* document_validated = document.if_contains("model_validated");
                const auto* document_schema = document.if_contains("feature_schema_hash");
                const auto* confidence_calibrated = document.if_contains("confidence_calibrated");
                if (document_symbol == nullptr || !document_symbol->is_string() || document_symbol->as_string() != symbol ||
                    document_date == nullptr || !document_date->is_string() || document_date->as_string() != snapshot.trading_date ||
                    prediction_value == nullptr || !prediction_value->is_object() ||
                    document_validated == nullptr || !document_validated->is_bool() ||
                    document_validated->as_bool() != persisted->model_validated ||
                    document_schema == nullptr || !document_schema->is_string() ||
                    document_schema->as_string() != arrakis::news::kCombinedFeatureSchemaHash) {
                    status = 500;
                    return error_json("PERSISTED_SIGNAL_INVALID", "The stored stream prediction does not match its database metadata.");
                }
                const auto& prediction = prediction_value->as_object();
                const auto* direction = prediction.if_contains("direction");
                const auto* probability = prediction.if_contains("probability_positive_return");
                const auto* threshold = prediction.if_contains("threshold");
                const auto* model_id = prediction.if_contains("model_id");
                if (direction == nullptr || !direction->is_string() ||
                    (direction->as_string() != "Bullish" && direction->as_string() != "Neutral" && direction->as_string() != "Bearish") ||
                    probability == nullptr || !probability->is_number() || !std::isfinite(probability->to_number<double>()) ||
                    probability->to_number<double>() < 0.0 || probability->to_number<double>() > 1.0 ||
                    threshold == nullptr || !threshold->is_number() ||
                    std::abs(threshold->to_number<double>() - model_entry->threshold) > 1.0e-12 ||
                    model_id == nullptr || !model_id->is_string() || model_id->as_string() != model_entry->model_id ||
                    confidence_calibrated == nullptr || !confidence_calibrated->is_bool() || confidence_calibrated->as_bool()) {
                    status = 500;
                    return error_json("PERSISTED_SIGNAL_INVALID", "The stored stream prediction failed model or probability checks.");
                }
                auto insight = news_json(snapshot, sector_membership);
                insight["prediction"] = *prediction_value;
                insight["model_validated"] = persisted->model_validated;
                if (const auto* prediction_status = document.if_contains("prediction_status");
                    prediction_status != nullptr && prediction_status->is_string()) {
                    insight["prediction_status"] = *prediction_status;
                }
                insight["confidence_calibrated"] = false;
                insight["generated_at"] = persisted->generated_at;
                insight["source_event_id"] = persisted->source_event_id;
                insight["prediction_source"] = "persisted_kafka_signal";
                insight["run_kind"] = persisted->run_kind;
                insight["signal_of_record"] = persisted->run_kind == "post_close";
                if (const auto* window_start = document.if_contains("window_start");
                    window_start != nullptr && window_start->is_string()) {
                    insight["window_start"] = *window_start;
                }
                if (const auto* model_versions = document.if_contains("model_versions");
                    model_versions != nullptr && model_versions->is_object()) {
                    insight["model_versions"] = *model_versions;
                }
                insight["why_model_moved"] = "The persisted stream model used this point-in-time feature snapshot; no unsupported explanation is generated.";
                return insight;
            }
        }
        if (model_entry == nullptr || finbert == nullptr || !finbert->ready()) {
            status = 503;
            return error_json(
                model_validation_required ? "NO_VALIDATED_MODEL" : "MODEL_UNAVAILABLE",
                model_validation_required
                    ? "No validated research model is enabled; no fallback prediction is available."
                    : "The versioned FinBERT ONNX and sector model artifacts are not available."
            );
        }
        std::vector<float> features;
        try {
            features = news_feature_vector(snapshot);
        } catch (const std::exception& error) {
            status = 409;
            return error_json("FEATURE_SCHEMA_MISMATCH", error.what());
        }
        const auto probability = model_entry->model->predict(features);
        const auto signal = probability >= model_entry->threshold ? "Bullish" : "Bearish";
        status = 200;
        auto insight = news_json(snapshot, sector_membership);
        insight["prediction"] = {{"direction", signal}, {"probability_positive_return", probability}, {"threshold", model_entry->threshold}, {"model_id", model_entry->model_id}};
        insight["model_validated"] = model_entry->promotion_eligible;
        insight["prediction_status"] = model_entry->promotion_eligible ? "validated" : "experimental";
        insight["model_versions"].as_object()["xgboost"] = model_entry->model_id;
        insight["why_model_moved"] = "Feature attribution is limited to persisted article and aggregate features; no unsupported explanation is generated.";
        return insight;
    }
    if (target == "/api/v1/recommendation" || target.starts_with("/api/v1/recommendation?")) { status = 410; return error_json("ENDPOINT_RETIRED", "Use the date-scoped ETF prediction endpoint."); }
    if (target == "/api/v1/etfs") {
        boost::json::array data;
        for (const auto& etf : market.etfs()) data.push_back({{"symbol", etf.symbol}, {"name", etf.name}, {"category", etf.category}, {"active", etf.active}});
        return {{"data", data}};
    }
    if (target == "/api/v1/market/snapshot") {
        boost::json::array data;
        bool used_live = false;
        bool used_database = false;
        for (const auto& etf : market.etfs()) {
            const auto live = market.latest(etf.symbol, "1m");
            const auto persisted = fallback_database != nullptr
                ? fallback_database->latest_bar(etf.symbol, "1m") : std::nullopt;
            const auto latest = persisted && (!live || persisted->bar_end > live->bar_end)
                ? persisted : live;
            const bool from_database = latest && persisted && latest->event_id == persisted->event_id;
            used_database = used_database || from_database;
            used_live = used_live || (latest && !from_database);
            data.push_back({{"symbol", etf.symbol}, {"name", etf.name}, {"category", etf.category}, {"source", from_database ? "database-fallback" : "live-stream"}, {"bar", latest ? boost::json::value(bar_json(*latest)) : boost::json::value(nullptr)}});
        }
        const auto source = used_live && used_database ? "live+database-fallback"
            : (used_database ? "database-fallback" : "finnhub-websocket-via-kafka");
        return {{"source", source}, {"data", data}};
    }
    if (path.size() >= 4 && path[0] == "api" && path[1] == "v1" && path[2] == "etfs") {
        const std::string symbol = path[3];
        if (!market.supports(symbol)) { status = 404; return error_json("ETF_NOT_FOUND", "ETF symbol is not supported."); }
        if (path.size() == 5 && path[4] == "latest") return latest_payload(fallback_database, market, symbol);
        if (path.size() == 5 && (path[4] == "bars" || path[4] == "intraday")) {
            const std::string interval = query_value(target, "interval").empty() ? "1m" : query_value(target, "interval");
            if (interval != "1m" && interval != "5m") { status = 400; return error_json("INVALID_INTERVAL", "interval must be 1m or 5m."); }
            const auto from = parse_iso(query_value(target, "from"));
            const auto to = parse_iso(query_value(target, "to"));
            const auto date = parse_iso(query_value(target, "date"));
            if ((!query_value(target, "from").empty() && !from) ||
                (!query_value(target, "to").empty() && !to) ||
                (!query_value(target, "date").empty() && !date)) {
                status = 400;
                return error_json("INVALID_TIMESTAMP", "from, to, and date must be ISO UTC timestamps.");
            }
            const auto start = date ? date : from;
            const auto end = date ? std::optional<std::chrono::sys_time<std::chrono::milliseconds>>(*date + std::chrono::hours(24)) : to;
            const auto limit_text = query_value(target, "limit");
            const auto limit = limit_text.empty() ? std::size_t{120} : static_cast<std::size_t>(std::stoul(limit_text));
            if (limit == 0 || limit > 2000) { status = 400; return error_json("INVALID_LIMIT", "limit must be between 1 and 2000."); }
            boost::json::array data;
            const auto live = market.bars(symbol, interval, start, end, limit);
            for (const auto& bar : merged_bars(fallback_database, market, symbol, interval, start, end, limit)) data.push_back(bar_json(bar));
            const auto source = fallback_database != nullptr
                ? (live.empty() ? "database-fallback" : "live+database-fallback")
                : "finnhub-websocket-via-kafka";
            return {{"symbol", symbol}, {"interval", interval}, {"source", source}, {"data", data}};
        }
    }
    status = 404;
    return error_json("NOT_FOUND", "Route not found.");
}

http::response<http::string_body> handle(
    const arrakis::database::PostgresPool* database,
    const LiveMarketStore& market,
    const NewsModelRegistry* news_models,
    const MarketModelRegistry* market_models,
    const arrakis::news::SectorMembershipResolver* sector_membership,
    bool model_validation_required,
    bool market_model_enabled,
    const arrakis::news::FinbertSession* finbert,
    RuntimeState& runtime,
    const http::request<http::string_body>& request) {
    runtime.api_requests.fetch_add(1);
    if (request.method() != http::verb::get) {
        http::response<http::string_body> response{http::status::method_not_allowed, request.version()};
        response.set(http::field::content_type, "application/json");
        response.set(http::field::allow, "GET, OPTIONS");
        response.body() = json_string(error_json("METHOD_NOT_ALLOWED", "Only GET requests are supported."));
        response.prepare_payload();
        return response;
    }
    if (request.target() == "/metrics") {
        http::response<http::string_body> response{http::status::ok, request.version()};
        response.set(http::field::content_type, "text/plain; version=0.0.4");
        response.set(http::field::access_control_allow_origin, env("CORS_ALLOWED_ORIGINS", "http://localhost:3000"));
        std::int64_t latest_age_seconds = -1;
        for (const auto& etf : market.etfs()) {
            const auto bar = market.latest(etf.symbol, "1m");
            if (!bar) continue;
            const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now() - bar->bar_end).count();
            if (latest_age_seconds < 0 || age < latest_age_seconds) latest_age_seconds = age;
        }
        response.body() =
            "# TYPE api_requests_total counter\napi_requests_total " +
            std::to_string(runtime.api_requests.load()) +
            "\n# TYPE market_api_connection_errors_total counter\nmarket_api_connection_errors_total " +
            std::to_string(runtime.connection_errors.load()) +
            "\n# TYPE market_api_kafka_records_total counter\nmarket_api_kafka_records_total " +
            std::to_string(runtime.kafka_records.load()) +
            "\n# TYPE market_api_kafka_rejected_records_total counter\nmarket_api_kafka_rejected_records_total " +
            std::to_string(runtime.kafka_rejected_records.load()) +
            "\n# TYPE market_api_kafka_offset_commit_deferrals_total counter\nmarket_api_kafka_offset_commit_deferrals_total " +
            std::to_string(runtime.kafka_commit_deferrals.load()) +
            "\n# TYPE market_api_kafka_consumer_running gauge\nmarket_api_kafka_consumer_running " +
            std::to_string(runtime.kafka_consumer_running.load() ? 1 : 0) +
            "\n# TYPE latest_live_market_bar_age_seconds gauge\nlatest_live_market_bar_age_seconds " +
            std::to_string(latest_age_seconds) + "\n";
        response.prepare_payload();
        return response;
    }
    unsigned status = 200;
    boost::json::value body;
    try { body = route(database, market, news_models, market_models, sector_membership, model_validation_required, market_model_enabled, finbert, runtime, std::string_view(request.target().data(), request.target().size()), status); }
    catch (const std::invalid_argument& error) { status = 400; body = error_json("INVALID_REQUEST", error.what()); }
    catch (const std::exception& error) { status = 500; body = error_json("INTERNAL_ERROR", error.what()); }
    http::response<http::string_body> response{static_cast<http::status>(status), request.version()};
    response.set(http::field::content_type, "application/json");
    response.set(http::field::access_control_allow_origin, env("CORS_ALLOWED_ORIGINS", "http://localhost:3000"));
    response.set(http::field::access_control_allow_methods, "GET,OPTIONS");
    response.set(http::field::access_control_allow_headers, "Content-Type,Authorization,X-Request-Id");
    response.set("X-Request-Id", "market-api-" + std::to_string(request_sequence.fetch_add(1) + 1));
    response.body() = json_string(body);
    response.prepare_payload();
    return response;
}

void serve_live_websocket(
    tcp::socket socket,
    http::request<http::string_body> request,
    const LiveMarketStore& market,
    RuntimeState& runtime) {
    try {
        websocket::stream<tcp::socket> stream(std::move(socket));
        stream.set_option(websocket::stream_base::timeout::suggested(boost::beast::role_type::server));
        stream.set_option(websocket::stream_base::decorator([](websocket::response_type& response) {
            response.set(http::field::server, "arrakis-market-api");
        }));
        stream.accept(request);
        stream.text(true);

        std::uint64_t sequence = market.sequence();
        if (const auto initial = market.last_update()) {
            sequence = initial->sequence;
            const auto payload = json_string(live_update_json(*initial));
            stream.write(net::buffer(payload));
        } else {
            const auto payload = json_string(boost::json::object{
                {"type", "stream_status"},
                {"status", "waiting_for_market_data"},
                {"source", "finnhub-websocket-via-kafka"},
            });
            stream.write(net::buffer(payload));
        }

        for (;;) {
            LiveUpdate update;
            if (market.wait_for_update(sequence, std::chrono::seconds(15), update)) {
                sequence = update.sequence;
                const auto payload = json_string(live_update_json(update));
                stream.write(net::buffer(payload));
            } else {
                const auto heartbeat = json_string(boost::json::object{
                    {"type", "heartbeat"},
                    {"sequence", sequence},
                    {"source", "finnhub-websocket-via-kafka"},
                });
                stream.write(net::buffer(heartbeat));
            }
        }
    } catch (const boost::system::system_error& error) {
        if (error.code() != websocket::error::closed &&
            error.code() != boost::asio::error::operation_aborted &&
            error.code() != boost::asio::error::connection_reset &&
            error.code() != boost::asio::error::broken_pipe) {
            runtime.connection_errors.fetch_add(1);
            std::cerr << "{\"service\":\"market-api\",\"event\":\"websocket_closed\",\"error\":\""
                      << error.what() << "\"}\n";
        }
    } catch (const std::exception& error) {
        runtime.connection_errors.fetch_add(1);
        std::cerr << "{\"service\":\"market-api\",\"event\":\"websocket_connection_error\",\"error\":\""
                  << error.what() << "\"}\n";
    }
}

std::unique_ptr<arrakis::database::PostgresPool> connect_database() {
    try {
        return std::make_unique<arrakis::database::PostgresPool>(
            arrakis::database::database_config_from_environment());
    } catch (const std::exception& error) {
        std::cerr << "{\"service\":\"market-api\",\"event\":\"ml_database_unavailable\",\"error\":\""
                  << error.what() << "\"}\n";
        return nullptr;
    }
}

}  // namespace

int main() {
    try {
        RuntimeState runtime;
        auto database = connect_database();
        auto next_database_retry = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        LiveMarketStore market(env("ARRAKIS_ETF_UNIVERSE", "config/etf_universe.json"));
        const auto market_models = std::make_unique<MarketModelRegistry>(
            env("ARRAKIS_MARKET_MODEL_DIR"), market.etfs());
        std::jthread market_consumer([&market, &runtime](std::stop_token stop_token) {
            auto reconnect_delay = std::chrono::milliseconds(1000);
            while (!stop_token.stop_requested()) {
              try {
                arrakis::streaming::KafkaConsumer consumer(
                    env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092"),
                    env("MARKET_API_CONSUMER_GROUP", "market-api-live-v1"),
                    env("MARKET_RAW_TOPIC", "market.raw.trades"));
                arrakis::streaming::KafkaProducer dead_letter_producer(
                    env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092"), "market-api-live-dlq-v1");
                arrakis::streaming::OffsetCommitFrontier commit_frontier;
                std::unordered_map<std::string, std::uint64_t> active_five_minute_starts;

                const auto commit_ready_offsets = [&] {
                    const auto topic = env("MARKET_RAW_TOPIC", "market.raw.trades");
                    for (const auto& position : commit_frontier.ready()) {
                        if (!consumer.commit_position(topic, position.partition, position.next_offset)) {
                            runtime.kafka_commit_deferrals.fetch_add(1);
                            continue;
                        }
                        commit_frontier.mark_committed(position);
                    }
                };
                const auto dead_letter = [&](const arrakis::streaming::KafkaRecord& record,
                                             std::string_view code, std::string_view description) {
                    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    const auto event = arrakis::streaming::serialize_dead_letter(
                        "market-api", record.payload, code, description, now, record.topic,
                        record.partition, record.offset, record.key);
                    const auto event_id = "market-api:dead-letter:" + record.topic + ":" +
                        std::to_string(record.partition) + ":" + std::to_string(record.offset);
                    dead_letter_producer.publish("dead-letter.events", event_id, event);
                    dead_letter_producer.flush(std::chrono::seconds(5));
                };

                runtime.kafka_consumer_running.store(true);
                while (!stop_token.stop_requested()) {
                    const auto record = consumer.poll(std::chrono::milliseconds(250));
                    if (!record) {
                        commit_ready_offsets();
                        continue;
                    }
                    commit_frontier.observe(*record);

                    arrakis::market::NormalizedTrade trade;
                    try {
                        trade = arrakis::streaming::deserialize_trade(record->payload);
                    } catch (const std::exception& error) {
                        runtime.kafka_rejected_records.fetch_add(1);
                        dead_letter(*record, "invalid_trade_event", error.what());
                        commit_ready_offsets();
                        continue;
                    }

                    const auto five_minute_start =
                        (trade.source_timestamp_unix_ms / 300000U) * 300000U;
                    const auto active = active_five_minute_starts.find(trade.symbol);
                    if (active != active_five_minute_starts.end() &&
                        five_minute_start < active->second) {
                        runtime.kafka_rejected_records.fetch_add(1);
                        dead_letter(*record, "late_market_trade",
                                    "trade arrived after the live five-minute bar advanced");
                        commit_ready_offsets();
                        continue;
                    }
                    if (!market.supports(trade.symbol) || !std::isfinite(trade.price) ||
                        trade.price <= 0.0 || !std::isfinite(trade.volume) || trade.volume < 0.0) {
                        runtime.kafka_rejected_records.fetch_add(1);
                        dead_letter(*record, "invalid_market_trade",
                                    "trade failed symbol or numeric validation");
                        commit_ready_offsets();
                        continue;
                    }

                    if (market.apply(trade)) {
                        runtime.kafka_records.fetch_add(1);
                    }
                    if (active != active_five_minute_starts.end() &&
                        five_minute_start > active->second) {
                        commit_frontier.release(live_bar_key(trade.symbol, active->second));
                    }
                    active_five_minute_starts[trade.symbol] = five_minute_start;
                    commit_frontier.hold(live_bar_key(trade.symbol, five_minute_start),
                                         record->partition, record->offset);
                    commit_ready_offsets();
                }
                dead_letter_producer.flush(std::chrono::seconds(5));
                runtime.kafka_consumer_running.store(false);
                break;
              } catch (const std::exception& error) {
                  runtime.kafka_consumer_running.store(false);
                  std::cerr << "{\"service\":\"market-api\",\"event\":\"live_stream_unavailable\",\"error\":\""
                            << error.what() << "\",\"retry_ms\":" << reconnect_delay.count() << "}\n";
                  for (auto elapsed = std::chrono::milliseconds(0);
                       elapsed < reconnect_delay && !stop_token.stop_requested();
                       elapsed += std::chrono::milliseconds(100)) {
                      std::this_thread::sleep_for(std::chrono::milliseconds(100));
                  }
                  reconnect_delay = std::min(reconnect_delay * 2, std::chrono::milliseconds(30000));
              }
            }
        });
        const bool model_validation_required = !env_true("ARRAKIS_NEWS_MODEL_VALIDATED") && !env_true("ARRAKIS_NEWS_MODEL_ENABLED") &&
                                               !env_true("ARRAKIS_XLK_NEWS_MODEL_VALIDATED") && !env_true("ARRAKIS_XLK_NEWS_MODEL_ENABLED");
        // Opt-in, and separate from the news flag: the market-only baselines
        // are their own model family with their own promotion gate.
        const bool market_model_enabled = env_true("ARRAKIS_MARKET_MODEL_ENABLED");
        std::filesystem::path news_model_dir = env("ARRAKIS_NEWS_MODEL_DIR", "deploy/news_models");
        // Keep the original single-XLK environment usable for local regression
        // fixtures while the default path discovers every configured sector.
        if (std::getenv("ARRAKIS_NEWS_MODEL_DIR") == nullptr) {
            if (const auto* legacy_path = std::getenv("ARRAKIS_XLK_NEWS_MODEL_PATH");
                legacy_path != nullptr && *legacy_path != '\0') {
                news_model_dir = std::filesystem::path{legacy_path}.parent_path();
            }
        }
        const auto finbert_model_path = env("ARRAKIS_FINBERT_ONNX_PATH");
        const auto finbert_vocab_path = env("ARRAKIS_FINBERT_VOCAB_PATH");
        const auto finbert_version = env("ARRAKIS_FINBERT_VERSION", "finbert-v1");
        const auto tokenizer_version = env("ARRAKIS_FINBERT_TOKENIZER_VERSION", "finbert-tokenizer-v1");
        std::string finbert_runtime_sha256;
        std::string tokenizer_sha256;
        try {
            finbert_runtime_sha256 = file_sha256(finbert_model_path);
            tokenizer_sha256 = file_sha256(finbert_vocab_path);
        } catch (const std::exception& error) {
            std::cerr << "{\"service\":\"market-api\",\"event\":\"news_runtime_artifact_unavailable\",\"error\":\""
                      << error.what() << "\"}\n";
        }
        const auto news_models = std::make_unique<NewsModelRegistry>(
            news_model_dir, market.etfs(), finbert_runtime_sha256, tokenizer_sha256,
            finbert_version, tokenizer_version);
        std::unique_ptr<arrakis::news::FinbertSession> finbert;
        try { finbert = std::make_unique<arrakis::news::FinbertSession>(finbert_model_path, finbert_vocab_path, finbert_version, tokenizer_version, static_cast<std::size_t>(std::stoul(env("ARRAKIS_FINBERT_MAX_TOKENS", "128"))), true); }
        catch (const std::exception& error) { std::cerr << "{\"service\":\"market-api\",\"event\":\"finbert_unavailable\",\"error\":\"" << error.what() << "\"}\n"; }
        std::unique_ptr<arrakis::news::SectorMembershipResolver> sector_membership;
        try {
            sector_membership = std::make_unique<arrakis::news::SectorMembershipResolver>(
                arrakis::news::SectorMembershipResolver::from_csv(
                    env("ARRAKIS_SECTOR_HOLDINGS_HISTORY",
                        "data/metadata/sector_holdings_history.csv")));
        } catch (const std::exception& error) {
            std::cerr << "{\"service\":\"market-api\",\"event\":\"sector_membership_unavailable\",\"error\":\""
                      << error.what() << "\"}\n";
        }
        net::io_context io;
        tcp::acceptor acceptor(io, {tcp::v4(), static_cast<unsigned short>(std::stoul(env("MARKET_API_PORT", "8080")))});
        std::cerr << "{\"service\":\"market-api\",\"event\":\"started\"}\n";
        for (;;) {
            tcp::socket socket(io);
            boost::system::error_code error;
            acceptor.accept(socket, error);
            if (error) {
                runtime.connection_errors.fetch_add(1);
                std::cerr << "{\"service\":\"market-api\",\"event\":\"accept_error\",\"error\":\""
                          << error.message() << "\"}\n";
                continue;
            }
            if (!database && std::chrono::steady_clock::now() >= next_database_retry) {
                database = connect_database();
                next_database_retry = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            }
            boost::beast::tcp_stream transport(std::move(socket));
            transport.expires_after(std::chrono::seconds(10));
            boost::beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(transport, buffer, request, error);
            if (error) {
                if (error != http::error::end_of_stream &&
                    error != boost::asio::error::operation_aborted &&
                    error != boost::asio::error::connection_reset) {
                    runtime.connection_errors.fetch_add(1);
                    std::cerr << "{\"service\":\"market-api\",\"event\":\"http_read_error\",\"error\":\""
                              << error.message() << "\"}\n";
                }
                continue;
            }
            if (websocket::is_upgrade(request) && request.target() == "/ws/v1/market") {
                std::thread(
                    [stream_socket = transport.release_socket(),
                     stream_request = std::move(request),
                     &market,
                     &runtime]() mutable {
                        serve_live_websocket(
                            std::move(stream_socket), std::move(stream_request), market, runtime);
                    })
                    .detach();
                continue;
            }
            auto response = request.method() == http::verb::options
                ? http::response<http::string_body>{http::status::no_content, request.version()}
                : handle(database.get(), market, news_models.get(), market_models.get(),
                         sector_membership.get(), model_validation_required, market_model_enabled,
                         finbert.get(), runtime, request);
            if (request.method() == http::verb::options) runtime.api_requests.fetch_add(1);
            response.set(http::field::access_control_allow_origin, env("CORS_ALLOWED_ORIGINS", "http://localhost:3000"));
            response.set(http::field::access_control_allow_methods, "GET,OPTIONS");
            response.set(http::field::access_control_allow_headers, "Content-Type,Authorization,X-Request-Id");
            response.keep_alive(false);
            transport.expires_after(std::chrono::seconds(10));
            http::write(transport, response, error);
            if (error && error != boost::asio::error::connection_reset &&
                error != boost::asio::error::broken_pipe) {
                runtime.connection_errors.fetch_add(1);
                std::cerr << "{\"service\":\"market-api\",\"event\":\"http_write_error\",\"error\":\""
                          << error.message() << "\"}\n";
            }
            transport.socket().shutdown(tcp::socket::shutdown_send, error);
        }
    } catch (const std::exception& error) {
        std::cerr << "{\"service\":\"market-api\",\"event\":\"fatal\",\"error\":\"" << error.what() << "\"}\n";
        return EXIT_FAILURE;
    }
}
