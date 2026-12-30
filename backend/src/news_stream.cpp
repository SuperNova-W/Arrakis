#include "arrakis/serialization/news_serialization.hpp"
#include "arrakis/historical_data/historical_data.hpp"
#include "arrakis/news/news_polling.hpp"
#include "arrakis/streaming/kafka.hpp"

#include <boost/json.hpp>
#include <openssl/sha.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <map>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {
std::string env(const char* name, std::string fallback = {}) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::move(fallback) : std::string(value);
}

std::int64_t env_int(const char* name, std::int64_t fallback) {
    const auto value = env(name);
    return value.empty() ? fallback : std::stoll(value);
}

std::string utc_date(std::chrono::system_clock::time_point value) {
    const auto time = std::chrono::system_clock::to_time_t(value);
    std::tm utc{};
    gmtime_r(&time, &utc);
    std::ostringstream output;
    output << std::put_time(&utc, "%Y-%m-%d");
    return output.str();
}

std::string sha256(std::string_view value) {
    unsigned char digest[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto byte : digest) output << std::setw(2) << static_cast<unsigned int>(byte);
    return output.str();
}

std::string required_string(const boost::json::object& object, std::string_view key) {
    const auto* value = object.if_contains(key);
    if (value == nullptr || !value->is_string() || value->as_string().empty()) throw std::invalid_argument("news article missing " + std::string(key));
    return std::string(value->as_string());
}

std::int64_t required_int(const boost::json::object& object, std::string_view key) {
    const auto* value = object.if_contains(key);
    if (value == nullptr || !value->is_int64() || value->as_int64() <= 0) throw std::invalid_argument("news article has invalid " + std::string(key));
    return value->as_int64();
}

arrakis::news::Article parse(std::string_view line) {
    boost::system::error_code error;
    const auto value = boost::json::parse(line, error);
    if (error || !value.is_object()) throw std::invalid_argument("news fixture line is not a JSON object");
    const auto& object = value.as_object();
    arrakis::news::Article article;
    article.canonical_url = required_string(object, "canonical_url");
    article.source_id = required_string(object, "source_id");
    article.headline = required_string(object, "headline");
    article.body = object.if_contains("body") && object.at("body").is_string() ? std::string(object.at("body").as_string()) : article.headline;
    article.published_at_unix_ms = required_int(object, "published_at_unix_ms");
    article.retrieved_at_unix_ms = required_int(object, "retrieved_at_unix_ms");
    article.language = object.if_contains("language") && object.at("language").is_string() ? std::string(object.at("language").as_string()) : "en";
    article.normalized_content_hash = sha256(article.headline + "\n" + article.body);
    article.article_id = "news:sha256:" + sha256(article.canonical_url + "\n" + article.normalized_content_hash);
    if (const auto* entities = object.if_contains("entities"); entities != nullptr && entities->is_array()) {
        for (const auto& entity : entities->as_array()) if (entity.is_string()) article.entity_ids.emplace_back(entity.as_string());
    }
    if (article.entity_ids.empty()) article.entity_ids.emplace_back("XLK");
    return article;
}

arrakis::news::Article from_finnhub(const arrakis::historical_data::NewsStory& story, std::string_view symbol) {
    arrakis::news::Article article;
    article.canonical_url = story.url; article.source_id = story.source.empty() ? "finnhub-company-news" : story.source; article.headline = story.headline; article.body = story.summary; article.published_at_unix_ms = story.published_at_unix_seconds * 1000; article.retrieved_at_unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); article.normalized_content_hash = sha256(article.headline + "\n" + article.body); article.article_id = "news:sha256:" + sha256(article.canonical_url + "\n" + article.normalized_content_hash); article.entity_ids = {std::string(symbol), "sector:" + std::string(symbol)}; return article;
}

// Article carries the ETF, the constituent that surfaced it, and the sector, so
// the enricher's entity-weighted features have something to key on. Training
// data is built from constituent-company news, so the live tags must name the
// constituent too, not just the ETF.
arrakis::news::Article from_constituent_news(
    const arrakis::historical_data::NewsStory& story,
    std::string_view etf,
    std::string_view constituent
) {
    auto article = from_finnhub(story, etf);
    article.entity_ids = {std::string(etf), "company:" + std::string(constituent), "sector:" + std::string(etf)};
    return article;
}

std::string json_escape(std::string_view value) {
    std::string output;
    for (const auto character : value) {
        if (character == '"' || character == '\\') output.push_back('\\');
        if (static_cast<unsigned char>(character) < 0x20) { output.push_back(' '); continue; }
        output.push_back(character);
    }
    return output;
}

bool is_rate_limited(const std::exception& error) {
    return std::string_view{error.what()}.find("429") != std::string_view::npos;
}

// Finnhub's free tier allows roughly 60 calls/minute. Polling the ETF plus the
// configured top 20 pollable holdings takes about 31.5 seconds per sector at
// the default 1.5-second spacing; all 11 sectors fit in a single hourly run.
std::vector<arrakis::historical_data::NewsStory> fetch_with_backoff(
    arrakis::historical_data::FinnhubClient& client,
    const std::string& symbol,
    const std::string& from,
    const std::string& to,
    const int max_attempts,
    std::chrono::milliseconds backoff,
    const std::chrono::milliseconds max_backoff
) {
    for (int attempt = 1;; ++attempt) {
        try {
            return client.get_company_news(symbol, from, to);
        } catch (const std::exception& error) {
            const bool throttled = is_rate_limited(error);
            if (!throttled || attempt >= max_attempts) throw;
            std::cerr << "{\"service\":\"news-ingestion\",\"event\":\"rate_limited\",\"symbol\":\""
                      << json_escape(symbol) << "\",\"attempt\":" << attempt
                      << ",\"backoff_ms\":" << backoff.count() << "}\n";
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, max_backoff);
        }
    }
}

}

int main(int argc, char** argv) {
    try {
        arrakis::streaming::KafkaProducer producer(env("KAFKA_BOOTSTRAP_SERVERS", "localhost:9092"), "news-ingestion-v1");
        if (env("ARRAKIS_KAFKA_CREATE_TOPICS") == "true") {
            producer.ensure_topic(env("NEWS_RAW_TOPIC", "news.raw.articles"));
            producer.ensure_topic(env("MARKET_RAW_TOPIC", "market.raw.trades"));
            producer.ensure_topic(env("NEWS_ENRICHED_TOPIC", "news.enriched.features"));
        }
        std::uint64_t published = 0;
        std::unordered_set<std::string> published_ids;
        const auto publish = [&](const arrakis::news::Article& article) {
            if (published_ids.size() >= 10000) published_ids.clear();
            const auto key = article.entity_ids.empty() ? std::string{"unknown"} : article.entity_ids.front();
            // One poller can serve several ETFs; the same story counts for each of them.
            if (!published_ids.insert(key + "\n" + article.article_id).second) return;
            const auto payload = arrakis::news::serialize_article(article);
            producer.publish(env("NEWS_RAW_TOPIC", "news.raw.articles"), key, payload);
            producer.poll_events(std::chrono::milliseconds{0});
            ++published;
        };
        if (argc == 3 && std::string_view(argv[1]) == "--fixture") {
            std::ifstream input(argv[2]);
            if (!input) throw std::runtime_error("cannot open news fixture");
            std::string line;
            while (std::getline(input, line)) if (!line.empty()) publish(parse(line));
        } else if (argc == 5 && std::string_view(argv[1]) == "--finnhub") {
            arrakis::historical_data::FinnhubClient client({.api_key = env("FINNHUB_API_KEY")});
            for (const auto& story : client.get_company_news(argv[2], argv[3], argv[4])) publish(from_finnhub(story, argv[2]));
        } else if (argc == 3 && (std::string_view(argv[1]) == "--finnhub-poll" || std::string_view(argv[1]) == "--finnhub-once")) {
            const bool run_once = std::string_view(argv[1]) == "--finnhub-once";
            std::vector<std::string> symbols;
            {
                std::stringstream list{std::string(argv[2])};
                for (std::string item; std::getline(list, item, ',');) if (!item.empty()) symbols.push_back(item);
            }
            if (symbols.empty()) throw std::invalid_argument("news polling needs at least one ETF symbol");
            const auto interval = std::chrono::seconds{env_int("NEWS_POLL_INTERVAL_SECONDS", 900)};
            const auto lookback = std::chrono::hours{24 * env_int("NEWS_POLL_LOOKBACK_DAYS", 3)};
            const auto request_spacing = std::chrono::milliseconds{env_int("NEWS_POLL_REQUEST_SPACING_MS", 1500)};
            const auto max_attempts = static_cast<int>(env_int("NEWS_POLL_MAX_ATTEMPTS", 5));
            const auto initial_backoff = std::chrono::milliseconds{env_int("NEWS_POLL_BACKOFF_MS", 5000)};
            const auto max_backoff = std::chrono::milliseconds{env_int("NEWS_POLL_MAX_BACKOFF_MS", 120000)};
            if (interval.count() <= 0 || lookback.count() <= 0) throw std::invalid_argument("NEWS_POLL_INTERVAL_SECONDS and NEWS_POLL_LOOKBACK_DAYS must be positive");
            if (request_spacing.count() < 0 || max_attempts < 1 || initial_backoff.count() <= 0) throw std::invalid_argument("NEWS_POLL_REQUEST_SPACING_MS must be non-negative, NEWS_POLL_MAX_ATTEMPTS >= 1, NEWS_POLL_BACKOFF_MS positive");

            const auto history_path = env("ARRAKIS_SECTOR_HOLDINGS_HISTORY",
                "data/metadata/sector_holdings_history.csv");
            const auto membership = arrakis::news::SectorMembershipResolver::from_csv(history_path);
            const auto max_constituents = env_int("NEWS_POLL_MAX_CONSTITUENTS", 20);
            if (max_constituents < 0 || max_constituents > 100)
                throw std::invalid_argument("NEWS_POLL_MAX_CONSTITUENTS must be in [0, 100]");
            std::cerr << "{\"service\":\"news-ingestion\",\"event\":\"membership_loaded\",\"path\":\""
                      << json_escape(history_path) << "\",\"max_constituents\":" << max_constituents
                      << ",\"selection\":\"top_weight_pollable\"}\n";

            for (;;) {
              for (std::size_t index = 0; index < symbols.size(); ++index) {
                const auto& symbol = symbols[index];
                if (index > 0) std::this_thread::sleep_for(request_spacing);
                const auto requested_date = env("NEWS_TRADING_DATE");
                const auto now = requested_date.empty() ? std::chrono::system_clock::now()
                    : arrakis::historical_data::parse_datetime(requested_date + "T12:00:00Z");
                const auto from = utc_date(now - lookback);
                const auto to = utc_date(now);
                const auto selected = arrakis::news::select_news_poll_universe(
                    membership, symbol, to, static_cast<std::size_t>(max_constituents));
                const auto& universe = selected.symbols;
                if (!selected.holdings_snapshot_found) {
                    std::cerr << "{\"service\":\"news-ingestion\",\"event\":\"no_constituents_resolved\""
                              << ",\"date\":\"" << to << "\",\"sector\":\"" << symbol
                              << "\",\"note\":\"no fresh SEC snapshot; polling ETF only\"}\n";
                }

                arrakis::historical_data::FinnhubClient client({.api_key = env("FINNHUB_API_KEY")});
                std::size_t requested = 0;
                std::size_t failed = 0;
                // The same article is often returned for several constituents.
                // Merge their entity tags before publishing so a story about
                // both MSFT and NVDA is tagged with both.
                std::map<std::string, arrakis::news::Article> batch;
                for (const auto& ticker : universe) {
                    if (requested > 0 && request_spacing.count() > 0) std::this_thread::sleep_for(request_spacing);
                    ++requested;
                    try {
                        const auto stories = fetch_with_backoff(client, ticker, from, to, max_attempts, initial_backoff, max_backoff);
                        for (const auto& story : stories) {
                            auto article = ticker == symbol ? from_finnhub(story, symbol)
                                                            : from_constituent_news(story, symbol, ticker);
                            const auto [entry, inserted] = batch.try_emplace(article.article_id, std::move(article));
                            if (inserted) continue;
                            const auto tag = "company:" + ticker;
                            if (ticker != symbol && std::ranges::find(entry->second.entity_ids, tag) == entry->second.entity_ids.end()) {
                                entry->second.entity_ids.push_back(tag);
                            }
                        }
                    } catch (const std::exception& error) {
                        // One bad ticker must not kill a long-running poller.
                        ++failed;
                        std::cerr << "{\"service\":\"news-ingestion\",\"event\":\"fetch_failed\",\"symbol\":\""
                                  << json_escape(ticker) << "\",\"error\":\"" << json_escape(error.what()) << "\"}\n";
                    }
                }
                // A batch is publishable only after every provider request succeeds.
                // Empty successful responses are legitimate; failed requests are not
                // evidence of an empty news day. Never overwrite good data with them.
                if (run_once && failed > 0) {
                    throw std::runtime_error("News poll incomplete: " + std::to_string(failed) +
                        " of " + std::to_string(requested) + " requests failed; refusing publication");
                }
                for (const auto& [article_id, article] : batch) {
                    static_cast<void>(article_id);
                    publish(article);
                }
                producer.flush(std::chrono::seconds{10});
                std::cerr << "{\"service\":\"news-ingestion\",\"event\":\"poll_complete\",\"symbol\":\""
                          << symbol << "\",\"constituents\":" << universe.size() - 1
                          << ",\"skipped_non_pollable\":" << selected.skipped_non_pollable
                          << ",\"requests\":" << requested << ",\"failed_requests\":" << failed
                          << ",\"unique_articles\":" << batch.size()
                          << ",\"published_total\":" << published << "}\n";
              }
                if (run_once) break;
                std::this_thread::sleep_for(interval);
            }
        } else {
            throw std::invalid_argument("Usage: news-ingestion --fixture <jsonl> | --finnhub <symbol> <from YYYY-MM-DD> <to YYYY-MM-DD> | --finnhub-poll <etf-symbol[,etf-symbol...]> | --finnhub-once <etf-symbol>");
        }
        producer.flush(std::chrono::seconds{10});
        std::cout << "published_news_articles=" << published << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "{\"service\":\"news-ingestion\",\"error\":\"" << error.what() << "\"}\n";
        return EXIT_FAILURE;
    }
}
