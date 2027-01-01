#include "arrakis/database/postgres.hpp"
#include "arrakis/database/durability_config.hpp"
#include "arrakis/serialization/serialization.hpp"

#include <libpq-fe.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace arrakis::database {
namespace {

std::string env_value(const char* name, std::string fallback = {}) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::move(fallback) : std::string(value);
}

void require_result(PGresult* result, ExecStatusType expected = PGRES_COMMAND_OK) {
    if (result == nullptr || PQresultStatus(result) != expected) {
        const std::string message = result == nullptr ? "PostgreSQL returned no result" : PQresultErrorMessage(result);
        throw std::runtime_error("PostgreSQL operation failed: " + message);
    }
}

void wait_before_aggregation_checkpoint_commit_for_test(const std::size_t output_count) {
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
    const char* configured = std::getenv("ARRAKIS_TEST_PAUSE_FAILPOINT");
    if (configured == nullptr || std::string_view(configured) != "before_aggregation_checkpoint_commit") return;
    const char* minimum_text = std::getenv("ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS");
    if (minimum_text != nullptr && *minimum_text != '\0') {
        std::size_t consumed{};
        const auto minimum = std::stoull(minimum_text, &consumed);
        if (consumed != std::string_view(minimum_text).size())
            throw std::invalid_argument("ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS must be an unsigned integer");
        if (output_count < minimum) return;
    }
    const char* release_text = std::getenv("ARRAKIS_TEST_PAUSE_RELEASE_FILE");
    if (release_text == nullptr || *release_text == '\0')
        throw std::runtime_error("checkpoint pre-COMMIT test pause requires ARRAKIS_TEST_PAUSE_RELEASE_FILE");
    const auto release = std::filesystem::path(release_text);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!std::filesystem::exists(release) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!std::filesystem::exists(release))
        throw std::runtime_error("checkpoint pre-COMMIT test pause exceeded its bounded release deadline");
#else
    static_cast<void>(output_count);
#endif
}

std::string epoch_ms(std::int64_t value) { return std::to_string(value); }
std::int64_t time_ms(std::string_view value) { return std::stoll(std::string(value)); }
std::string double_text(double value) {
    std::array<char, 128> buffer{};
    const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
        std::chars_format::general, std::numeric_limits<double>::max_digits10);
    if (error != std::errc{}) throw std::runtime_error("could not format a finite PostgreSQL double");
    return std::string(buffer.data(), end);
}

std::string hex_encode(const std::vector<std::byte>& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        const auto value = std::to_integer<unsigned char>(byte);
        result.push_back(digits[value >> 4]);
        result.push_back(digits[value & 0x0f]);
    }
    return result;
}

std::vector<std::byte> hex_decode(std::string_view hex) {
    if (hex.size() % 2 != 0) throw std::runtime_error("PostgreSQL returned an invalid bar outbox payload");
    const auto digit = [](char value) -> unsigned char {
        if (value >= '0' && value <= '9') return static_cast<unsigned char>(value - '0');
        if (value >= 'a' && value <= 'f') return static_cast<unsigned char>(value - 'a' + 10);
        if (value >= 'A' && value <= 'F') return static_cast<unsigned char>(value - 'A' + 10);
        throw std::runtime_error("PostgreSQL returned a non-hexadecimal bar outbox payload");
    };
    std::vector<std::byte> result;
    result.reserve(hex.size() / 2);
    for (std::size_t index = 0; index < hex.size(); index += 2) {
        result.push_back(static_cast<std::byte>((digit(hex[index]) << 4) | digit(hex[index + 1])));
    }
    return result;
}

std::pair<std::string, std::string> news_entity_identity(std::string_view entity) {
    if (entity.starts_with("macro:")) return {"macro", std::string{entity.substr(6)}};
    if (entity.starts_with("sector:")) return {"sector", std::string{entity.substr(7)}};
    if (entity.starts_with("company:")) return {"company", std::string{entity.substr(8)}};
    static constexpr std::array<std::string_view, 18> etfs{
        "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY",
        "SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
    if (std::find(etfs.begin(), etfs.end(), entity) != etfs.end()) return {"etf", std::string{entity}};
    return {"company", std::string{entity}};
}

std::vector<std::string> split_entity_list(std::string_view serialized) {
    std::vector<std::string> entities;
    std::size_t start = 0;
    while (start < serialized.size()) {
        const auto end = serialized.find('\x1f', start);
        const auto length = end == std::string_view::npos ? serialized.size() - start : end - start;
        if (length > 0) entities.emplace_back(serialized.substr(start, length));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return entities;
}

std::vector<double> split_double_list(std::string_view serialized) {
    std::vector<double> values;
    std::size_t start = 0;
    while (start < serialized.size()) {
        const auto end = serialized.find('\x1f', start);
        const auto length = end == std::string_view::npos ? serialized.size() - start : end - start;
        if (length > 0U) {
            const auto value = std::stod(std::string(serialized.substr(start, length)));
            if (!std::isfinite(value)) throw std::runtime_error("PostgreSQL returned a non-finite news embedding value");
            values.push_back(value);
        }
        if (end == std::string_view::npos) break;
        start = end + 1U;
    }
    return values;
}

std::chrono::sys_time<std::chrono::milliseconds> parse_timestamp_ms(std::string_view value) {
    return std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{time_ms(value)}};
}

class Result final {
public:
    explicit Result(PGresult* result) : result_(result) {}
    ~Result() { if (result_ != nullptr) PQclear(result_); }
    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;
    [[nodiscard]] PGresult* get() const { return result_; }
private:
    PGresult* result_{};
};

constexpr auto kPostgresOperationTimeout = std::chrono::seconds(10);

void wait_for_socket(PGconn* connection, const short events,
                     const std::chrono::steady_clock::time_point deadline) {
    while (true) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) throw std::runtime_error("PostgreSQL operation timed out after 10 seconds");
        const int socket = PQsocket(connection);
        if (socket < 0) throw std::runtime_error("PostgreSQL connection has no active socket");
        pollfd descriptor{socket, events, 0};
        const auto bounded = std::min<std::int64_t>(remaining, std::numeric_limits<int>::max());
        const int status = ::poll(&descriptor, 1, static_cast<int>(bounded));
        if (status < 0 && errno == EINTR) continue;
        if (status < 0) throw std::runtime_error("poll failed while waiting for PostgreSQL: " + std::string(std::strerror(errno)));
        if (status == 0) throw std::runtime_error("PostgreSQL operation timed out after 10 seconds");
        if ((descriptor.revents & POLLNVAL) != 0 ||
            ((descriptor.revents & (POLLERR | POLLHUP)) != 0 && (descriptor.revents & events) == 0)) {
            throw std::runtime_error("PostgreSQL socket closed while waiting for a response");
        }
        return;
    }
}

template <typename SendQuery>
PGresult* execute_query_with_timeout(PGconn* connection, SendQuery&& send_query) {
    if (connection == nullptr || PQstatus(connection) != CONNECTION_OK) {
        const std::string details = connection == nullptr ? "connection is null" : PQerrorMessage(connection);
        throw std::runtime_error("PostgreSQL connection is unavailable: " + details);
    }
    if (PQisBusy(connection) != 0) {
        throw std::runtime_error("PostgreSQL connection still has an outstanding query");
    }
    if (send_query() != 1) {
        throw std::runtime_error("PostgreSQL could not send query: " + std::string(PQerrorMessage(connection)));
    }

    const auto deadline = std::chrono::steady_clock::now() + kPostgresOperationTimeout;
    try {
        int flush_status = 0;
        while ((flush_status = PQflush(connection)) == 1) {
            wait_for_socket(connection, POLLOUT, deadline);
        }
        if (flush_status < 0) throw std::runtime_error("PostgreSQL could not flush query: " + std::string(PQerrorMessage(connection)));

        while (PQisBusy(connection) != 0) {
            wait_for_socket(connection, POLLIN, deadline);
            if (PQconsumeInput(connection) != 1) {
                throw std::runtime_error("PostgreSQL connection failed while receiving a response: " + std::string(PQerrorMessage(connection)));
            }
        }

        PGresult* final_result = nullptr;
        while (PGresult* result = PQgetResult(connection)) {
            if (final_result != nullptr) PQclear(final_result);
            final_result = result;
        }
        if (final_result == nullptr) throw std::runtime_error("PostgreSQL returned no result");
        return final_result;
    } catch (...) {
        // A timed-out query leaves protocol state uncertain. Resetting closes
        // the old socket (rolling back any open transaction) and is bounded by
        // the connection's connect_timeout setting.
        if (PQisBusy(connection) != 0 || PQstatus(connection) != CONNECTION_OK) {
            PQreset(connection);
            if (PQstatus(connection) == CONNECTION_OK) static_cast<void>(PQsetnonblocking(connection, 1));
        }
        throw;
    }
}

PGresult* execute_query(PGconn* connection, const char* query) {
    return execute_query_with_timeout(connection, [&] { return PQsendQuery(connection, query); });
}

PGresult* execute_query_params(PGconn* connection, const char* query, const int parameter_count,
                               const Oid* parameter_types, const char* const* parameter_values,
                               const int* parameter_lengths, const int* parameter_formats,
                               const int result_format) {
    return execute_query_with_timeout(connection, [&] {
        return PQsendQueryParams(connection, query, parameter_count, parameter_types,
                                 parameter_values, parameter_lengths, parameter_formats, result_format);
    });
}

#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
void apply_test_database_failpoint(
    PGconn* connection, const bar_aggregator::MarketBar& bar) {
    const char* configured = std::getenv("ARRAKIS_TEST_DB_FAILPOINT");
    const char* configured_start = std::getenv("ARRAKIS_TEST_DB_FAILPOINT_BAR_START_MS");
    if (configured == nullptr) return;
    const std::string_view failpoint{configured};
    if (failpoint != "after_first_bar_insert" &&
        failpoint != "process_exit_after_first_bar_insert" &&
        failpoint != "database_disconnect_after_first_bar_insert") return;
    if (configured_start != nullptr && *configured_start != '\0' &&
        bar.bar_start.time_since_epoch().count() != std::stoll(configured_start)) return;

    static std::atomic<bool> fired{false};
    bool expected = false;
    if (!fired.compare_exchange_strong(expected, true, std::memory_order_relaxed)) return;

    if (failpoint == "process_exit_after_first_bar_insert") {
        std::fprintf(stderr, "ARRAKIS_TEST_DB_FAILPOINT process_exit_after_first_bar_insert\n");
        std::fflush(stderr);
        std::_Exit(87);
    }

    if (failpoint == "database_disconnect_after_first_bar_insert") {
        const char* release_file = std::getenv("ARRAKIS_TEST_DB_FAILPOINT_RELEASE_FILE");
        if (release_file == nullptr || *release_file == '\0') {
            throw std::runtime_error("database disconnect failpoint requires ARRAKIS_TEST_DB_FAILPOINT_RELEASE_FILE");
        }
        std::fprintf(stderr, "ARRAKIS_TEST_DB_FAILPOINT database_disconnect_after_first_bar_insert\n");
        std::fflush(stderr);
        const std::filesystem::path gate(release_file);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline && !std::filesystem::exists(gate)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!std::filesystem::exists(gate)) {
            throw std::runtime_error("database disconnect failpoint release timed out");
        }
        Result probe(execute_query(connection, "SELECT 1"));
        require_result(probe.get(), PGRES_TUPLES_OK);
        return;
    }

    std::fprintf(stderr, "ARRAKIS_TEST_DB_FAILPOINT after_first_bar_insert\n");
    std::fflush(stderr);
    // Keep the first insert uncommitted long enough for the integration test
    // to prove another connection cannot observe partial batch state.
    std::this_thread::sleep_for(std::chrono::seconds(5));
    Result injected_error(execute_query(connection, "SELECT 1 / 0"));
    require_result(injected_error.get(), PGRES_TUPLES_OK);
}
#endif

struct Connection final {
    explicit Connection(const DatabaseConfig& config) {
        const char* keywords[] = {
            "dbname",
            "connect_timeout",
            "application_name",
            "keepalives",
            "keepalives_idle",
            "keepalives_interval",
            "keepalives_count",
            "options",
            nullptr,
        };
        const char* values[] = {
            config.connection_string.c_str(),
            "5",
            "arrakis-market-api",
            "1",
            "5",
            "1",
            "3",
            "-c statement_timeout=10000 -c lock_timeout=5000 -c idle_in_transaction_session_timeout=15000",
            nullptr,
        };
        handle = PQconnectdbParams(keywords, values, 1);
        if (handle == nullptr || PQstatus(handle) != CONNECTION_OK) {
            const std::string message = handle == nullptr ? "connection allocation failed" : PQerrorMessage(handle);
            if (handle != nullptr) PQfinish(handle);
            throw std::runtime_error("PostgreSQL connection failed: " + message);
        }
        if (config.synchronous_commit != "on" && config.synchronous_commit != "off" &&
            config.synchronous_commit != "local") {
            PQfinish(handle);
            handle = nullptr;
            throw std::invalid_argument("invalid PostgreSQL synchronous_commit setting");
        }
        const auto apply_setting = [&](const std::string& sql) {
            Result result(PQexec(handle, sql.c_str()));
            if (result.get() == nullptr || PQresultStatus(result.get()) != PGRES_COMMAND_OK) {
                const std::string message = PQerrorMessage(handle);
                PQfinish(handle);
                handle = nullptr;
                throw std::runtime_error("could not apply PostgreSQL session durability setting: " + message);
            }
        };
        apply_setting("SET synchronous_commit TO '" + config.synchronous_commit + "'");
        if (config.commit_delay_us)
            apply_setting("SET commit_delay TO " + std::to_string(*config.commit_delay_us));
        if (config.commit_siblings)
            apply_setting("SET commit_siblings TO " + std::to_string(*config.commit_siblings));
        if (PQsetnonblocking(handle, 1) != 0) {
            const std::string message = PQerrorMessage(handle);
            PQfinish(handle);
            handle = nullptr;
            throw std::runtime_error("could not enable bounded PostgreSQL I/O: " + message);
        }
    }
    ~Connection() { if (handle != nullptr) PQfinish(handle); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    PGconn* handle{};
};

}  // namespace

struct PostgresPool::Impl {
    explicit Impl(DatabaseConfig value) : config(std::move(value)) {
        if (config.connection_string.empty()) throw std::invalid_argument("DATABASE_URL is required");
        if (config.pool_size == 0) throw std::invalid_argument("database pool size must be positive");
        for (std::size_t i = 0; i < config.pool_size; ++i) connections.push_back(std::make_unique<Connection>(config));
    }

    struct Lease {
        Impl& owner;
        std::size_t index;
        PGconn* connection;
        ~Lease() { std::lock_guard lock(owner.mutex); owner.available.push_back(index); owner.condition.notify_one(); }
    };

    [[nodiscard]] Lease acquire() const {
        std::unique_lock lock(mutex);
        condition.wait(lock, [&] { return !available.empty(); });
        const auto index = available.back();
        available.pop_back();
        return Lease{const_cast<Impl&>(*this), index, connections[index]->handle};
    }

    DatabaseConfig config;
    mutable std::mutex mutex;
    mutable std::condition_variable condition;
    std::vector<std::unique_ptr<Connection>> connections;
    mutable std::vector<std::size_t> available;
};

PostgresPool::PostgresPool(DatabaseConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {
    for (std::size_t i = 0; i < impl_->connections.size(); ++i) impl_->available.push_back(i);
}
PostgresPool::~PostgresPool() = default;

bool PostgresPool::healthy() const {
    try {
        const auto lease = impl_->acquire();
        Result result(execute_query(lease.connection, "SELECT 1"));
        return result.get() != nullptr && PQresultStatus(result.get()) == PGRES_TUPLES_OK;
    } catch (...) { return false; }
}

bool PostgresPool::schema_ready() const {
    try {
        const auto lease = impl_->acquire();
        Result result(execute_query(lease.connection,
            "SELECT COUNT(*) FROM pg_class WHERE relname IN ('etf_metadata','etf_bars_1m','etf_bars_5m','etf_bars_daily','news_articles','news_article_entities','news_nlp_features','etf_daily_news_features','model_registry','feature_engine_processed_bars','market_processed_trade_events','market_bar_outbox')"));
        return result.get() != nullptr && PQresultStatus(result.get()) == PGRES_TUPLES_OK &&
            std::string(PQgetvalue(result.get(), 0, 0)) == "12";
    } catch (...) { return false; }
}

PostgresDurabilitySettings PostgresPool::durability_settings() const {
    const auto lease = impl_->acquire();
    Result result(execute_query(lease.connection,
        "SELECT current_setting('server_version'),current_setting('fsync'),"
        "current_setting('synchronous_commit'),current_setting('full_page_writes'),"
        "current_setting('wal_level'),current_setting('statement_timeout'),"
        "current_setting('lock_timeout'),current_setting('idle_in_transaction_session_timeout'),"
        "current_setting('commit_delay'),current_setting('commit_siblings')"));
    require_result(result.get(), PGRES_TUPLES_OK);
    if (PQntuples(result.get()) != 1 || PQnfields(result.get()) != 10)
        throw std::runtime_error("PostgreSQL returned incomplete durability settings");
    return {PQgetvalue(result.get(), 0, 0), PQgetvalue(result.get(), 0, 1),
            PQgetvalue(result.get(), 0, 2), PQgetvalue(result.get(), 0, 3),
            PQgetvalue(result.get(), 0, 4), PQgetvalue(result.get(), 0, 5),
            PQgetvalue(result.get(), 0, 6), PQgetvalue(result.get(), 0, 7),
            PQgetvalue(result.get(), 0, 8), PQgetvalue(result.get(), 0, 9)};
}

void PostgresPool::persist_bars(const std::vector<bar_aggregator::MarketBar>& one_minute,
                                const std::vector<bar_aggregator::MarketBar>& five_minute,
                                const std::vector<BarOutput>& outputs) {
    if (one_minute.empty() && five_minute.empty() && outputs.empty()) return;
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN")); require_result(begin.get());
    try {
        const auto insert = [&](const bar_aggregator::MarketBar& bar) {
            const std::string table = bar.interval == "5m" ? "5m" : "1m";
            const std::string start = epoch_ms(bar.bar_start.time_since_epoch().count());
            const std::string end = epoch_ms(bar.bar_end.time_since_epoch().count());
            const std::string first = epoch_ms(bar.first_trade_time.time_since_epoch().count());
            const std::string last = epoch_ms(bar.last_trade_time.time_since_epoch().count());
            const std::string open = double_text(bar.open), high = double_text(bar.high), low = double_text(bar.low),
                close = double_text(bar.close), volume = double_text(bar.volume), trades = std::to_string(bar.trade_count),
                received_min = std::to_string(bar.source_min_received_timestamp_unix_ms),
                received_max = std::to_string(bar.source_max_received_timestamp_unix_ms);
            const char* values[] = {bar.event_id.c_str(), bar.symbol.c_str(), start.c_str(), end.c_str(), open.c_str(), high.c_str(),
                low.c_str(), close.c_str(), volume.c_str(), trades.c_str(), first.c_str(), last.c_str(), "finnhub",
                received_min.c_str(), received_max.c_str()};
            const std::string statement = "INSERT INTO etf_bars_" + table +
                " (bar_id,symbol,bar_start,bar_end,open,high,low,close,volume,trade_count,first_trade_timestamp,last_trade_timestamp,source,source_min_received_timestamp_unix_ms,source_max_received_timestamp_unix_ms) "
                "VALUES ($1,$2,to_timestamp($3::double precision/1000.0),to_timestamp($4::double precision/1000.0),$5,$6,$7,$8,$9,$10,to_timestamp($11::double precision/1000.0),to_timestamp($12::double precision/1000.0),$13,$14::bigint,$15::bigint) "
                "ON CONFLICT(bar_id) DO UPDATE SET bar_id=etf_bars_" + table + ".bar_id WHERE etf_bars_" + table + ".symbol=EXCLUDED.symbol "
                "AND etf_bars_" + table + ".bar_start=EXCLUDED.bar_start AND etf_bars_" + table + ".bar_end=EXCLUDED.bar_end "
                "AND etf_bars_" + table + ".open=EXCLUDED.open AND etf_bars_" + table + ".high=EXCLUDED.high AND etf_bars_" + table + ".low=EXCLUDED.low "
                "AND etf_bars_" + table + ".close=EXCLUDED.close AND etf_bars_" + table + ".volume=EXCLUDED.volume AND etf_bars_" + table + ".trade_count=EXCLUDED.trade_count "
                "AND etf_bars_" + table + ".source_min_received_timestamp_unix_ms=EXCLUDED.source_min_received_timestamp_unix_ms AND etf_bars_" + table + ".source_max_received_timestamp_unix_ms=EXCLUDED.source_max_received_timestamp_unix_ms RETURNING bar_id";
            Result result(execute_query_params(lease.connection, statement.c_str(), 15, nullptr, values, nullptr, nullptr, 0));
            require_result(result.get(), PGRES_TUPLES_OK);
            if (PQntuples(result.get()) != 1) throw std::runtime_error("bar ID conflicts with different durable aggregate values");
#ifdef ARRAKIS_ENABLE_TEST_FAILPOINTS
            apply_test_database_failpoint(lease.connection, bar);
#endif
        };
        for (const auto& bar : one_minute) insert(bar);
        for (const auto& bar : five_minute) insert(bar);
        for (const auto& bar : one_minute) {
            for (const auto& trade : bar.trade_event_ids) {
                const std::string timestamp = epoch_ms(static_cast<std::int64_t>(trade.event_time_ms));
                const char* values[] = {bar.symbol.c_str(), trade.event_id.c_str(), timestamp.c_str(),
                                        trade.semantic_payload_sha256.c_str()};
                Result result(execute_query_params(lease.connection,
                    "INSERT INTO market_processed_trade_events AS stored(symbol,event_id,event_time,payload_sha256) "
                    "VALUES($1,$2,to_timestamp($3::double precision/1000.0),$4) "
                    "ON CONFLICT(symbol,event_id) DO UPDATE SET payload_sha256=COALESCE(stored.payload_sha256,EXCLUDED.payload_sha256) "
                    "WHERE stored.payload_sha256 IS NULL OR stored.payload_sha256=EXCLUDED.payload_sha256 "
                    "RETURNING event_id",
                    4, nullptr, values, nullptr, nullptr, 0));
                require_result(result.get(), PGRES_TUPLES_OK);
                if (PQntuples(result.get()) != 1)
                    throw std::runtime_error("processed trade occurrence ID conflicts with a different semantic payload");
                const std::string received = std::to_string(trade.received_time_ms);
                const char* membership_values[] = {bar.event_id.c_str(), bar.symbol.c_str(), trade.event_id.c_str(),
                    timestamp.c_str(), trade.semantic_payload_sha256.c_str(), received.c_str()};
                Result membership(execute_query_params(lease.connection,
                    "INSERT INTO market_aggregation_bar_constituents(bar_id,symbol,occurrence_id,event_time_ms,payload_sha256,received_time_ms) "
                    "VALUES($1,$2,$3,$4::bigint,$5,$6::bigint) ON CONFLICT(bar_id,occurrence_id) DO UPDATE SET bar_id=market_aggregation_bar_constituents.bar_id "
                    "WHERE market_aggregation_bar_constituents.symbol=EXCLUDED.symbol AND market_aggregation_bar_constituents.event_time_ms=EXCLUDED.event_time_ms "
                    "AND market_aggregation_bar_constituents.payload_sha256=EXCLUDED.payload_sha256 AND market_aggregation_bar_constituents.received_time_ms=EXCLUDED.received_time_ms RETURNING occurrence_id",
                    6, nullptr, membership_values, nullptr, nullptr, 0));
                require_result(membership.get(), PGRES_TUPLES_OK);
                if (PQntuples(membership.get()) != 1) throw std::runtime_error("bar constituent identity conflicts with persisted membership");
            }
        }
        for (const auto& output : outputs) {
            const std::string payload = hex_encode(output.payload);
            const char* values[] = {output.event_id.c_str(), output.topic.c_str(), output.key.c_str(), payload.c_str()};
            Result result(execute_query_params(lease.connection,
                "INSERT INTO market_bar_outbox(event_id,topic,message_key,payload) VALUES($1,$2,$3,decode($4,'hex')) ON CONFLICT(event_id) DO NOTHING",
                4, nullptr, values, nullptr, nullptr, 0));
            require_result(result.get());
        }
        Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK"));
        static_cast<void>(rollback);
        throw;
    }
}

bool PostgresPool::persist_late_trade_intent(
    const bar_aggregator::DeduplicationEntry& occurrence, const BarOutput& output) {
    if (occurrence.symbol.empty() || occurrence.event_id.empty() || output.event_id.empty() ||
        output.topic.empty() || output.key.empty() || output.payload.empty()) {
        throw std::invalid_argument("late trade intent is missing identity or output data");
    }
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN")); require_result(begin.get());
    try {
        const std::string timestamp = epoch_ms(static_cast<std::int64_t>(occurrence.event_time_ms));
        const auto payload = hex_encode(output.payload);
        const char* identity_values[] = {occurrence.symbol.c_str(), occurrence.event_id.c_str(), timestamp.c_str(),
                                         occurrence.semantic_payload_sha256.c_str()};
        Result identity(execute_query_params(lease.connection,
            "INSERT INTO market_processed_trade_events AS stored(symbol,event_id,event_time,payload_sha256) "
            "VALUES($1,$2,to_timestamp($3::double precision/1000.0),$4) "
            "ON CONFLICT(symbol,event_id) DO UPDATE SET payload_sha256=COALESCE(stored.payload_sha256,EXCLUDED.payload_sha256) "
            "WHERE stored.payload_sha256 IS NULL OR stored.payload_sha256=EXCLUDED.payload_sha256 RETURNING event_id",
            4, nullptr, identity_values, nullptr, nullptr, 0));
        require_result(identity.get(), PGRES_TUPLES_OK);
        if (PQntuples(identity.get()) != 1) {
            throw std::runtime_error("late trade occurrence ID conflicts with a different semantic payload");
        }
        const char* output_values[] = {output.event_id.c_str(), output.topic.c_str(), output.key.c_str(), payload.c_str()};
        Result saved(execute_query_params(lease.connection,
            "INSERT INTO market_bar_outbox AS stored(event_id,topic,message_key,payload) "
            "VALUES($1,$2,$3,decode($4,'hex')) "
            "ON CONFLICT(event_id) DO UPDATE SET event_id=stored.event_id "
            "WHERE stored.topic=EXCLUDED.topic AND stored.message_key=EXCLUDED.message_key "
            "RETURNING published_at IS NULL,encode(payload,'hex')",
            4, nullptr, output_values, nullptr, nullptr, 0));
        require_result(saved.get(), PGRES_TUPLES_OK);
        // A replayed record gets a new production time and watermark, so its bytes
        // differ from the stored intent. Only a different source record is a conflict.
        if (PQntuples(saved.get()) != 1 ||
            !streaming::same_late_trade(hex_decode(PQgetvalue(saved.get(), 0, 1)), output.payload)) {
            throw std::runtime_error("late output identity conflicts with a different durable payload");
        }
        const bool is_pending = std::string_view(PQgetvalue(saved.get(), 0, 0)) == "t";
        Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
        return is_pending;
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK"));
        static_cast<void>(rollback);
        throw;
    }
}

void PostgresPool::prune_stream_recovery_state(std::size_t trade_id_window_minutes) const {
    if (trade_id_window_minutes == 0 || trade_id_window_minutes > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument("trade event recovery window must be positive and bounded");
    }
    const auto lease = impl_->acquire();
    const std::string window = std::to_string(trade_id_window_minutes);
    const char* values[] = {window.c_str()};
    Result result(execute_query_params(lease.connection,
        "WITH latest AS (SELECT symbol,MAX(event_time) AS latest FROM market_processed_trade_events GROUP BY symbol) "
        "DELETE FROM market_processed_trade_events e USING latest "
        "WHERE e.symbol=latest.symbol AND e.event_time < latest.latest - ($1::double precision * INTERVAL '1 minute')",
        1, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get());
    Result outbox_cleanup(execute_query(lease.connection,
        "DELETE FROM market_bar_outbox WHERE published_at < NOW() - INTERVAL '7 days'"));
    require_result(outbox_cleanup.get());
}

std::vector<bar_aggregator::DeduplicationEntry> PostgresPool::recent_trade_event_ids(
    std::size_t window_minutes, std::size_t maximum_entries) const {
    if (window_minutes == 0 || maximum_entries == 0 || maximum_entries >= static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument("trade event recovery window and capacity must be positive and bounded");
    }
    const auto lease = impl_->acquire();
    const std::string window = std::to_string(window_minutes);
    const std::string limit = std::to_string(maximum_entries + 1);
    const char* values[] = {window.c_str(), limit.c_str()};
    Result result(execute_query_params(lease.connection,
        "SELECT e.symbol,e.event_id,(EXTRACT(EPOCH FROM e.event_time)*1000)::bigint,COALESCE(e.payload_sha256,'') "
        "FROM market_processed_trade_events e JOIN "
        "(SELECT symbol,MAX(event_time) AS latest FROM market_processed_trade_events GROUP BY symbol) latest "
        "USING(symbol) WHERE e.event_time >= latest.latest - ($1::double precision * INTERVAL '1 minute') "
        "ORDER BY e.symbol,e.event_time DESC LIMIT $2::bigint",
        2, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    if (static_cast<std::size_t>(PQntuples(result.get())) > maximum_entries) {
        throw bar_aggregator::DeduplicationCapacityExceeded{};
    }
    std::vector<bar_aggregator::DeduplicationEntry> entries;
    entries.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        entries.push_back({PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1),
                           static_cast<std::uint64_t>(std::stoull(PQgetvalue(result.get(), row, 2))),
                           PQgetvalue(result.get(), row, 3)});
    }
    return entries;
}

std::unordered_map<std::string, std::uint64_t> PostgresPool::finalized_bar_frontiers() const {
    const auto lease = impl_->acquire();
    Result result(execute_query(lease.connection,
        "SELECT symbol,(EXTRACT(EPOCH FROM MAX(bar_end))*1000)::bigint "
        "FROM etf_bars_1m GROUP BY symbol"));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::unordered_map<std::string, std::uint64_t> frontiers;
    frontiers.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        const auto parsed = std::stoull(PQgetvalue(result.get(), row, 1));
        frontiers.emplace(PQgetvalue(result.get(), row, 0), parsed);
    }
    return frontiers;
}

std::vector<bar_aggregator::MarketBar> PostgresPool::incomplete_five_minute_seed_bars() const {
    AggregationCheckpointKey legacy;
    legacy.stream_id = "legacy-unscoped";
    legacy.consumer_group = "legacy-unscoped";
    legacy.input_topic = "legacy-unscoped";
    return incomplete_five_minute_seed_bars(legacy);
}

std::vector<bar_aggregator::MarketBar> PostgresPool::incomplete_five_minute_seed_bars(
    const AggregationCheckpointKey& key) const {
    if (key.stream_id.empty() || key.consumer_group.empty() || key.input_topic.empty() || key.partition < 0)
        throw std::invalid_argument("five-minute recovery requires a complete checkpoint scope");
    const auto lease = impl_->acquire();
    const std::string partition = std::to_string(key.partition);
    const char* scope_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(), partition.c_str()};
    Result result(execute_query_params(lease.connection,
        "WITH scoped_five AS (SELECT DISTINCT b.* FROM etf_bars_5m b JOIN market_aggregation_bar_constituents c ON c.bar_id=b.bar_id "
        "WHERE c.stream_id=$1 AND c.consumer_group=$2 AND c.input_topic=$3 AND c.source_partition=$4::integer), "
        "scoped_one AS (SELECT DISTINCT b.* FROM etf_bars_1m b JOIN market_aggregation_bar_constituents c ON c.bar_id=b.bar_id "
        "WHERE c.stream_id=$1 AND c.consumer_group=$2 AND c.input_topic=$3 AND c.source_partition=$4::integer), "
        "latest_five AS (SELECT symbol,MAX(bar_end) AS bar_end FROM scoped_five GROUP BY symbol), "
        "latest_one AS (SELECT symbol,MAX(bar_start) AS bar_start FROM scoped_one GROUP BY symbol), "
        "bounds AS (SELECT o.symbol,GREATEST(COALESCE(f.bar_end,to_timestamp(0)), "
        "to_timestamp(floor(EXTRACT(EPOCH FROM o.bar_start)/300)*300)) AS window_start "
        "FROM latest_one o LEFT JOIN latest_five f USING(symbol)) "
        "SELECT b.bar_id,b.symbol,(EXTRACT(EPOCH FROM b.bar_start)*1000)::bigint, "
        "b.open,b.high,b.low,b.close,b.volume,b.trade_count, "
        "(EXTRACT(EPOCH FROM b.first_trade_timestamp)*1000)::bigint, "
        "(EXTRACT(EPOCH FROM b.last_trade_timestamp)*1000)::bigint, "
        "b.source_min_received_timestamp_unix_ms,b.source_max_received_timestamp_unix_ms "
        "FROM scoped_one b JOIN bounds x ON x.symbol=b.symbol "
        "WHERE b.bar_start>=x.window_start AND b.bar_start<x.window_start+INTERVAL '5 minutes' "
        "ORDER BY b.symbol,b.bar_start", 4, nullptr, scope_values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::vector<bar_aggregator::MarketBar> bars;
    bars.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        const auto ms = [&](int column) { return std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{std::stoll(PQgetvalue(result.get(), row, column))}}; };
        bar_aggregator::MarketBar bar{PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1), "1m", ms(2), ms(2) + std::chrono::minutes(1),
            std::stod(PQgetvalue(result.get(), row, 3)), std::stod(PQgetvalue(result.get(), row, 4)),
            std::stod(PQgetvalue(result.get(), row, 5)), std::stod(PQgetvalue(result.get(), row, 6)),
            std::stod(PQgetvalue(result.get(), row, 7)), std::stoull(PQgetvalue(result.get(), row, 8)),
            ms(9), ms(10), true, {}, static_cast<std::uint64_t>(std::stoull(PQgetvalue(result.get(), row, 11))),
            static_cast<std::uint64_t>(std::stoull(PQgetvalue(result.get(), row, 12)))};
        const char* identity_values[] = {bar.event_id.c_str(), key.stream_id.c_str(), key.consumer_group.c_str(),
            key.input_topic.c_str(), partition.c_str()};
        Result identities(execute_query_params(lease.connection,
            "SELECT occurrence_id,event_time_ms,payload_sha256,received_time_ms,source_offset "
            "FROM market_aggregation_bar_constituents WHERE bar_id=$1 AND stream_id=$2 AND consumer_group=$3 "
            "AND input_topic=$4 AND source_partition=$5::integer ORDER BY source_offset,event_time_ms,occurrence_id",
            5, nullptr, identity_values, nullptr, nullptr, 0));
        require_result(identities.get(), PGRES_TUPLES_OK);
        for (int identity = 0; identity < PQntuples(identities.get()); ++identity) {
            bar.trade_event_ids.push_back({PQgetvalue(identities.get(), identity, 0),
                static_cast<std::uint64_t>(std::stoull(PQgetvalue(identities.get(), identity, 1))),
                PQgetvalue(identities.get(), identity, 2),
                static_cast<std::uint64_t>(std::stoull(PQgetvalue(identities.get(), identity, 3))),
                std::stoll(PQgetvalue(identities.get(), identity, 4))});
        }
        if (bar.trade_event_ids.size() != bar.trade_count) {
            throw std::runtime_error("persisted one-minute bar lacks a complete canonical trade ID set for five-minute recovery");
        }
        bars.push_back(std::move(bar));
    }
    return bars;
}

std::int64_t PostgresPool::claim_aggregation_partition(AggregationCheckpointKey& key) {
    if (key.stream_id.empty() || key.consumer_group.empty() || key.input_topic.empty() || key.partition < 0 ||
        key.initial_next_offset < 0 ||
        key.owner_token.empty() || key.checkpoint_version <= 0 || key.config_fingerprint.size() != 64U) {
        throw std::invalid_argument("aggregation checkpoint claim is missing scoped identity or fingerprint");
    }
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN")); require_result(begin.get());
    try {
        const std::string partition = std::to_string(key.partition);
        const std::string initial_next = std::to_string(key.initial_next_offset);
        const std::string version = std::to_string(key.checkpoint_version);
        const char* values[] = {key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(),
                                partition.c_str(), key.owner_token.c_str(), version.c_str(),
                                key.config_fingerprint.c_str(), initial_next.c_str()};
        Result result(execute_query_params(lease.connection,
            "INSERT INTO market_aggregation_checkpoints AS stored(stream_id,consumer_group,input_topic,partition_id,owner_token,owner_epoch,checkpoint_version,config_fingerprint,processed_next_offset) "
            "VALUES($1,$2,$3,$4::integer,$5,1,$6::integer,$7,$8::bigint) "
            "ON CONFLICT(stream_id,consumer_group,input_topic,partition_id) DO UPDATE "
            "SET owner_token=EXCLUDED.owner_token,owner_epoch=stored.owner_epoch+1,updated_at=NOW() "
            "WHERE stored.checkpoint_version=EXCLUDED.checkpoint_version AND stored.config_fingerprint=EXCLUDED.config_fingerprint "
            "RETURNING owner_epoch",
            8, nullptr, values, nullptr, nullptr, 0));
        require_result(result.get(), PGRES_TUPLES_OK);
        if (PQntuples(result.get()) != 1) {
            throw std::runtime_error("checkpoint schema/configuration mismatch; refusing state reinterpretation");
        }
        key.owner_epoch = std::stoll(PQgetvalue(result.get(), 0, 0));
        const std::string epoch = std::to_string(key.owner_epoch);
        const char* link_values[] = {key.owner_token.c_str(), epoch.c_str(), key.stream_id.c_str(),
            key.consumer_group.c_str(), key.input_topic.c_str(), partition.c_str()};
        Result fenced_links(execute_query_params(lease.connection,
            "UPDATE market_aggregation_output_links SET owner_token=$1,owner_epoch=$2::bigint "
            "WHERE stream_id=$3 AND consumer_group=$4 AND input_topic=$5 AND source_partition=$6::integer "
            "AND EXISTS(SELECT 1 FROM market_bar_outbox o WHERE o.event_id=output_event_id AND o.published_at IS NULL)",
            6, nullptr, link_values, nullptr, nullptr, 0));
        require_result(fenced_links.get());
        Result fenced_symbols(execute_query_params(lease.connection,
            "UPDATE market_aggregation_symbol_partition_owners SET owner_token=$1,owner_epoch=$2::bigint "
            "WHERE stream_id=$3 AND consumer_group=$4 AND input_topic=$5 AND partition_id=$6::integer",
            6, nullptr, link_values, nullptr, nullptr, 0));
        require_result(fenced_symbols.get());
        Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
        return key.owner_epoch;
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK")); static_cast<void>(rollback); throw;
    }
}

AggregationCheckpoint PostgresPool::load_aggregation_checkpoint(
    const AggregationCheckpointKey& key, const std::size_t maximum_unfinalized_records,
    const std::size_t maximum_unfinalized_payload_bytes) const {
    if (key.owner_epoch <= 0 || maximum_unfinalized_records == 0 || maximum_unfinalized_payload_bytes == 0)
        throw std::invalid_argument("aggregation checkpoint load requires ownership and positive resource bounds");
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN ISOLATION LEVEL REPEATABLE READ")); require_result(begin.get());
    try {
    const std::string partition = std::to_string(key.partition);
    const std::string epoch = std::to_string(key.owner_epoch);
    const std::string version = std::to_string(key.checkpoint_version);
    const char* values[] = {key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(),
                            partition.c_str(), key.owner_token.c_str(), epoch.c_str(), version.c_str(),
                            key.config_fingerprint.c_str()};
    Result checkpoint(execute_query_params(lease.connection,
        "SELECT processed_next_offset,watermark_candidate_state::text FROM market_aggregation_checkpoints WHERE stream_id=$1 AND consumer_group=$2 "
        "AND input_topic=$3 AND partition_id=$4::integer AND owner_token=$5 AND owner_epoch=$6::bigint "
        "AND checkpoint_version=$7::integer AND config_fingerprint=$8 FOR SHARE",
        8, nullptr, values, nullptr, nullptr, 0));
    require_result(checkpoint.get(), PGRES_TUPLES_OK);
    if (PQntuples(checkpoint.get()) != 1) throw std::runtime_error("aggregation checkpoint ownership was fenced");
    AggregationCheckpoint result;
    result.key = key;
    result.processed_next_offset = std::stoll(PQgetvalue(checkpoint.get(), 0, 0));
    result.watermark_candidate_state = PQgetvalue(checkpoint.get(), 0, 1);
    if (result.watermark_candidate_state.size() > 64U * 1024U)
        throw std::runtime_error("persisted watermark candidate state exceeds its bounded size");
    Result symbols(execute_query_params(lease.connection,
        "SELECT symbol,maximum_event_time_ms,watermark_ms FROM market_aggregation_symbol_state "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND partition_id=$4::integer ORDER BY symbol LIMIT 513",
        4, nullptr, values, nullptr, nullptr, 0));
    require_result(symbols.get(), PGRES_TUPLES_OK);
    if (PQntuples(symbols.get()) > 512)
        throw std::runtime_error("aggregation checkpoint exceeds the bounded symbol-state row limit");
    for (int row = 0; row < PQntuples(symbols.get()); ++row) {
        result.symbols.push_back({PQgetvalue(symbols.get(), row, 0),
            static_cast<std::uint64_t>(std::stoull(PQgetvalue(symbols.get(), row, 1))),
            static_cast<std::uint64_t>(std::stoull(PQgetvalue(symbols.get(), row, 2)))});
    }
    const std::string maximum_records = std::to_string(maximum_unfinalized_records);
    const std::string maximum_bytes = std::to_string(maximum_unfinalized_payload_bytes);
    const char* bound_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(),
        partition.c_str(), maximum_records.c_str(), maximum_bytes.c_str()};
    Result resource_check(execute_query_params(lease.connection,
        "SELECT COUNT(*),COALESCE(SUM(octet_length(normalized_trade)),0) FROM market_aggregation_trade_state "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND partition_id=$4::integer",
        4, nullptr, bound_values, nullptr, nullptr, 0));
    require_result(resource_check.get(), PGRES_TUPLES_OK);
    if (std::stoull(PQgetvalue(resource_check.get(), 0, 0)) > maximum_unfinalized_records ||
        std::stoull(PQgetvalue(resource_check.get(), 0, 1)) > maximum_unfinalized_payload_bytes) {
        throw std::runtime_error("unfinalized checkpoint exceeds configured recovery row or byte bound");
    }
    Result trades(execute_query_params(lease.connection,
        "SELECT source_offset,encode(normalized_trade,'hex') FROM market_aggregation_trade_state "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND partition_id=$4::integer "
        "ORDER BY source_offset,occurrence_id LIMIT $5::bigint",
        5, nullptr, bound_values, nullptr, nullptr, 0));
    require_result(trades.get(), PGRES_TUPLES_OK);
    result.unfinalized_trade_payloads.reserve(static_cast<std::size_t>(PQntuples(trades.get())));
    result.unfinalized_source_offsets.reserve(static_cast<std::size_t>(PQntuples(trades.get())));
    result.unfinalized_trade_payloads.reserve(static_cast<std::size_t>(PQntuples(trades.get())));
    for (int row = 0; row < PQntuples(trades.get()); ++row) {
        result.unfinalized_source_offsets.push_back(std::stoll(PQgetvalue(trades.get(), row, 0)));
        result.unfinalized_trade_payloads.push_back(hex_decode(PQgetvalue(trades.get(), row, 1)));
    }
    Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
    return result;
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK")); static_cast<void>(rollback); throw;
    }
}

bool PostgresPool::aggregation_occurrence_exists(
    const AggregationCheckpointKey& key, const std::string_view occurrence_id,
    const std::string_view symbol, const std::string_view semantic_payload_sha256) const {
    if (key.owner_epoch <= 0 || key.owner_token.empty() || occurrence_id.empty() ||
        semantic_payload_sha256.size() != 64U || symbol.empty())
        throw std::invalid_argument("exact aggregation identity check requires scoped ownership and valid identity");
    const auto lease = impl_->acquire();
    const std::string partition = std::to_string(key.partition);
    const std::string epoch = std::to_string(key.owner_epoch);
    const std::string version = std::to_string(key.checkpoint_version);
    const std::string occurrence(occurrence_id);
    const char *values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
        key.input_topic.c_str(), partition.c_str(), key.owner_token.c_str(), epoch.c_str(),
        version.c_str(), key.config_fingerprint.c_str(), occurrence.c_str()};
    Result identity(execute_query_params(lease.connection,
        "SELECT ledger.symbol,ledger.payload_sha256 "
        "FROM market_aggregation_checkpoints AS checkpoint "
        "LEFT JOIN market_aggregation_identity_ledger AS ledger "
        "ON ledger.stream_id=checkpoint.stream_id "
        "AND ledger.consumer_group=checkpoint.consumer_group "
        "AND ledger.input_topic=checkpoint.input_topic AND ledger.occurrence_id=$9 "
        "WHERE checkpoint.stream_id=$1 AND checkpoint.consumer_group=$2 "
        "AND checkpoint.input_topic=$3 AND checkpoint.partition_id=$4::integer "
        "AND checkpoint.owner_token=$5 AND checkpoint.owner_epoch=$6::bigint "
        "AND checkpoint.checkpoint_version=$7::integer "
        "AND checkpoint.config_fingerprint=$8 FOR SHARE OF checkpoint",
        9, nullptr, values, nullptr, nullptr, 0));
    require_result(identity.get(), PGRES_TUPLES_OK);
    if (PQntuples(identity.get()) != 1)
        throw std::runtime_error("aggregation checkpoint ownership was fenced during identity precheck");
    const bool exists = !PQgetisnull(identity.get(), 0, 0);
    if (exists && (std::string_view(PQgetvalue(identity.get(), 0, 0)) != symbol ||
                   std::string_view(PQgetvalue(identity.get(), 0, 1)) != semantic_payload_sha256))
        throw std::runtime_error("capture occurrence conflicts with a different symbol or semantic payload");
    return exists;
}

void PostgresPool::persist_aggregation_transition(
    const AggregationCheckpointKey &key,
    const std::int64_t processed_next_offset,
    const std::int64_t expected_prior_next_offset,
    const bar_aggregator::BarAggregatorSymbolState &symbol_state,
    const market::NormalizedTrade &trade,
    const std::span<const std::byte> normalized_trade_payload,
    const std::string_view semantic_payload_sha256,
    const std::int64_t source_offset, const bool retain_unfinalized_trade,
    const std::vector<bar_aggregator::MarketBar> &one_minute,
    const std::vector<bar_aggregator::MarketBar> &five_minute,
    const std::vector<BarOutput> &outputs,
    const std::vector<std::string> &finalized_occurrence_ids,
    const std::vector<bar_aggregator::BarAggregatorSymbolState>
        &all_symbol_states,
    const std::string_view watermark_candidate_state,
    const AdmissionDisposition disposition,
    const std::string_view disposition_reason) {
  if (key.owner_epoch <= 0 || key.owner_token.empty() ||
      expected_prior_next_offset < 0 ||
      processed_next_offset <= expected_prior_next_offset ||
      processed_next_offset <= source_offset || source_offset < 0 ||
      source_offset == std::numeric_limits<std::int64_t>::max() ||
      processed_next_offset != source_offset + 1 || trade.symbol.empty() ||
      trade.event_id.empty() || semantic_payload_sha256.size() != 64U ||
      normalized_trade_payload.empty() || symbol_state.symbol != trade.symbol ||
      watermark_candidate_state.empty() ||
      watermark_candidate_state.size() > 64U * 1024U) {
    throw std::invalid_argument(
        "invalid per-record aggregation checkpoint transition");
  }
  if (semantic_payload_sha256 != market::semantic_trade_sha256(trade))
    throw std::invalid_argument("checkpoint digest does not match the "
                                "canonical semantic trade payload");
  const auto canonical_payload = streaming::serialize_trade(trade);
  if (canonical_payload.size() != normalized_trade_payload.size() ||
      !std::equal(canonical_payload.begin(), canonical_payload.end(),
                  normalized_trade_payload.begin()))
    throw std::invalid_argument("checkpoint trade bytes are not the canonical "
                                "serialization of the supplied trade");
  const auto lease = impl_->acquire();
  Result begin(execute_query(lease.connection, "BEGIN"));
  require_result(begin.get());
  try {
    const std::string partition = std::to_string(key.partition);
    const std::string epoch = std::to_string(key.owner_epoch);
    const std::string version = std::to_string(key.checkpoint_version);
    const std::string next_offset = std::to_string(processed_next_offset);
    const std::string prior_next_offset =
        std::to_string(expected_prior_next_offset);
    const std::string source_offset_text = std::to_string(source_offset);
    const std::string event_time =
        epoch_ms(static_cast<std::int64_t>(trade.source_timestamp_unix_ms));
    const std::string digest(semantic_payload_sha256);
    const std::string payload_hex = hex_encode(std::vector<std::byte>(
        normalized_trade_payload.begin(), normalized_trade_payload.end()));
    const std::string candidate_state(watermark_candidate_state);
    const auto disposition_text =
        disposition == AdmissionDisposition::late_side_output
            ? "late_side_output"
        : disposition == AdmissionDisposition::exact_duplicate
            ? "exact_duplicate"
        : disposition == AdmissionDisposition::rejected_malformed
            ? "rejected_malformed"
            : "admitted_to_bar";
    if (disposition_reason.empty())
      throw std::invalid_argument(
          "admission disposition reason must not be empty");
    const char *checkpoint_values[] = {
        key.stream_id.c_str(),    key.consumer_group.c_str(),
        key.input_topic.c_str(),  partition.c_str(),
        key.owner_token.c_str(),  epoch.c_str(),
        version.c_str(),          key.config_fingerprint.c_str(),
        next_offset.c_str(),      candidate_state.c_str(),
        prior_next_offset.c_str()};
    Result checkpoint(execute_query_params(
        lease.connection,
        "UPDATE market_aggregation_checkpoints SET "
        "processed_next_offset=$9::bigint,watermark_candidate_state=$10::jsonb,"
        "updated_at=NOW() "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND "
        "partition_id=$4::integer "
        "AND owner_token=$5 AND owner_epoch=$6::bigint AND "
        "checkpoint_version=$7::integer "
        "AND config_fingerprint=$8 AND processed_next_offset=$11::bigint "
        "RETURNING processed_next_offset",
        11, nullptr, checkpoint_values, nullptr, nullptr, 0));
    require_result(checkpoint.get(), PGRES_TUPLES_OK);
    if (PQntuples(checkpoint.get()) != 1)
      throw std::runtime_error(
          "checkpoint offset regression or stale partition owner");

    const char *identity_values[] = {key.stream_id.c_str(),
                                     key.consumer_group.c_str(),
                                     key.input_topic.c_str(),
                                     trade.event_id.c_str(),
                                     trade.symbol.c_str(),
                                     partition.c_str(),
                                     source_offset_text.c_str(),
                                     event_time.c_str(),
                                     digest.c_str()};
    Result identity(execute_query_params(
        lease.connection,
        "INSERT INTO market_aggregation_identity_ledger AS "
        "stored(stream_id,consumer_group,input_topic,occurrence_id,symbol,"
        "source_partition,source_offset,event_time,payload_sha256) "
        "VALUES($1,$2,$3,$4,$5,$6::integer,$7::bigint,to_timestamp($8::double "
        "precision/1000.0),$9) "
        "ON CONFLICT(stream_id,consumer_group,input_topic,occurrence_id) DO "
        "NOTHING RETURNING occurrence_id",
        9, nullptr, identity_values, nullptr, nullptr, 0));
    require_result(identity.get(), PGRES_TUPLES_OK);
    if (PQntuples(identity.get()) != 1) {
      const char *existing_values[] = {
          key.stream_id.c_str(), key.consumer_group.c_str(),
          key.input_topic.c_str(), trade.event_id.c_str()};
      Result existing(execute_query_params(
          lease.connection,
          "SELECT symbol,payload_sha256 FROM "
          "market_aggregation_identity_ledger "
          "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND "
          "occurrence_id=$4 FOR UPDATE",
          4, nullptr, existing_values, nullptr, nullptr, 0));
      require_result(existing.get(), PGRES_TUPLES_OK);
      if (PQntuples(existing.get()) != 1 ||
          std::string_view(PQgetvalue(existing.get(), 0, 0)) != trade.symbol ||
          std::string_view(PQgetvalue(existing.get(), 0, 1)) !=
              semantic_payload_sha256) {
        throw std::runtime_error("capture occurrence conflicts with a "
                                 "different symbol or semantic payload");
      }
      throw ExistingAggregationOccurrence{};
    }
    const std::string reason(disposition_reason);
    const char *admission_values[] = {
        key.stream_id.c_str(),      key.consumer_group.c_str(),
        key.input_topic.c_str(),    partition.c_str(),
        source_offset_text.c_str(), trade.event_id.c_str(),
        disposition_text,           reason.c_str()};
    Result admission(execute_query_params(
        lease.connection,
        "INSERT INTO "
        "market_aggregation_admission_dispositions(stream_id,consumer_group,"
        "input_topic,source_partition,source_offset,occurrence_id,disposition,"
        "reason) "
        "VALUES($1,$2,$3,$4::integer,$5::bigint,$6,$7,$8) ON "
        "CONFLICT(stream_id,consumer_group,input_topic,source_partition,source_"
        "offset) "
        "DO UPDATE SET "
        "occurrence_id=market_aggregation_admission_dispositions.occurrence_id "
        "WHERE market_aggregation_admission_dispositions.occurrence_id IS NOT "
        "DISTINCT FROM EXCLUDED.occurrence_id "
        "AND "
        "market_aggregation_admission_dispositions.disposition=EXCLUDED."
        "disposition AND "
        "market_aggregation_admission_dispositions.reason=EXCLUDED.reason "
        "RETURNING source_offset",
        8, nullptr, admission_values, nullptr, nullptr, 0));
    require_result(admission.get(), PGRES_TUPLES_OK);
    if (PQntuples(admission.get()) != 1)
      throw std::runtime_error(
          "admission disposition conflicts with persisted input occurrence");

    const char *symbol_owner_values[] = {key.stream_id.c_str(),
                                         key.consumer_group.c_str(),
                                         key.input_topic.c_str(),
                                         trade.symbol.c_str(),
                                         partition.c_str(),
                                         key.owner_token.c_str(),
                                         epoch.c_str()};
    Result symbol_owner(execute_query_params(
        lease.connection,
        "INSERT INTO "
        "market_aggregation_symbol_partition_owners(stream_id,consumer_group,"
        "input_topic,symbol,partition_id,owner_token,owner_epoch) "
        "VALUES($1,$2,$3,$4,$5::integer,$6,$7::bigint) ON "
        "CONFLICT(stream_id,consumer_group,input_topic,symbol) "
        "DO UPDATE SET "
        "owner_token=EXCLUDED.owner_token,owner_epoch=EXCLUDED.owner_epoch "
        "WHERE "
        "market_aggregation_symbol_partition_owners.partition_id=EXCLUDED."
        "partition_id "
        "RETURNING symbol",
        7, nullptr, symbol_owner_values, nullptr, nullptr, 0));
    require_result(symbol_owner.get(), PGRES_TUPLES_OK);
    if (PQntuples(symbol_owner.get()) != 1)
      throw std::runtime_error("symbol partition ownership conflict; refusing "
                               "cross-partition ordering");

    if (retain_unfinalized_trade) {
      const char *state_values[] = {
          key.stream_id.c_str(),   key.consumer_group.c_str(),
          key.input_topic.c_str(), partition.c_str(),
          trade.symbol.c_str(),    trade.event_id.c_str(),
          event_time.c_str(),      payload_hex.c_str(),
          digest.c_str(),          source_offset_text.c_str()};
      Result state(execute_query_params(
          lease.connection,
          "INSERT INTO "
          "market_aggregation_trade_state(stream_id,consumer_group,input_topic,"
          "partition_id,symbol,occurrence_id,event_time,normalized_trade,"
          "payload_sha256,source_offset) "
          "VALUES($1,$2,$3,$4::integer,$5,$6,to_timestamp($7::double "
          "precision/1000.0),decode($8,'hex'),$9,$10::bigint) "
          "ON CONFLICT(stream_id,consumer_group,input_topic,occurrence_id) DO "
          "UPDATE SET "
          "source_offset=market_aggregation_trade_state.source_offset "
          "WHERE "
          "market_aggregation_trade_state.payload_sha256=EXCLUDED.payload_"
          "sha256 AND market_aggregation_trade_state.symbol=EXCLUDED.symbol "
          "RETURNING occurrence_id",
          10, nullptr, state_values, nullptr, nullptr, 0));
      require_result(state.get(), PGRES_TUPLES_OK);
      if (PQntuples(state.get()) != 1)
        throw std::runtime_error(
            "unfinalized trade occurrence conflicts with checkpointed state");
    }

    std::vector<bar_aggregator::BarAggregatorSymbolState> states =
        all_symbol_states;
    if (states.empty())
      states.push_back(symbol_state);
    bool current_symbol_present = false;
    for (const auto &state : states) {
      if (state.symbol.empty())
        throw std::invalid_argument("invalid all-symbol watermark state");
      current_symbol_present =
          current_symbol_present || state.symbol == trade.symbol;
      const auto maximum = std::to_string(state.maximum_event_time_ms);
      const auto watermark = std::to_string(state.watermark_ms);
      const char *symbol_values[] = {
          key.stream_id.c_str(),   key.consumer_group.c_str(),
          key.input_topic.c_str(), partition.c_str(),
          state.symbol.c_str(),    maximum.c_str(),
          watermark.c_str()};
      Result symbol_result(execute_query_params(
          lease.connection,
          "INSERT INTO "
          "market_aggregation_symbol_state(stream_id,consumer_group,input_"
          "topic,partition_id,symbol,maximum_event_time_ms,watermark_ms) "
          "VALUES($1,$2,$3,$4::integer,$5,$6::bigint,$7::bigint) ON "
          "CONFLICT(stream_id,consumer_group,input_topic,partition_id,symbol) "
          "DO UPDATE SET "
          "maximum_event_time_ms=EXCLUDED.maximum_event_time_ms,watermark_ms="
          "EXCLUDED.watermark_ms RETURNING symbol",
          7, nullptr, symbol_values, nullptr, nullptr, 0));
      require_result(symbol_result.get(), PGRES_TUPLES_OK);
      if (PQntuples(symbol_result.get()) != 1)
        throw std::runtime_error("failed to persist checkpointed symbol state");
    }
    if (!current_symbol_present)
      throw std::invalid_argument(
          "all-symbol watermark state omitted current trade symbol");

    const auto
        insert_bar =
            [&](const bar_aggregator::MarketBar &bar) {
              const auto table = bar.interval == "5m" ? "5m" : "1m";
              const std::string start =
                  epoch_ms(bar.bar_start.time_since_epoch().count());
              const std::string end =
                  epoch_ms(bar.bar_end.time_since_epoch().count());
              const std::string first =
                  epoch_ms(bar.first_trade_time.time_since_epoch().count());
              const std::string last =
                  epoch_ms(bar.last_trade_time.time_since_epoch().count());
              const std::string open = double_text(bar.open),
                                high = double_text(bar.high),
                                low = double_text(bar.low),
                                close = double_text(bar.close),
                                volume = double_text(bar.volume),
                                trades = std::to_string(bar.trade_count),
                                received_min = std::to_string(
                                    bar.source_min_received_timestamp_unix_ms),
                                received_max = std::to_string(
                                    bar.source_max_received_timestamp_unix_ms);
              const char *values[] = {bar.event_id.c_str(),
                                      bar.symbol.c_str(),
                                      start.c_str(),
                                      end.c_str(),
                                      open.c_str(),
                                      high.c_str(),
                                      low.c_str(),
                                      close.c_str(),
                                      volume.c_str(),
                                      trades.c_str(),
                                      first.c_str(),
                                      last.c_str(),
                                      "finnhub",
                                      received_min.c_str(),
                                      received_max.c_str()};
              const std::string sql =
                  "INSERT INTO etf_bars_" + std::string(table) +
                  " AS stored "
                  "(bar_id,symbol,bar_start,bar_end,open,high,low,close,volume,"
                  "trade_count,first_trade_timestamp,last_trade_timestamp,"
                  "source,source_min_received_timestamp_unix_ms,source_max_"
                  "received_timestamp_unix_ms) "
                  "VALUES($1,$2,to_timestamp($3::double "
                  "precision/1000.0),to_timestamp($4::double "
                  "precision/"
                  "1000.0),$5,$6,$7,$8,$9,$10,to_timestamp($11::double "
                  "precision/1000.0),to_timestamp($12::double "
                  "precision/1000.0),$13,$14::bigint,$15::bigint) "
                  "ON CONFLICT(bar_id) DO UPDATE SET bar_id=stored.bar_id "
                  "WHERE stored.symbol=EXCLUDED.symbol AND "
                  "stored.bar_start=EXCLUDED.bar_start AND "
                  "stored.bar_end=EXCLUDED.bar_end "
                  "AND stored.open=EXCLUDED.open AND stored.high=EXCLUDED.high "
                  "AND stored.low=EXCLUDED.low AND stored.close=EXCLUDED.close "
                  "AND stored.volume=EXCLUDED.volume AND "
                  "stored.trade_count=EXCLUDED.trade_count "
                  "AND "
                  "stored.source_min_received_timestamp_unix_ms=EXCLUDED."
                  "source_min_received_timestamp_unix_ms AND "
                  "stored.source_max_received_timestamp_unix_ms=EXCLUDED."
                  "source_max_received_timestamp_unix_ms RETURNING bar_id";
              Result saved(execute_query_params(lease.connection, sql.c_str(),
                                                15, nullptr, values, nullptr,
                                                nullptr, 0));
              require_result(saved.get(), PGRES_TUPLES_OK);
              if (PQntuples(saved.get()) != 1)
                throw std::runtime_error(
                    "bar ID conflicts with different durable aggregate values");
              for (const auto &id : bar.trade_event_ids) {
                const std::string trade_time = epoch_ms(static_cast<std::int64_t>(id.event_time_ms));
                const char* id_values[] = {bar.symbol.c_str(), id.event_id.c_str(), trade_time.c_str(), id.semantic_payload_sha256.c_str()};
                Result persisted(execute_query_params(lease.connection,
                    "INSERT INTO market_processed_trade_events AS stored(symbol,event_id,event_time,payload_sha256) VALUES($1,$2,to_timestamp($3::double precision/1000.0),$4) "
                    "ON CONFLICT(symbol,event_id) DO UPDATE SET payload_sha256=COALESCE(stored.payload_sha256,EXCLUDED.payload_sha256) "
                    "WHERE stored.payload_sha256 IS NULL OR stored.payload_sha256=EXCLUDED.payload_sha256 RETURNING event_id",
                    4, nullptr, id_values, nullptr, nullptr, 0));
                require_result(persisted.get(), PGRES_TUPLES_OK);
                if (PQntuples(persisted.get()) != 1)
                  throw std::runtime_error(
                      "persisted bar occurrence ID conflicts with a different "
                      "semantic payload");
                const std::string received = std::to_string(id.received_time_ms);
                const std::string id_source_offset = std::to_string(id.source_offset);
                const char* constituent_values[] = {bar.event_id.c_str(), key.stream_id.c_str(), key.consumer_group.c_str(),
                    key.input_topic.c_str(), partition.c_str(), bar.symbol.c_str(), id.event_id.c_str(), trade_time.c_str(),
                    id.semantic_payload_sha256.c_str(), received.c_str(), id_source_offset.c_str()};
                Result constituent(execute_query_params(lease.connection,
                    "INSERT INTO market_aggregation_bar_constituents(bar_id,stream_id,consumer_group,input_topic,source_partition,symbol,occurrence_id,event_time_ms,payload_sha256,received_time_ms,source_offset) "
                    "VALUES($1,$2,$3,$4,$5::integer,$6,$7,$8::bigint,$9,$10::bigint,$11::bigint) "
                    "ON CONFLICT(bar_id,occurrence_id) DO UPDATE SET bar_id=market_aggregation_bar_constituents.bar_id "
                    "WHERE market_aggregation_bar_constituents.stream_id=EXCLUDED.stream_id AND market_aggregation_bar_constituents.consumer_group=EXCLUDED.consumer_group "
                    "AND market_aggregation_bar_constituents.input_topic=EXCLUDED.input_topic AND market_aggregation_bar_constituents.source_partition=EXCLUDED.source_partition "
                    "AND market_aggregation_bar_constituents.symbol=EXCLUDED.symbol AND market_aggregation_bar_constituents.event_time_ms=EXCLUDED.event_time_ms "
                    "AND market_aggregation_bar_constituents.payload_sha256=EXCLUDED.payload_sha256 AND market_aggregation_bar_constituents.received_time_ms=EXCLUDED.received_time_ms "
                    "AND market_aggregation_bar_constituents.source_offset=EXCLUDED.source_offset RETURNING occurrence_id",
                    11, nullptr, constituent_values, nullptr, nullptr, 0));
                require_result(constituent.get(), PGRES_TUPLES_OK);
                if (PQntuples(constituent.get()) != 1)
                  throw std::runtime_error(
                      "bar constituent ID conflicts with persisted membership");
              }
            };
    for (const auto &bar : one_minute)
      insert_bar(bar);
    for (const auto &bar : five_minute)
      insert_bar(bar);

    for (const auto &id : finalized_occurrence_ids) {
      const char *delete_values[] = {
          key.stream_id.c_str(), key.consumer_group.c_str(),
          key.input_topic.c_str(), id.c_str(), partition.c_str()};
      Result erased(execute_query_params(
          lease.connection,
          "DELETE FROM market_aggregation_trade_state WHERE stream_id=$1 AND "
          "consumer_group=$2 AND input_topic=$3 AND occurrence_id=$4 AND "
          "partition_id=$5::integer",
          5, nullptr, delete_values, nullptr, nullptr, 0));
      require_result(erased.get());
    }

    for (const auto &output : outputs) {
      const auto output_payload = hex_encode(output.payload);
      const char *output_values[] = {output.event_id.c_str(),
                                     output.topic.c_str(), output.key.c_str(),
                                     output_payload.c_str()};
      Result saved(execute_query_params(
          lease.connection,
          "INSERT INTO market_bar_outbox(event_id,topic,message_key,payload) "
          "VALUES($1,$2,$3,decode($4,'hex')) "
          "ON CONFLICT(event_id) DO UPDATE SET "
          "event_id=market_bar_outbox.event_id WHERE "
          "market_bar_outbox.topic=EXCLUDED.topic AND "
          "market_bar_outbox.message_key=EXCLUDED.message_key AND "
          "market_bar_outbox.payload=EXCLUDED.payload RETURNING event_id",
          4, nullptr, output_values, nullptr, nullptr, 0));
      require_result(saved.get(), PGRES_TUPLES_OK);
      if (PQntuples(saved.get()) != 1)
        throw std::runtime_error(
            "bar output event ID conflicts with different outbox bytes");
      const char *link_values[] = {output.event_id.c_str(),
                                   key.stream_id.c_str(),
                                   key.consumer_group.c_str(),
                                   key.input_topic.c_str(),
                                   partition.c_str(),
                                   next_offset.c_str(),
                                   key.owner_token.c_str(),
                                   epoch.c_str(),
                                   key.config_fingerprint.c_str()};
      Result linked(execute_query_params(
          lease.connection,
          "INSERT INTO "
          "market_aggregation_output_links(output_event_id,stream_id,consumer_"
          "group,input_topic,source_partition,through_offset,owner_token,owner_"
          "epoch,config_fingerprint) "
          "VALUES($1,$2,$3,$4,$5::integer,$6::bigint,$7,$8::bigint,$9) ON "
          "CONFLICT(output_event_id) DO UPDATE SET "
          "output_event_id=market_aggregation_output_links.output_event_id "
          "WHERE market_aggregation_output_links.stream_id=EXCLUDED.stream_id "
          "AND "
          "market_aggregation_output_links.consumer_group=EXCLUDED.consumer_"
          "group AND "
          "market_aggregation_output_links.input_topic=EXCLUDED.input_topic "
          "AND "
          "market_aggregation_output_links.source_partition=EXCLUDED.source_"
          "partition AND "
          "market_aggregation_output_links.through_offset=EXCLUDED.through_"
          "offset AND "
          "market_aggregation_output_links.config_fingerprint=EXCLUDED.config_"
          "fingerprint RETURNING output_event_id",
          9, nullptr, link_values, nullptr, nullptr, 0));
      require_result(linked.get(), PGRES_TUPLES_OK);
      if (PQntuples(linked.get()) != 1)
        throw std::runtime_error(
            "bar output intent changed source checkpoint linkage");
    }
    wait_before_aggregation_checkpoint_commit_for_test(outputs.size());
    Result commit(execute_query(lease.connection, "COMMIT"));
    require_result(commit.get());
  } catch (...) {
    Result rollback(execute_query(lease.connection, "ROLLBACK"));
    static_cast<void>(rollback);
    throw;
  }
}

void PostgresPool::persist_aggregation_batch_transition(
    const AggregationCheckpointKey &key,
    const std::int64_t processed_next_offset,
    const std::int64_t expected_prior_next_offset,
    const AggregationCheckpointBatch &batch) {
  if (key.owner_epoch <= 0 || key.owner_token.empty() || key.partition < 0 ||
      expected_prior_next_offset < 0 ||
      processed_next_offset <= expected_prior_next_offset ||
      batch.records.empty() || batch.records.size() > 10000U ||
      batch.watermark_candidate_state.empty() ||
      batch.watermark_candidate_state.size() > 64U * 1024U) {
    throw std::invalid_argument("invalid batch aggregation checkpoint transition");
  }
  std::int64_t previous_offset = expected_prior_next_offset - 1;
  std::unordered_map<std::string, std::pair<std::string, std::string>> batch_ids;
  for (const auto &record : batch.records) {
    if (record.source_offset <= previous_offset ||
        record.source_offset == std::numeric_limits<std::int64_t>::max() ||
        record.source_offset >= processed_next_offset ||
        record.disposition_reason.empty())
      throw std::invalid_argument("batch records must have increasing offsets and dispositions");
    previous_offset = record.source_offset;
    if (record.trade) {
      const auto &trade = *record.trade;
      if (trade.symbol.empty() || trade.event_id.empty() ||
          record.semantic_payload_sha256.size() != 64U ||
          record.normalized_trade_payload.empty() ||
          record.semantic_payload_sha256 != market::semantic_trade_sha256(trade))
        throw std::invalid_argument("batch record has invalid trade identity or digest");
      const auto canonical = streaming::serialize_trade(trade);
      if (canonical.size() != record.normalized_trade_payload.size() ||
          !std::equal(canonical.begin(), canonical.end(),
                      record.normalized_trade_payload.begin()))
        throw std::invalid_argument("batch trade bytes are not canonical");
      auto [found, inserted] = batch_ids.emplace(
          trade.event_id, std::make_pair(trade.symbol, record.semantic_payload_sha256));
      if (!inserted && found->second !=
                           std::make_pair(trade.symbol, record.semantic_payload_sha256))
        throw std::runtime_error("one batch occurrence ID has conflicting semantic payloads");
      if (record.auxiliary_output)
        throw std::invalid_argument("trade batch record cannot have an auxiliary output");
    } else if (!record.auxiliary_output) {
      throw std::invalid_argument("non-trade batch record is missing its auxiliary output");
    }
    if (record.auxiliary_output &&
        (record.auxiliary_output->event_id.empty() ||
         record.auxiliary_output->topic.empty() ||
         record.auxiliary_output->key.empty() ||
         record.auxiliary_output->payload.empty()))
      throw std::invalid_argument("batch auxiliary output is incomplete");
  }
  if (processed_next_offset != batch.records.back().source_offset + 1)
    throw std::invalid_argument("batch next offset must follow the final source record");
  for (const auto &output : batch.outputs) {
    if (output.output.event_id.empty() || output.output.topic.empty() ||
        output.output.key.empty() || output.output.payload.empty() ||
        output.through_offset <= expected_prior_next_offset ||
        output.through_offset > processed_next_offset)
      throw std::invalid_argument("batch output has invalid source frontier or payload");
  }
  const auto auxiliary_outputs = static_cast<std::size_t>(std::count_if(
      batch.records.begin(), batch.records.end(),
      [](const auto &record) { return record.auxiliary_output.has_value(); }));
  if (batch.outputs.size() + auxiliary_outputs >= 10000U)
    throw std::invalid_argument("batch output count exceeds the Kafka transaction bound");

  const auto lease = impl_->acquire();
  Result begin(execute_query(lease.connection, "BEGIN"));
  require_result(begin.get());
  try {
    const std::string partition = std::to_string(key.partition);
    const std::string epoch = std::to_string(key.owner_epoch);
    const std::string version = std::to_string(key.checkpoint_version);
    const std::string next = std::to_string(processed_next_offset);
    const std::string prior = std::to_string(expected_prior_next_offset);
    const std::string candidate(batch.watermark_candidate_state);
    const char *checkpoint_values[] = {
        key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(),
        partition.c_str(), key.owner_token.c_str(), epoch.c_str(), version.c_str(),
        key.config_fingerprint.c_str(), next.c_str(), candidate.c_str(), prior.c_str()};
    Result checkpoint(execute_query_params(
        lease.connection,
        "UPDATE market_aggregation_checkpoints SET "
        "processed_next_offset=$9::bigint,watermark_candidate_state=$10::jsonb,updated_at=NOW() "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND partition_id=$4::integer "
        "AND owner_token=$5 AND owner_epoch=$6::bigint AND checkpoint_version=$7::integer "
        "AND config_fingerprint=$8 AND processed_next_offset=$11::bigint RETURNING processed_next_offset",
        11, nullptr, checkpoint_values, nullptr, nullptr, 0));
    require_result(checkpoint.get(), PGRES_TUPLES_OK);
    if (PQntuples(checkpoint.get()) != 1)
      throw std::runtime_error("batch checkpoint CAS rejected a stale offset or owner");

    std::unordered_map<std::string, std::pair<std::string, std::string>> seen_ids;
    const auto disposition_text = [](const AdmissionDisposition disposition) {
      switch (disposition) {
      case AdmissionDisposition::admitted_to_bar: return "admitted_to_bar";
      case AdmissionDisposition::late_side_output: return "late_side_output";
      case AdmissionDisposition::exact_duplicate: return "exact_duplicate";
      case AdmissionDisposition::rejected_malformed: return "rejected_malformed";
      }
      throw std::invalid_argument("unknown batch admission disposition");
    };
    const auto save_output = [&](const BarOutput &output,
                                 const std::int64_t through_offset) {
      const auto output_payload = hex_encode(output.payload);
      const char *output_values[] = {output.event_id.c_str(), output.topic.c_str(),
                                     output.key.c_str(), output_payload.c_str()};
      Result saved(execute_query_params(
          lease.connection,
          "INSERT INTO market_bar_outbox(event_id,topic,message_key,payload) VALUES($1,$2,$3,decode($4,'hex')) "
          "ON CONFLICT(event_id) DO UPDATE SET event_id=market_bar_outbox.event_id WHERE "
          "market_bar_outbox.topic=EXCLUDED.topic AND market_bar_outbox.message_key=EXCLUDED.message_key "
          "AND market_bar_outbox.payload=EXCLUDED.payload RETURNING event_id",
          4, nullptr, output_values, nullptr, nullptr, 0));
      require_result(saved.get(), PGRES_TUPLES_OK);
      if (PQntuples(saved.get()) != 1)
        throw std::runtime_error("batch outbox event ID conflicts with different bytes");
      const auto through = std::to_string(through_offset);
      const char *link_values[] = {output.event_id.c_str(), key.stream_id.c_str(),
          key.consumer_group.c_str(), key.input_topic.c_str(), partition.c_str(),
          through.c_str(), key.owner_token.c_str(), epoch.c_str(),
          key.config_fingerprint.c_str()};
      Result linked(execute_query_params(
          lease.connection,
          "INSERT INTO market_aggregation_output_links(output_event_id,stream_id,consumer_group,input_topic,source_partition,through_offset,owner_token,owner_epoch,config_fingerprint) "
          "VALUES($1,$2,$3,$4,$5::integer,$6::bigint,$7,$8::bigint,$9) ON CONFLICT(output_event_id) DO UPDATE SET "
          "output_event_id=market_aggregation_output_links.output_event_id WHERE "
          "market_aggregation_output_links.stream_id=EXCLUDED.stream_id AND market_aggregation_output_links.consumer_group=EXCLUDED.consumer_group "
          "AND market_aggregation_output_links.input_topic=EXCLUDED.input_topic AND market_aggregation_output_links.source_partition=EXCLUDED.source_partition "
          "AND market_aggregation_output_links.through_offset=EXCLUDED.through_offset AND market_aggregation_output_links.config_fingerprint=EXCLUDED.config_fingerprint "
          "RETURNING output_event_id",
          9, nullptr, link_values, nullptr, nullptr, 0));
      require_result(linked.get(), PGRES_TUPLES_OK);
      if (PQntuples(linked.get()) != 1)
        throw std::runtime_error("batch output intent changed its source checkpoint linkage");
    };

    for (const auto &record : batch.records) {
      const auto source_offset = std::to_string(record.source_offset);
      const auto occurrence = record.trade ? record.trade->event_id : record.occurrence_id;
      const std::string reason(record.disposition_reason);
      if (record.trade) {
        const auto &trade = *record.trade;
        const auto duplicate = record.disposition == AdmissionDisposition::exact_duplicate;
        const auto batch_seen = seen_ids.find(trade.event_id);
        if (duplicate) {
          bool verified_in_batch = batch_seen != seen_ids.end();
          if (verified_in_batch && batch_seen->second !=
                                      std::make_pair(trade.symbol, record.semantic_payload_sha256))
            throw std::runtime_error("intra-batch duplicate occurrence conflicts with its first payload");
          if (!verified_in_batch) {
            const char *identity_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
                key.input_topic.c_str(), trade.event_id.c_str(), trade.symbol.c_str(),
                record.semantic_payload_sha256.c_str()};
            Result identity(execute_query_params(
                lease.connection,
                "SELECT occurrence_id FROM market_aggregation_identity_ledger WHERE stream_id=$1 AND consumer_group=$2 "
                "AND input_topic=$3 AND occurrence_id=$4 AND symbol=$5 AND payload_sha256=$6 FOR UPDATE",
                6, nullptr, identity_values, nullptr, nullptr, 0));
            require_result(identity.get(), PGRES_TUPLES_OK);
            if (PQntuples(identity.get()) != 1)
              throw std::runtime_error("duplicate batch record has no matching durable occurrence identity");
          }
        } else {
          const auto event_time = epoch_ms(static_cast<std::int64_t>(trade.source_timestamp_unix_ms));
          const auto digest = record.semantic_payload_sha256;
          const char *identity_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
              key.input_topic.c_str(), trade.event_id.c_str(), trade.symbol.c_str(),
              partition.c_str(), source_offset.c_str(), event_time.c_str(), digest.c_str()};
          Result identity(execute_query_params(
              lease.connection,
              "INSERT INTO market_aggregation_identity_ledger AS stored(stream_id,consumer_group,input_topic,occurrence_id,symbol,source_partition,source_offset,event_time,payload_sha256) "
              "VALUES($1,$2,$3,$4,$5,$6::integer,$7::bigint,to_timestamp($8::double precision/1000.0),$9) "
              "ON CONFLICT(stream_id,consumer_group,input_topic,occurrence_id) DO NOTHING RETURNING occurrence_id",
              9, nullptr, identity_values, nullptr, nullptr, 0));
          require_result(identity.get(), PGRES_TUPLES_OK);
          if (PQntuples(identity.get()) != 1) {
            const char *existing_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
                key.input_topic.c_str(), trade.event_id.c_str()};
            Result existing(execute_query_params(
                lease.connection,
                "SELECT symbol,payload_sha256 FROM market_aggregation_identity_ledger WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND occurrence_id=$4 FOR UPDATE",
                4, nullptr, existing_values, nullptr, nullptr, 0));
            require_result(existing.get(), PGRES_TUPLES_OK);
            if (PQntuples(existing.get()) != 1 ||
                std::string_view(PQgetvalue(existing.get(), 0, 0)) != trade.symbol ||
                std::string_view(PQgetvalue(existing.get(), 0, 1)) != digest)
              throw std::runtime_error("batch occurrence conflicts with a different durable payload");
            throw ExistingAggregationOccurrence{};
          }
          seen_ids.emplace(trade.event_id, std::make_pair(trade.symbol, digest));
          const char *owner_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
              key.input_topic.c_str(), trade.symbol.c_str(), partition.c_str(),
              key.owner_token.c_str(), epoch.c_str()};
          Result symbol_owner(execute_query_params(
              lease.connection,
              "INSERT INTO market_aggregation_symbol_partition_owners(stream_id,consumer_group,input_topic,symbol,partition_id,owner_token,owner_epoch) "
              "VALUES($1,$2,$3,$4,$5::integer,$6,$7::bigint) ON CONFLICT(stream_id,consumer_group,input_topic,symbol) DO UPDATE SET "
              "owner_token=EXCLUDED.owner_token,owner_epoch=EXCLUDED.owner_epoch WHERE market_aggregation_symbol_partition_owners.partition_id=EXCLUDED.partition_id RETURNING symbol",
              7, nullptr, owner_values, nullptr, nullptr, 0));
          require_result(symbol_owner.get(), PGRES_TUPLES_OK);
          if (PQntuples(symbol_owner.get()) != 1)
            throw std::runtime_error("symbol partition ownership conflict in batch");
          if (record.retain_unfinalized_trade) {
            const auto payload_hex = hex_encode(record.normalized_trade_payload);
            const char *state_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
                key.input_topic.c_str(), partition.c_str(), trade.symbol.c_str(), trade.event_id.c_str(),
                event_time.c_str(), payload_hex.c_str(), digest.c_str(), source_offset.c_str()};
            Result state(execute_query_params(
                lease.connection,
                "INSERT INTO market_aggregation_trade_state(stream_id,consumer_group,input_topic,partition_id,symbol,occurrence_id,event_time,normalized_trade,payload_sha256,source_offset) "
                "VALUES($1,$2,$3,$4::integer,$5,$6,to_timestamp($7::double precision/1000.0),decode($8,'hex'),$9,$10::bigint) "
                "ON CONFLICT(stream_id,consumer_group,input_topic,occurrence_id) DO UPDATE SET source_offset=market_aggregation_trade_state.source_offset "
                "WHERE market_aggregation_trade_state.payload_sha256=EXCLUDED.payload_sha256 AND market_aggregation_trade_state.symbol=EXCLUDED.symbol RETURNING occurrence_id",
                10, nullptr, state_values, nullptr, nullptr, 0));
            require_result(state.get(), PGRES_TUPLES_OK);
            if (PQntuples(state.get()) != 1)
              throw std::runtime_error("batch active trade state conflicts with checkpointed identity");
          }
        }
      }
      const auto disposition = disposition_text(record.disposition);
      const char *admission_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
          key.input_topic.c_str(), partition.c_str(), source_offset.c_str(),
          occurrence.empty() ? nullptr : occurrence.c_str(), disposition, reason.c_str()};
      Result admission(execute_query_params(
          lease.connection,
          "INSERT INTO market_aggregation_admission_dispositions(stream_id,consumer_group,input_topic,source_partition,source_offset,occurrence_id,disposition,reason) "
          "VALUES($1,$2,$3,$4::integer,$5::bigint,$6,$7,$8) ON CONFLICT(stream_id,consumer_group,input_topic,source_partition,source_offset) DO UPDATE SET "
          "occurrence_id=market_aggregation_admission_dispositions.occurrence_id WHERE market_aggregation_admission_dispositions.occurrence_id IS NOT DISTINCT FROM EXCLUDED.occurrence_id "
          "AND market_aggregation_admission_dispositions.disposition=EXCLUDED.disposition AND market_aggregation_admission_dispositions.reason=EXCLUDED.reason RETURNING source_offset",
          8, nullptr, admission_values, nullptr, nullptr, 0));
      require_result(admission.get(), PGRES_TUPLES_OK);
      if (PQntuples(admission.get()) != 1)
        throw std::runtime_error("batch admission disposition conflicts with a persisted source offset");
      if (record.auxiliary_output)
        save_output(*record.auxiliary_output, record.source_offset + 1);
    }

    for (const auto &state : batch.all_symbol_states) {
      if (state.symbol.empty())
        throw std::invalid_argument("batch all-symbol watermark state contains an empty symbol");
      const auto maximum = std::to_string(state.maximum_event_time_ms);
      const auto watermark = std::to_string(state.watermark_ms);
      const char *symbol_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
          key.input_topic.c_str(), partition.c_str(), state.symbol.c_str(), maximum.c_str(), watermark.c_str()};
      Result saved(execute_query_params(
          lease.connection,
          "INSERT INTO market_aggregation_symbol_state(stream_id,consumer_group,input_topic,partition_id,symbol,maximum_event_time_ms,watermark_ms) "
          "VALUES($1,$2,$3,$4::integer,$5,$6::bigint,$7::bigint) ON CONFLICT(stream_id,consumer_group,input_topic,partition_id,symbol) DO UPDATE SET "
          "maximum_event_time_ms=EXCLUDED.maximum_event_time_ms,watermark_ms=EXCLUDED.watermark_ms RETURNING symbol",
          7, nullptr, symbol_values, nullptr, nullptr, 0));
      require_result(saved.get(), PGRES_TUPLES_OK);
      if (PQntuples(saved.get()) != 1)
        throw std::runtime_error("failed to persist batch watermark symbol state");
    }

    const auto insert_bar = [&](const bar_aggregator::MarketBar &bar) {
      const auto table = bar.interval == "5m" ? "5m" : "1m";
      const auto start = epoch_ms(bar.bar_start.time_since_epoch().count());
      const auto end = epoch_ms(bar.bar_end.time_since_epoch().count());
      const auto first = epoch_ms(bar.first_trade_time.time_since_epoch().count());
      const auto last = epoch_ms(bar.last_trade_time.time_since_epoch().count());
      const auto open = double_text(bar.open), high = double_text(bar.high),
                 low = double_text(bar.low), close = double_text(bar.close),
                 volume = double_text(bar.volume), trades = std::to_string(bar.trade_count),
                 received_min = std::to_string(bar.source_min_received_timestamp_unix_ms),
                 received_max = std::to_string(bar.source_max_received_timestamp_unix_ms);
      const char *values[] = {bar.event_id.c_str(), bar.symbol.c_str(), start.c_str(), end.c_str(),
          open.c_str(), high.c_str(), low.c_str(), close.c_str(), volume.c_str(), trades.c_str(),
          first.c_str(), last.c_str(), "finnhub", received_min.c_str(), received_max.c_str()};
      const auto sql = "INSERT INTO etf_bars_" + std::string(table) +
          " AS stored (bar_id,symbol,bar_start,bar_end,open,high,low,close,volume,trade_count,first_trade_timestamp,last_trade_timestamp,source,source_min_received_timestamp_unix_ms,source_max_received_timestamp_unix_ms) "
          "VALUES($1,$2,to_timestamp($3::double precision/1000.0),to_timestamp($4::double precision/1000.0),$5,$6,$7,$8,$9,$10,to_timestamp($11::double precision/1000.0),to_timestamp($12::double precision/1000.0),$13,$14::bigint,$15::bigint) "
          "ON CONFLICT(bar_id) DO UPDATE SET bar_id=stored.bar_id WHERE stored.symbol=EXCLUDED.symbol AND stored.bar_start=EXCLUDED.bar_start AND stored.bar_end=EXCLUDED.bar_end "
          "AND stored.open=EXCLUDED.open AND stored.high=EXCLUDED.high AND stored.low=EXCLUDED.low AND stored.close=EXCLUDED.close AND stored.volume=EXCLUDED.volume AND stored.trade_count=EXCLUDED.trade_count "
          "AND stored.source_min_received_timestamp_unix_ms=EXCLUDED.source_min_received_timestamp_unix_ms AND stored.source_max_received_timestamp_unix_ms=EXCLUDED.source_max_received_timestamp_unix_ms RETURNING bar_id";
      Result saved(execute_query_params(lease.connection, sql.c_str(), 15, nullptr, values, nullptr, nullptr, 0));
      require_result(saved.get(), PGRES_TUPLES_OK);
      if (PQntuples(saved.get()) != 1)
        throw std::runtime_error("batch bar ID conflicts with different aggregate values");
      for (const auto &id : bar.trade_event_ids) {
        const auto trade_time = epoch_ms(static_cast<std::int64_t>(id.event_time_ms));
        const char *id_values[] = {bar.symbol.c_str(), id.event_id.c_str(), trade_time.c_str(), id.semantic_payload_sha256.c_str()};
        Result persisted(execute_query_params(lease.connection,
            "INSERT INTO market_processed_trade_events AS stored(symbol,event_id,event_time,payload_sha256) VALUES($1,$2,to_timestamp($3::double precision/1000.0),$4) "
            "ON CONFLICT(symbol,event_id) DO UPDATE SET payload_sha256=COALESCE(stored.payload_sha256,EXCLUDED.payload_sha256) WHERE stored.payload_sha256 IS NULL OR stored.payload_sha256=EXCLUDED.payload_sha256 RETURNING event_id",
            4, nullptr, id_values, nullptr, nullptr, 0));
        require_result(persisted.get(), PGRES_TUPLES_OK);
        if (PQntuples(persisted.get()) != 1)
          throw std::runtime_error("batch bar occurrence conflicts with a different semantic payload");
        const auto received = std::to_string(id.received_time_ms);
        const auto id_source_offset = std::to_string(id.source_offset);
        const char *constituent_values[] = {bar.event_id.c_str(), key.stream_id.c_str(), key.consumer_group.c_str(),
            key.input_topic.c_str(), partition.c_str(), bar.symbol.c_str(), id.event_id.c_str(), trade_time.c_str(),
            id.semantic_payload_sha256.c_str(), received.c_str(), id_source_offset.c_str()};
        Result constituent(execute_query_params(lease.connection,
            "INSERT INTO market_aggregation_bar_constituents(bar_id,stream_id,consumer_group,input_topic,source_partition,symbol,occurrence_id,event_time_ms,payload_sha256,received_time_ms,source_offset) "
            "VALUES($1,$2,$3,$4,$5::integer,$6,$7,$8::bigint,$9,$10::bigint,$11::bigint) ON CONFLICT(bar_id,occurrence_id) DO UPDATE SET bar_id=market_aggregation_bar_constituents.bar_id "
            "WHERE market_aggregation_bar_constituents.stream_id=EXCLUDED.stream_id AND market_aggregation_bar_constituents.consumer_group=EXCLUDED.consumer_group AND market_aggregation_bar_constituents.input_topic=EXCLUDED.input_topic "
            "AND market_aggregation_bar_constituents.source_partition=EXCLUDED.source_partition AND market_aggregation_bar_constituents.symbol=EXCLUDED.symbol AND market_aggregation_bar_constituents.event_time_ms=EXCLUDED.event_time_ms "
            "AND market_aggregation_bar_constituents.payload_sha256=EXCLUDED.payload_sha256 AND market_aggregation_bar_constituents.received_time_ms=EXCLUDED.received_time_ms AND market_aggregation_bar_constituents.source_offset=EXCLUDED.source_offset RETURNING occurrence_id",
            11, nullptr, constituent_values, nullptr, nullptr, 0));
        require_result(constituent.get(), PGRES_TUPLES_OK);
        if (PQntuples(constituent.get()) != 1)
          throw std::runtime_error("batch bar constituent conflicts with persisted membership");
      }
    };
    for (const auto &bar : batch.one_minute) insert_bar(bar);
    for (const auto &bar : batch.five_minute) insert_bar(bar);

    for (const auto &id : batch.finalized_occurrence_ids) {
      const char *delete_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
          key.input_topic.c_str(), id.c_str(), partition.c_str()};
      Result erased(execute_query_params(lease.connection,
          "DELETE FROM market_aggregation_trade_state WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND occurrence_id=$4 AND partition_id=$5::integer",
          5, nullptr, delete_values, nullptr, nullptr, 0));
      require_result(erased.get());
    }
    for (const auto &output : batch.outputs) save_output(output.output, output.through_offset);
    wait_before_aggregation_checkpoint_commit_for_test(
        batch.outputs.size() + auxiliary_outputs);
    Result commit(execute_query(lease.connection, "COMMIT"));
    require_result(commit.get());
  } catch (...) {
    Result rollback(execute_query(lease.connection, "ROLLBACK"));
    static_cast<void>(rollback);
    throw;
  }
}

void PostgresPool::persist_aggregation_auxiliary_transition(
    const AggregationCheckpointKey &key,
    const std::int64_t processed_next_offset,
    const std::int64_t expected_prior_next_offset, const BarOutput &output,
    const AdmissionDisposition disposition,
    const std::string_view disposition_reason,
    const std::string_view occurrence_id) {
  if (key.owner_epoch <= 0 || key.owner_token.empty() ||
      expected_prior_next_offset < 0 ||
      processed_next_offset <= expected_prior_next_offset ||
      processed_next_offset <= 0 || key.partition < 0 ||
      output.event_id.empty() || output.topic.empty() || output.key.empty() ||
      output.payload.empty())
    throw std::invalid_argument(
        "invalid auxiliary aggregation checkpoint transition");
  const auto lease = impl_->acquire();
  Result begin(execute_query(lease.connection, "BEGIN"));
  require_result(begin.get());
  try {
    const std::string partition = std::to_string(key.partition),
                      epoch = std::to_string(key.owner_epoch),
                      version = std::to_string(key.checkpoint_version),
                      next = std::to_string(processed_next_offset),
                      prior = std::to_string(expected_prior_next_offset);
    const char *checkpoint_values[] = {key.stream_id.c_str(),
                                       key.consumer_group.c_str(),
                                       key.input_topic.c_str(),
                                       partition.c_str(),
                                       key.owner_token.c_str(),
                                       epoch.c_str(),
                                       version.c_str(),
                                       key.config_fingerprint.c_str(),
                                       next.c_str(),
                                       prior.c_str()};
    Result advanced(execute_query_params(
        lease.connection,
        "UPDATE market_aggregation_checkpoints SET "
        "processed_next_offset=$9::bigint,updated_at=NOW() "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND "
        "partition_id=$4::integer "
        "AND owner_token=$5 AND owner_epoch=$6::bigint AND "
        "checkpoint_version=$7::integer "
        "AND config_fingerprint=$8 AND processed_next_offset=$10::bigint "
        "RETURNING processed_next_offset",
        10, nullptr, checkpoint_values, nullptr, nullptr, 0));
    require_result(advanced.get(), PGRES_TUPLES_OK);
    if (PQntuples(advanced.get()) != 1)
      throw std::runtime_error(
          "auxiliary checkpoint update was fenced or regressed");
    if (disposition_reason.empty())
      throw std::invalid_argument(
          "admission disposition reason must not be empty");
    const auto disposition_text =
        disposition == AdmissionDisposition::late_side_output
            ? "late_side_output"
        : disposition == AdmissionDisposition::exact_duplicate
            ? "exact_duplicate"
        : disposition == AdmissionDisposition::rejected_malformed
            ? "rejected_malformed"
            : "admitted_to_bar";
    const auto source_offset = std::to_string(processed_next_offset - 1);
    const std::string occurrence(occurrence_id);
    const std::string reason(disposition_reason);
    const char *admission_values[] = {
        key.stream_id.c_str(),
        key.consumer_group.c_str(),
        key.input_topic.c_str(),
        partition.c_str(),
        source_offset.c_str(),
        occurrence.empty() ? nullptr : occurrence.c_str(),
        disposition_text,
        reason.c_str()};
    Result admission(execute_query_params(
        lease.connection,
        "INSERT INTO "
        "market_aggregation_admission_dispositions(stream_id,consumer_group,"
        "input_topic,source_partition,source_offset,occurrence_id,disposition,"
        "reason) "
        "VALUES($1,$2,$3,$4::integer,$5::bigint,$6,$7,$8) ON "
        "CONFLICT(stream_id,consumer_group,input_topic,source_partition,source_"
        "offset) "
        "DO UPDATE SET "
        "source_offset=market_aggregation_admission_dispositions.source_offset "
        "WHERE market_aggregation_admission_dispositions.occurrence_id IS NOT "
        "DISTINCT FROM EXCLUDED.occurrence_id "
        "AND "
        "market_aggregation_admission_dispositions.disposition=EXCLUDED."
        "disposition AND "
        "market_aggregation_admission_dispositions.reason=EXCLUDED.reason "
        "RETURNING source_offset",
        8, nullptr, admission_values, nullptr, nullptr, 0));
    require_result(admission.get(), PGRES_TUPLES_OK);
    if (PQntuples(admission.get()) != 1)
      throw std::runtime_error(
          "admission disposition conflicts with persisted input occurrence");
    const auto payload_hex = hex_encode(output.payload);
    const char *outbox_values[] = {output.event_id.c_str(),
                                   output.topic.c_str(), output.key.c_str(),
                                   payload_hex.c_str()};
    Result saved(execute_query_params(
        lease.connection,
        "INSERT INTO market_bar_outbox(event_id,topic,message_key,payload) "
        "VALUES($1,$2,$3,decode($4,'hex')) "
        "ON CONFLICT(event_id) DO UPDATE SET "
        "event_id=market_bar_outbox.event_id WHERE "
        "market_bar_outbox.topic=EXCLUDED.topic "
        "AND market_bar_outbox.message_key=EXCLUDED.message_key AND "
        "market_bar_outbox.payload=EXCLUDED.payload RETURNING event_id",
        4, nullptr, outbox_values, nullptr, nullptr, 0));
    require_result(saved.get(), PGRES_TUPLES_OK);
    if (PQntuples(saved.get()) != 1)
      throw std::runtime_error(
          "auxiliary output identity conflicts with different bytes");
    const char *link_values[] = {output.event_id.c_str(),
                                 key.stream_id.c_str(),
                                 key.consumer_group.c_str(),
                                 key.input_topic.c_str(),
                                 partition.c_str(),
                                 next.c_str(),
                                 key.owner_token.c_str(),
                                 epoch.c_str(),
                                 key.config_fingerprint.c_str()};
    Result linked(execute_query_params(
        lease.connection,
        "INSERT INTO "
        "market_aggregation_output_links(output_event_id,stream_id,consumer_"
        "group,input_topic,source_partition,through_offset,owner_token,owner_"
        "epoch,config_fingerprint) "
        "VALUES($1,$2,$3,$4,$5::integer,$6::bigint,$7,$8::bigint,$9) ON "
        "CONFLICT(output_event_id) DO UPDATE "
        "SET output_event_id=market_aggregation_output_links.output_event_id "
        "WHERE market_aggregation_output_links.stream_id=EXCLUDED.stream_id "
        "AND "
        "market_aggregation_output_links.consumer_group=EXCLUDED.consumer_"
        "group AND "
        "market_aggregation_output_links.input_topic=EXCLUDED.input_topic "
        "AND "
        "market_aggregation_output_links.source_partition=EXCLUDED.source_"
        "partition AND "
        "market_aggregation_output_links.through_offset=EXCLUDED.through_"
        "offset "
        "AND "
        "market_aggregation_output_links.config_fingerprint=EXCLUDED.config_"
        "fingerprint RETURNING output_event_id",
        9, nullptr, link_values, nullptr, nullptr, 0));
    require_result(linked.get(), PGRES_TUPLES_OK);
    if (PQntuples(linked.get()) != 1)
      throw std::runtime_error(
          "auxiliary output intent scope changed on replay");
    Result commit(execute_query(lease.connection, "COMMIT"));
    require_result(commit.get());
  } catch (...) {
    Result rollback(execute_query(lease.connection, "ROLLBACK"));
    static_cast<void>(rollback);
    throw;
  }
}

void PostgresPool::advance_duplicate_aggregation_checkpoint(
    const AggregationCheckpointKey &key,
    const std::int64_t processed_next_offset,
    const std::int64_t expected_prior_next_offset,
    const market::NormalizedTrade &trade,
    const std::string_view semantic_payload_sha256,
    const std::int64_t source_offset) {
  if (key.owner_epoch <= 0 || key.owner_token.empty() ||
      expected_prior_next_offset < 0 ||
      processed_next_offset <= expected_prior_next_offset ||
      processed_next_offset <= 0 || trade.symbol.empty() ||
      trade.event_id.empty() || source_offset < 0 ||
      processed_next_offset != source_offset + 1 ||
      semantic_payload_sha256.size() != 64U ||
      semantic_payload_sha256 != market::semantic_trade_sha256(trade))
    throw std::invalid_argument(
        "invalid duplicate occurrence checkpoint transition");
  const auto lease = impl_->acquire();
  Result begin(execute_query(lease.connection, "BEGIN"));
  require_result(begin.get());
  try {
    const std::string partition = std::to_string(key.partition),
                      epoch = std::to_string(key.owner_epoch),
                      version = std::to_string(key.checkpoint_version),
                      next = std::to_string(processed_next_offset),
                      prior = std::to_string(expected_prior_next_offset);
    const std::string digest(semantic_payload_sha256);
    const char *checkpoint_values[] = {key.stream_id.c_str(),
                                       key.consumer_group.c_str(),
                                       key.input_topic.c_str(),
                                       partition.c_str(),
                                       key.owner_token.c_str(),
                                       epoch.c_str(),
                                       version.c_str(),
                                       key.config_fingerprint.c_str(),
                                       next.c_str(),
                                       prior.c_str()};
    Result advanced(execute_query_params(
        lease.connection,
        "UPDATE market_aggregation_checkpoints SET "
        "processed_next_offset=$9::bigint,updated_at=NOW() "
        "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND "
        "partition_id=$4::integer "
        "AND owner_token=$5 AND owner_epoch=$6::bigint AND "
        "checkpoint_version=$7::integer "
        "AND config_fingerprint=$8 AND processed_next_offset=$10::bigint "
        "RETURNING processed_next_offset",
        10, nullptr, checkpoint_values, nullptr, nullptr, 0));
    require_result(advanced.get(), PGRES_TUPLES_OK);
    if (PQntuples(advanced.get()) != 1)
      throw std::runtime_error(
          "duplicate checkpoint update was fenced or regressed");
    const char *identity_values[] = {
        key.stream_id.c_str(),   key.consumer_group.c_str(),
        key.input_topic.c_str(), trade.event_id.c_str(),
        trade.symbol.c_str(),    digest.c_str()};
    Result identity(execute_query_params(
        lease.connection,
        "SELECT occurrence_id FROM market_aggregation_identity_ledger WHERE "
        "stream_id=$1 AND consumer_group=$2 "
        "AND input_topic=$3 AND occurrence_id=$4 AND symbol=$5 AND "
        "payload_sha256=$6 FOR UPDATE",
        6, nullptr, identity_values, nullptr, nullptr, 0));
    require_result(identity.get(), PGRES_TUPLES_OK);
    if (PQntuples(identity.get()) != 1)
      throw std::runtime_error("duplicate source record has no matching "
                               "durable occurrence identity");
    const auto source_offset_text = std::to_string(source_offset);
    const char *admission_values[] = {
        key.stream_id.c_str(),
        key.consumer_group.c_str(),
        key.input_topic.c_str(),
        partition.c_str(),
        source_offset_text.c_str(),
        trade.event_id.c_str(),
        "exact_duplicate",
        "captured occurrence already admitted at an earlier source offset"};
    Result admission(execute_query_params(
        lease.connection,
        "INSERT INTO "
        "market_aggregation_admission_dispositions(stream_id,consumer_group,"
        "input_topic,source_partition,source_offset,occurrence_id,disposition,"
        "reason) "
        "VALUES($1,$2,$3,$4::integer,$5::bigint,$6,$7,$8) ON "
        "CONFLICT(stream_id,consumer_group,input_topic,source_partition,source_"
        "offset) "
        "DO UPDATE SET "
        "source_offset=market_aggregation_admission_dispositions.source_offset "
        "WHERE "
        "market_aggregation_admission_dispositions.occurrence_id=EXCLUDED."
        "occurrence_id "
        "AND "
        "market_aggregation_admission_dispositions.disposition=EXCLUDED."
        "disposition AND "
        "market_aggregation_admission_dispositions.reason=EXCLUDED.reason "
        "RETURNING source_offset",
        8, nullptr, admission_values, nullptr, nullptr, 0));
    require_result(admission.get(), PGRES_TUPLES_OK);
    if (PQntuples(admission.get()) != 1)
      throw std::runtime_error("duplicate admission disposition conflicts with "
                               "persisted input occurrence");
    Result commit(execute_query(lease.connection, "COMMIT"));
    require_result(commit.get());
  } catch (...) {
    Result rollback(execute_query(lease.connection, "ROLLBACK"));
    static_cast<void>(rollback);
    throw;
  }
}

std::vector<AggregationAdmission>
PostgresPool::aggregation_admissions(const AggregationCheckpointKey &key,
                                     const std::int64_t through_offset) const {
  if (through_offset < 0)
    throw std::invalid_argument("admission audit offset must be nonnegative");
  const auto lease = impl_->acquire();
  const std::string partition = std::to_string(key.partition),
                    through = std::to_string(through_offset);
  const char *values[] = {key.stream_id.c_str(), key.consumer_group.c_str(),
                          key.input_topic.c_str(), partition.c_str(),
                          through.c_str()};
  Result rows(execute_query_params(
      lease.connection,
      "SELECT source_offset,COALESCE(occurrence_id,''),disposition,reason FROM "
      "market_aggregation_admission_dispositions "
      "WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 AND "
      "source_partition=$4::integer AND source_offset<=$5::bigint "
      "ORDER BY source_offset",
      5, nullptr, values, nullptr, nullptr, 0));
  require_result(rows.get(), PGRES_TUPLES_OK);
  std::vector<AggregationAdmission> result;
  result.reserve(static_cast<std::size_t>(PQntuples(rows.get())));
  for (int row = 0; row < PQntuples(rows.get()); ++row) {
    const std::string_view kind(PQgetvalue(rows.get(), row, 2));
    const auto disposition =
        kind == "admitted_to_bar"    ? AdmissionDisposition::admitted_to_bar
        : kind == "late_side_output" ? AdmissionDisposition::late_side_output
        : kind == "exact_duplicate"  ? AdmissionDisposition::exact_duplicate
        : kind == "rejected_malformed"
            ? AdmissionDisposition::rejected_malformed
            : throw std::runtime_error(
                  "database returned an unknown admission disposition");
    result.push_back({std::stoll(PQgetvalue(rows.get(), row, 0)),
                      PQgetvalue(rows.get(), row, 1), disposition,
                      PQgetvalue(rows.get(), row, 3)});
  }
  return result;
}

std::vector<BarOutput>
PostgresPool::pending_bar_outputs(std::size_t limit) const {
  if (limit == 0 || limit > static_cast<std::size_t>(
                                std::numeric_limits<std::int64_t>::max())) {
    throw std::invalid_argument(
        "bar outbox batch size must be positive and bounded");
  }
  const auto lease = impl_->acquire();
  const std::string limit_value = std::to_string(limit);
  const char *values[] = {limit_value.c_str()};
  Result result(execute_query_params(
      lease.connection,
      "SELECT event_id,topic,message_key,encode(payload,'hex') FROM "
      "market_bar_outbox "
      "WHERE published_at IS NULL ORDER BY created_at,event_id LIMIT "
      "$1::bigint",
      1, nullptr, values, nullptr, nullptr, 0));
  require_result(result.get(), PGRES_TUPLES_OK);
  std::vector<BarOutput> outputs;
  outputs.reserve(static_cast<std::size_t>(PQntuples(result.get())));
  for (int row = 0; row < PQntuples(result.get()); ++row) {
    outputs.push_back({PQgetvalue(result.get(), row, 0),
                       PQgetvalue(result.get(), row, 1),
                       PQgetvalue(result.get(), row, 2),
                       hex_decode(PQgetvalue(result.get(), row, 3))});
  }
  return outputs;
}

void PostgresPool::mark_bar_outputs_published(const std::vector<std::string>& event_ids) {
    if (event_ids.empty()) return;
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN"));
    require_result(begin.get());
    try {
        for (const auto& event_id : event_ids) {
            const char* values[] = {event_id.c_str()};
            Result result(execute_query_params(lease.connection,
                "UPDATE market_bar_outbox SET published_at=NOW() WHERE event_id=$1 AND published_at IS NULL",
                1, nullptr, values, nullptr, nullptr, 0));
            require_result(result.get());
        }
        Result commit(execute_query(lease.connection, "COMMIT"));
        require_result(commit.get());
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK"));
        static_cast<void>(rollback);
        throw;
    }
}

void PostgresPool::mark_aggregation_outputs_published(
    const AggregationCheckpointKey& key, const std::vector<std::string>& event_ids) {
    if (event_ids.empty()) return;
    if (key.owner_epoch <= 0 || key.owner_token.empty())
        throw std::invalid_argument("aggregation output acknowledgement requires a live owner token");
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN")); require_result(begin.get());
    try {
        const std::string partition = std::to_string(key.partition);
        const std::string epoch = std::to_string(key.owner_epoch);
        const char* owner_values[] = {key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(),
            partition.c_str(), key.owner_token.c_str(), epoch.c_str(), key.config_fingerprint.c_str()};
        Result owner(execute_query_params(lease.connection,
            "SELECT 1 FROM market_aggregation_checkpoints WHERE stream_id=$1 AND consumer_group=$2 AND input_topic=$3 "
            "AND partition_id=$4::integer AND owner_token=$5 AND owner_epoch=$6::bigint AND config_fingerprint=$7 FOR UPDATE",
            7, nullptr, owner_values, nullptr, nullptr, 0));
        require_result(owner.get(), PGRES_TUPLES_OK);
        if (PQntuples(owner.get()) != 1) throw std::runtime_error("aggregation output mark rejected for stale partition owner");
        for (const auto& event_id : event_ids) {
            const char* values[] = {event_id.c_str(), key.stream_id.c_str(), key.consumer_group.c_str(),
                key.input_topic.c_str(), partition.c_str(), key.owner_token.c_str(), epoch.c_str(), key.config_fingerprint.c_str()};
            Result marked(execute_query_params(lease.connection,
                "UPDATE market_bar_outbox o SET published_at=NOW() FROM market_aggregation_output_links l "
                "JOIN market_aggregation_checkpoints c ON c.stream_id=l.stream_id AND c.consumer_group=l.consumer_group "
                "AND c.input_topic=l.input_topic AND c.partition_id=l.source_partition "
                "WHERE o.event_id=$1 AND l.output_event_id=o.event_id AND l.stream_id=$2 AND l.consumer_group=$3 "
                "AND l.input_topic=$4 AND l.source_partition=$5::integer AND l.owner_token=$6 AND l.owner_epoch=$7::bigint "
                "AND l.config_fingerprint=$8 AND c.owner_token=$6 AND c.owner_epoch=$7::bigint AND c.config_fingerprint=$8 "
                "AND o.published_at IS NULL RETURNING o.event_id",
                8, nullptr, values, nullptr, nullptr, 0));
            require_result(marked.get(), PGRES_TUPLES_OK);
            if (PQntuples(marked.get()) == 0) {
                const char* verified_values[] = {event_id.c_str(), key.stream_id.c_str(), key.consumer_group.c_str(),
                    key.input_topic.c_str(), partition.c_str(), key.owner_token.c_str(), epoch.c_str(), key.config_fingerprint.c_str()};
                Result verified(execute_query_params(lease.connection,
                    "SELECT 1 FROM market_bar_outbox o JOIN market_aggregation_output_links l ON l.output_event_id=o.event_id "
                    "WHERE o.event_id=$1 AND o.published_at IS NOT NULL AND l.stream_id=$2 AND l.consumer_group=$3 "
                    "AND l.input_topic=$4 AND l.source_partition=$5::integer AND l.owner_token=$6 AND l.owner_epoch=$7::bigint AND l.config_fingerprint=$8",
                    8, nullptr, verified_values, nullptr, nullptr, 0));
                require_result(verified.get(), PGRES_TUPLES_OK);
                if (PQntuples(verified.get()) != 1)
                    throw std::runtime_error("aggregation output was not linked to this owner or is not acknowledged");
            }
        }
        Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK")); static_cast<void>(rollback); throw;
    }
}

std::vector<AggregationOutput> PostgresPool::pending_aggregation_outputs(
    const AggregationCheckpointKey& key, const std::int64_t max_through_offset, const std::size_t limit) const {
    if (key.owner_epoch <= 0 || max_through_offset < 0 || limit == 0 ||
        limit > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()))
        throw std::invalid_argument("pending aggregation output query requires an owner and bounded limit");
    const auto lease = impl_->acquire();
    const std::string partition = std::to_string(key.partition);
    const std::string epoch = std::to_string(key.owner_epoch);
    const std::string limit_text = std::to_string(limit);
    const std::string through_text = std::to_string(max_through_offset);
    const char* values[] = {key.stream_id.c_str(), key.consumer_group.c_str(), key.input_topic.c_str(), partition.c_str(),
        key.owner_token.c_str(), epoch.c_str(), key.config_fingerprint.c_str(), through_text.c_str(), limit_text.c_str()};
    Result result(execute_query_params(lease.connection,
        "SELECT o.event_id,o.topic,o.message_key,encode(o.payload,'hex'),l.through_offset FROM market_bar_outbox o "
        "JOIN market_aggregation_output_links l ON l.output_event_id=o.event_id "
        "JOIN market_aggregation_checkpoints c ON c.stream_id=l.stream_id AND c.consumer_group=l.consumer_group "
        "AND c.input_topic=l.input_topic AND c.partition_id=l.source_partition "
        "WHERE o.published_at IS NULL AND l.stream_id=$1 AND l.consumer_group=$2 AND l.input_topic=$3 "
        "AND l.source_partition=$4::integer AND l.owner_token=$5 AND l.owner_epoch=$6::bigint "
        "AND l.config_fingerprint=$7 AND l.through_offset<=$8::bigint "
        "AND c.owner_token=$5 AND c.owner_epoch=$6::bigint AND c.config_fingerprint=$7 "
        "ORDER BY l.through_offset,o.event_id LIMIT $9::bigint",
        9, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::vector<AggregationOutput> outputs;
    outputs.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        outputs.push_back({BarOutput{PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1),
            PQgetvalue(result.get(), row, 2), hex_decode(PQgetvalue(result.get(), row, 3))},
            std::stoll(PQgetvalue(result.get(), row, 4))});
    }
    return outputs;
}

std::vector<ProcessedFeatureBarId> PostgresPool::feature_processed_bar_ids(
    std::string_view symbol, std::int64_t from_unix_ms) const {
    const auto lease = impl_->acquire();
    const std::string symbol_value(symbol);
    const std::string from = epoch_ms(from_unix_ms);
    const char* values[] = {symbol_value.c_str(), from.c_str()};
    Result result(execute_query_params(lease.connection,
        "SELECT event_id,(EXTRACT(EPOCH FROM event_time)*1000)::bigint FROM feature_engine_processed_bars "
        "WHERE symbol=$1 AND event_time >= to_timestamp($2::double precision/1000.0)",
        2, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::vector<ProcessedFeatureBarId> ids;
    ids.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        ids.push_back({PQgetvalue(result.get(), row, 0), std::stoll(PQgetvalue(result.get(), row, 1))});
    }
    return ids;
}

void PostgresPool::mark_feature_bars_processed(const std::vector<bar_aggregator::MarketBar>& bars) {
    if (bars.empty()) return;
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN"));
    require_result(begin.get());
    try {
        for (const auto& bar : bars) {
            const std::string event_time = epoch_ms(bar.bar_end.time_since_epoch().count());
            const char* values[] = {bar.event_id.c_str(), bar.symbol.c_str(), event_time.c_str()};
            Result inserted(execute_query_params(lease.connection,
                "INSERT INTO feature_engine_processed_bars(event_id,symbol,event_time) VALUES($1,$2,to_timestamp($3::double precision/1000.0)) ON CONFLICT(event_id) DO NOTHING",
                3, nullptr, values, nullptr, nullptr, 0));
            require_result(inserted.get());
        }
        Result commit(execute_query(lease.connection, "COMMIT"));
        require_result(commit.get());
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK"));
        static_cast<void>(rollback);
        throw;
    }
}

void PostgresPool::prune_feature_processed_bars(const std::size_t retention_days) {
    if (retention_days == 0U || retention_days > 3650U) {
        throw std::invalid_argument("feature processed-bar retention must be in [1,3650] days");
    }
    const auto lease = impl_->acquire();
    const std::string days = std::to_string(retention_days);
    const char* values[] = {days.c_str()};
    Result result(execute_query_params(lease.connection,
        "DELETE FROM feature_engine_processed_bars WHERE event_time < NOW() - ($1::integer * INTERVAL '1 day')",
        1, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get());
}

std::vector<EtfMetadata> PostgresPool::list_etfs() const {
    const auto lease = impl_->acquire();
    Result result(execute_query(lease.connection, "SELECT symbol,name,category,active FROM etf_metadata WHERE active ORDER BY category,symbol"));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::vector<EtfMetadata> output;
    for (int row = 0; row < PQntuples(result.get()); ++row) output.push_back({PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1), PQgetvalue(result.get(), row, 2), std::string(PQgetvalue(result.get(), row, 3)) == "t"});
    return output;
}

std::optional<bar_aggregator::MarketBar> PostgresPool::latest_bar(std::string_view symbol, std::string_view interval) const {
    const auto rows = bars(symbol, interval, std::nullopt, std::nullopt, 1);
    return rows.empty() ? std::nullopt : std::optional<bar_aggregator::MarketBar>(rows.front());
}

std::vector<bar_aggregator::MarketBar> PostgresPool::bars(std::string_view symbol, std::string_view interval,
    std::optional<std::chrono::sys_time<std::chrono::milliseconds>> from,
    std::optional<std::chrono::sys_time<std::chrono::milliseconds>> to, std::size_t limit) const {
    if (interval != "1m" && interval != "5m") throw std::invalid_argument("interval must be 1m or 5m");
    const auto lease = impl_->acquire();
    const std::string table = interval == "5m" ? "etf_bars_5m" : "etf_bars_1m";
    const std::string query =
        "SELECT bar_id,symbol,EXTRACT(EPOCH FROM bar_start)*1000,"
        "EXTRACT(EPOCH FROM bar_end)*1000,open,high,low,close,volume,trade_count,"
        "EXTRACT(EPOCH FROM first_trade_timestamp)*1000,"
        "EXTRACT(EPOCH FROM last_trade_timestamp)*1000 FROM " +
        table +
        " WHERE symbol=$1 AND ($2='' OR bar_start >= "
        "to_timestamp($2::double precision/1000.0)) AND ($3='' OR bar_end <= "
        "to_timestamp($3::double precision/1000.0)) ORDER BY bar_start DESC LIMIT $4";
    const std::string from_value = from ? std::to_string(from->time_since_epoch().count()) : "";
    const std::string to_value = to ? std::to_string(to->time_since_epoch().count()) : "";
    const std::string limit_value = std::to_string(limit);
    const std::string symbol_value(symbol);
    const char* values[] = {symbol_value.c_str(), from_value.c_str(), to_value.c_str(), limit_value.c_str()};
    Result result(execute_query_params(lease.connection, query.c_str(), 4, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::vector<bar_aggregator::MarketBar> output;
    for (int row = PQntuples(result.get()) - 1; row >= 0; --row) {
        const auto ms = [&](int column) { return time_ms(PQgetvalue(result.get(), row, column)); };
        output.push_back({PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1), std::string(interval),
            std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{ms(2)}},
            std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{ms(3)}},
            std::stod(PQgetvalue(result.get(), row, 4)), std::stod(PQgetvalue(result.get(), row, 5)), std::stod(PQgetvalue(result.get(), row, 6)), std::stod(PQgetvalue(result.get(), row, 7)), std::stod(PQgetvalue(result.get(), row, 8)), static_cast<std::uint64_t>(std::stoull(PQgetvalue(result.get(), row, 9))),
            std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{ms(10)}}, std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{ms(11)}}, true});
    }
    return output;
}

std::vector<DailyMarketBar> PostgresPool::daily_market_bars(
    std::string_view symbol, std::int64_t cutoff_unix_ms, std::size_t lookback_days) const {
    // Completed sessions come from the true end-of-day table so that the live
    // features are on the same scale as the training dataset.  Only the
    // still-open session is reconstructed from the intraday stream.  Both
    // branches respect the point-in-time cutoff: a daily bar is admitted only
    // once its 16:00 America/New_York close is at or before the cutoff, and
    // intraday bars only when bar_end is at or before the cutoff.
    const auto lease = impl_->acquire();
    const std::string symbol_value(symbol);
    const std::string cutoff = std::to_string(cutoff_unix_ms);
    const std::string lookback = std::to_string(lookback_days);
    const char* values[] = {symbol_value.c_str(), cutoff.c_str(), lookback.c_str()};

    constexpr std::string_view completed_query =
        "SELECT trading_date::text, close, volume FROM etf_bars_daily"
        " WHERE symbol=$1"
        "   AND trading_date <= (to_timestamp($2::double precision/1000.0)"
        "       AT TIME ZONE 'America/New_York')::date"
        "   AND trading_date >= (to_timestamp($2::double precision/1000.0)"
        "       AT TIME ZONE 'America/New_York')::date - $3::integer"
        " ORDER BY trading_date";
    Result completed_result(
        execute_query_params(lease.connection, completed_query.data(), 3, nullptr, values, nullptr, nullptr, 0));
    require_result(completed_result.get(), PGRES_TUPLES_OK);
    std::vector<DailyMarketBar> completed;
    completed.reserve(static_cast<std::size_t>(PQntuples(completed_result.get())));
    for (int row = 0; row < PQntuples(completed_result.get()); ++row) {
        completed.push_back({PQgetvalue(completed_result.get(), row, 0),
                             std::stod(PQgetvalue(completed_result.get(), row, 1)),
                             std::stod(PQgetvalue(completed_result.get(), row, 2))});
    }
    completed = filter_completed_sessions(std::move(completed), cutoff_unix_ms);

    constexpr std::string_view in_progress_query =
        "SELECT (bar_end AT TIME ZONE 'America/New_York')::date::text AS trading_date,"
        "       (array_agg(close ORDER BY bar_end DESC))[1] AS close,"
        "       SUM(volume) AS volume"
        " FROM etf_bars_5m"
        " WHERE symbol=$1"
        "   AND bar_end <= to_timestamp($2::double precision/1000.0)"
        "   AND (bar_end AT TIME ZONE 'America/New_York')::date ="
        "       (to_timestamp($2::double precision/1000.0) AT TIME ZONE 'America/New_York')::date"
        " GROUP BY 1";
    Result in_progress_result(
        execute_query_params(lease.connection, in_progress_query.data(), 2, nullptr, values, nullptr, nullptr, 0));
    require_result(in_progress_result.get(), PGRES_TUPLES_OK);
    std::vector<DailyMarketBar> in_progress;
    in_progress.reserve(static_cast<std::size_t>(PQntuples(in_progress_result.get())));
    for (int row = 0; row < PQntuples(in_progress_result.get()); ++row) {
        in_progress.push_back({PQgetvalue(in_progress_result.get(), row, 0),
                               std::stod(PQgetvalue(in_progress_result.get(), row, 1)),
                               std::stod(PQgetvalue(in_progress_result.get(), row, 2))});
    }

    return merge_daily_and_intraday(std::move(completed), in_progress);
}

std::size_t PostgresPool::upsert_daily_bars(const std::vector<DailyBarRecord>& bars, std::string_view source) {
    if (bars.empty()) return 0;
    const auto lease = impl_->acquire();
    const std::string source_value(source);
    Result begin(execute_query(lease.connection, "BEGIN"));
    require_result(begin.get());
    try {
        constexpr std::size_t batch_size = 500;
        for (std::size_t begin_index = 0; begin_index < bars.size(); begin_index += batch_size) {
            const auto end_index = std::min(begin_index + batch_size, bars.size());
            std::string query =
                "INSERT INTO etf_bars_daily(symbol,trading_date,open,high,low,close,volume,source) VALUES ";
            std::vector<std::string> owned_values;
            owned_values.reserve((end_index - begin_index) * 8);
            std::vector<const char*> values;
            values.reserve((end_index - begin_index) * 8);
            int parameter = 1;
            for (std::size_t index = begin_index; index < end_index; ++index) {
                const auto& bar = bars[index];
                const std::string open = std::to_string(bar.open), high = std::to_string(bar.high),
                                  low = std::to_string(bar.low), close = std::to_string(bar.close),
                                  volume = std::to_string(bar.volume);
                if (index != begin_index) query += ',';
                const auto symbol_parameter = parameter++;
                const auto date_parameter = parameter++;
                const auto open_parameter = parameter++;
                const auto high_parameter = parameter++;
                const auto low_parameter = parameter++;
                const auto close_parameter = parameter++;
                const auto volume_parameter = parameter++;
                const auto source_parameter = parameter++;
                query += "($" + std::to_string(symbol_parameter) + ",$" + std::to_string(date_parameter) +
                         "::date,$" + std::to_string(open_parameter) + ",$" + std::to_string(high_parameter) +
                         ",$" + std::to_string(low_parameter) + ",$" + std::to_string(close_parameter) + ",$" +
                         std::to_string(volume_parameter) + ",$" + std::to_string(source_parameter) + ")";
                owned_values.push_back(bar.symbol);
                owned_values.push_back(bar.trading_date);
                owned_values.push_back(open);
                owned_values.push_back(high);
                owned_values.push_back(low);
                owned_values.push_back(close);
                owned_values.push_back(volume);
                owned_values.push_back(source_value);
            }
            for (const auto& value : owned_values) values.push_back(value.c_str());
            query +=
                " ON CONFLICT(symbol,trading_date) DO UPDATE SET"
                " open=EXCLUDED.open,high=EXCLUDED.high,low=EXCLUDED.low,close=EXCLUDED.close,"
                " volume=EXCLUDED.volume,source=EXCLUDED.source,inserted_at=NOW()";
            Result result(execute_query_params(lease.connection, query.c_str(), static_cast<int>(values.size()), nullptr,
                                       values.data(), nullptr, nullptr, 0));
            require_result(result.get());
        }
        Result commit(execute_query(lease.connection, "COMMIT"));
        require_result(commit.get());
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK"));
        static_cast<void>(rollback);
        throw;
    }
    return bars.size();
}

StoredNewsArticle PostgresPool::persist_news_article(
    const NewsArticle& article, const std::string_view normalized_content_hash,
    const std::vector<std::string>& entities, const std::string_view provenance_json) {
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN")); require_result(begin.get());
    try {
    const std::string published = std::to_string(article.published_at.time_since_epoch().count());
    const std::string retrieved = std::to_string(article.retrieved_at.time_since_epoch().count());
    const std::string novelty = std::to_string(article.novelty_score);
    const std::string hash(normalized_content_hash), provenance(provenance_json);
    const char* values[] = {article.article_id.c_str(), article.canonical_url.c_str(), hash.c_str(), article.source_id.c_str(), article.headline.c_str(), article.body.c_str(), published.c_str(), retrieved.c_str(), novelty.c_str(), provenance.c_str()};
    // article_id hashes url+content, but canonical_url and normalized_content_hash
    // are unique on their own. Identical-content syndication can reuse the
    // existing row; a changed story at an existing URL must fail closed because
    // child NLP features are immutable evidence for the old body.
    Result result(execute_query_params(lease.connection,
        "WITH inserted AS (INSERT INTO news_articles(article_id,canonical_url,normalized_content_hash,source_id,headline,body,published_at,retrieved_at,novelty_score,provenance) VALUES($1,$2,$3,$4,$5,$6,to_timestamp($7::double precision/1000),to_timestamp($8::double precision/1000),$9,$10::jsonb) ON CONFLICT DO NOTHING RETURNING article_id) "
        "SELECT article_id FROM inserted UNION ALL "
        "(SELECT article_id FROM news_articles WHERE article_id=$1 OR canonical_url=$2 OR normalized_content_hash=$3 ORDER BY article_id=$1 DESC,canonical_url=$2 DESC,created_at LIMIT 1) LIMIT 1",
        10, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    // Empty only if a concurrent writer holds the conflicting row uncommitted.
    if (PQntuples(result.get()) != 1) throw std::runtime_error("Stored news article not found for " + article.article_id);
    const std::string stored_id = PQgetvalue(result.get(), 0, 0);
    const char* stored_values[] = {stored_id.c_str()};
    Result stored(execute_query_params(lease.connection,
        "SELECT article_id,canonical_url,normalized_content_hash,source_id,headline,body,"
        "(EXTRACT(EPOCH FROM published_at)*1000)::bigint::text,(EXTRACT(EPOCH FROM retrieved_at)*1000)::bigint::text,novelty_score "
        "FROM news_articles WHERE article_id=$1 FOR SHARE",
        1, nullptr, stored_values, nullptr, nullptr, 0));
    require_result(stored.get(), PGRES_TUPLES_OK);
    if (PQntuples(stored.get()) != 1) throw std::runtime_error("Stored news article disappeared: " + stored_id);
    if (std::string_view(PQgetvalue(stored.get(), 0, 2)) != normalized_content_hash) {
        throw NewsArticleRevised("canonical news URL was revised with different content; refusing to overwrite immutable FinBERT evidence");
    }
    for (const auto& entity : entities) {
        const auto [type, entity_id] = news_entity_identity(entity);
        const char* entity_values[] = {stored_id.c_str(), type.c_str(), entity_id.c_str()};
        Result entity_result(execute_query_params(lease.connection,
            "INSERT INTO news_article_entities(article_id,entity_type,entity_id) VALUES($1,$2,$3) ON CONFLICT DO NOTHING",
            3, nullptr, entity_values, nullptr, nullptr, 0));
        require_result(entity_result.get());
    }
    Result entity_result(execute_query_params(lease.connection,
        "SELECT CASE entity_type WHEN 'company' THEN 'company:'||entity_id WHEN 'sector' THEN 'sector:'||entity_id "
        "WHEN 'macro' THEN 'macro:'||entity_id ELSE entity_id END FROM news_article_entities "
        "WHERE article_id=$1 ORDER BY entity_type,entity_id",
        1, nullptr, stored_values, nullptr, nullptr, 0));
    require_result(entity_result.get(), PGRES_TUPLES_OK);
    std::vector<std::string> stored_entities;
    stored_entities.reserve(static_cast<std::size_t>(PQntuples(entity_result.get())));
    for (int row = 0; row < PQntuples(entity_result.get()); ++row)
        stored_entities.emplace_back(PQgetvalue(entity_result.get(), row, 0));
    NewsArticle canonical{
        PQgetvalue(stored.get(), 0, 0), PQgetvalue(stored.get(), 0, 1), PQgetvalue(stored.get(), 0, 3),
        PQgetvalue(stored.get(), 0, 4), PQgetvalue(stored.get(), 0, 5),
        parse_timestamp_ms(PQgetvalue(stored.get(), 0, 6)), parse_timestamp_ms(PQgetvalue(stored.get(), 0, 7)),
        std::stod(PQgetvalue(stored.get(), 0, 8)), 0.0, 0.0, 0.0, 0.0, std::move(stored_entities)};
    const std::string stored_hash = PQgetvalue(stored.get(), 0, 2);
    Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
    return {std::move(canonical), stored_hash};
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK")); static_cast<void>(rollback); throw;
    }
}

void PostgresPool::persist_news_entities(std::string_view article_id, const std::vector<std::string>& entities) {
    const auto lease = impl_->acquire();
    const std::string article(article_id);
    for (const auto& entity : entities) {
        const auto [type, entity_id] = news_entity_identity(entity);
        const char* values[] = {article.c_str(), type.c_str(), entity_id.c_str()};
        Result result(execute_query_params(lease.connection, "INSERT INTO news_article_entities(article_id,entity_type,entity_id) VALUES($1,$2,$3) ON CONFLICT DO NOTHING", 3, nullptr, values, nullptr, nullptr, 0));
        require_result(result.get());
    }
}

void PostgresPool::persist_news_features(std::string_view article_id, std::string_view model_version,
                                         std::string_view tokenizer_version, double positive_probability,
                                         double neutral_probability, double negative_probability, double sentiment_score,
                                         std::string_view embedding_json, std::string_view feature_schema_hash,
                                         double inference_latency_ms) {
    const auto lease = impl_->acquire();
    const std::string positive = std::to_string(positive_probability), neutral = std::to_string(neutral_probability), negative = std::to_string(negative_probability), sentiment = std::to_string(sentiment_score), latency = std::to_string(inference_latency_ms);
    const std::string article(article_id), model(model_version), tokenizer(tokenizer_version), embedding(embedding_json), schema(feature_schema_hash);
    const char* values[] = {article.c_str(), model.c_str(), tokenizer.c_str(), positive.c_str(), neutral.c_str(), negative.c_str(), sentiment.c_str(), embedding.c_str(), schema.c_str(), latency.c_str()};
    Result result(execute_query_params(lease.connection, "INSERT INTO news_nlp_features(article_id,model_version,tokenizer_version,positive_probability,neutral_probability,negative_probability,sentiment_score,pooled_embedding,feature_schema_hash,inference_latency_ms) VALUES($1,$2,$3,$4,$5,$6,$7,$8::jsonb,$9,$10) ON CONFLICT(article_id) DO UPDATE SET model_version=EXCLUDED.model_version,tokenizer_version=EXCLUDED.tokenizer_version,positive_probability=EXCLUDED.positive_probability,neutral_probability=EXCLUDED.neutral_probability,negative_probability=EXCLUDED.negative_probability,sentiment_score=EXCLUDED.sentiment_score,pooled_embedding=EXCLUDED.pooled_embedding,feature_schema_hash=EXCLUDED.feature_schema_hash,inference_latency_ms=EXCLUDED.inference_latency_ms", 10, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get());
}

std::vector<StoredNewsEnrichment> PostgresPool::news_enrichment_history(
    std::string_view symbol, const std::int64_t window_start_unix_ms,
    const std::int64_t cutoff_unix_ms, const std::size_t maximum_records,
    const std::size_t maximum_payload_bytes) const {
    if (symbol.empty() || window_start_unix_ms < 0 || cutoff_unix_ms < window_start_unix_ms ||
        maximum_records == 0U || maximum_records >= static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) ||
        maximum_payload_bytes == 0U || maximum_payload_bytes > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument("news recovery requires a symbol and an ordered nonnegative time window");
    }
    const auto lease = impl_->acquire();
    Result begin(execute_query(lease.connection, "BEGIN ISOLATION LEVEL REPEATABLE READ")); require_result(begin.get());
    try {
    const std::string symbol_value(symbol);
    const auto window_start = epoch_ms(window_start_unix_ms);
    const auto cutoff = epoch_ms(cutoff_unix_ms);
    const char* values[] = {symbol_value.c_str(), window_start.c_str(), cutoff.c_str()};
    Result bounds(execute_query_params(lease.connection,
        "SELECT COUNT(*),COALESCE(SUM(octet_length(a.article_id)+octet_length(a.canonical_url)+"
        "octet_length(a.normalized_content_hash)+octet_length(a.source_id)+octet_length(a.headline)+"
        "octet_length(a.body)+octet_length(n.model_version)+octet_length(n.tokenizer_version)+"
        "octet_length(n.feature_schema_hash)+octet_length((EXTRACT(EPOCH FROM a.published_at)*1000)::bigint::text)+"
        "octet_length((EXTRACT(EPOCH FROM a.retrieved_at)*1000)::bigint::text)+"
        "octet_length(a.novelty_score::text)+octet_length(n.positive_probability::text)+"
        "octet_length(n.neutral_probability::text)+octet_length(n.negative_probability::text)+"
        "octet_length(n.sentiment_score::text)+"
        "octet_length(COALESCE((SELECT string_agg(CASE e.entity_type WHEN 'company' THEN 'company:'||e.entity_id "
        "WHEN 'sector' THEN 'sector:'||e.entity_id WHEN 'macro' THEN 'macro:'||e.entity_id ELSE e.entity_id END,chr(31) "
        "ORDER BY e.entity_type,e.entity_id) FROM news_article_entities e WHERE e.article_id=a.article_id),''))+"
        "octet_length(COALESCE((SELECT string_agg(embedding.value,chr(31) ORDER BY embedding.ordinality) "
        "FROM jsonb_array_elements_text(n.pooled_embedding) WITH ORDINALITY AS embedding(value,ordinality) "
        "WHERE embedding.ordinality<=8),''))),0) "
        "FROM news_articles a JOIN news_nlp_features n ON n.article_id=a.article_id "
        "WHERE EXISTS(SELECT 1 FROM news_article_entities target WHERE target.article_id=a.article_id "
        "AND target.entity_type='etf' AND target.entity_id=$1) "
        "AND a.published_at>=to_timestamp($2::double precision/1000) "
        "AND a.published_at<=to_timestamp($3::double precision/1000)",
        3, nullptr, values, nullptr, nullptr, 0));
    require_result(bounds.get(), PGRES_TUPLES_OK);
    if (std::stoull(PQgetvalue(bounds.get(), 0, 0)) > maximum_records ||
        std::stoull(PQgetvalue(bounds.get(), 0, 1)) > maximum_payload_bytes) {
        throw std::runtime_error("news enrichment recovery exceeds configured record or payload byte bounds");
    }
    const auto query_limit = std::to_string(maximum_records + 1U);
    const char* bounded_values[] = {symbol_value.c_str(), window_start.c_str(), cutoff.c_str(), query_limit.c_str()};
    Result result(execute_query_params(lease.connection,
        "SELECT a.article_id,a.canonical_url,a.normalized_content_hash,a.source_id,a.headline,a.body,"
        "EXTRACT(EPOCH FROM a.published_at)*1000,EXTRACT(EPOCH FROM a.retrieved_at)*1000,a.novelty_score,"
        "n.model_version,n.tokenizer_version,n.feature_schema_hash,n.positive_probability,n.neutral_probability,n.negative_probability,n.sentiment_score,"
        "COALESCE((SELECT string_agg(CASE e.entity_type WHEN 'company' THEN 'company:'||e.entity_id "
        "WHEN 'sector' THEN 'sector:'||e.entity_id WHEN 'macro' THEN 'macro:'||e.entity_id ELSE e.entity_id END,chr(31) "
        "ORDER BY e.entity_type,e.entity_id) FROM news_article_entities e WHERE e.article_id=a.article_id),''),"
        "COALESCE((SELECT string_agg(embedding.value,chr(31) ORDER BY embedding.ordinality) "
        "FROM jsonb_array_elements_text(n.pooled_embedding) WITH ORDINALITY AS embedding(value,ordinality) "
        "WHERE embedding.ordinality<=8),'') "
        "FROM news_articles a JOIN news_nlp_features n ON n.article_id=a.article_id "
        "WHERE EXISTS (SELECT 1 FROM news_article_entities target WHERE target.article_id=a.article_id "
        "AND target.entity_type='etf' AND target.entity_id=$1) "
        "AND a.published_at>=to_timestamp($2::double precision/1000) "
        "AND a.published_at<=to_timestamp($3::double precision/1000) "
        "ORDER BY a.published_at,a.article_id LIMIT $4::bigint",
        4, nullptr, bounded_values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    if (static_cast<std::size_t>(PQntuples(result.get())) > maximum_records)
        throw std::runtime_error("news enrichment recovery row count changed beyond its bounded snapshot");
    std::vector<StoredNewsEnrichment> output;
    output.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        NewsArticle article{
            PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1), PQgetvalue(result.get(), row, 3),
            PQgetvalue(result.get(), row, 4), PQgetvalue(result.get(), row, 5),
            parse_timestamp_ms(PQgetvalue(result.get(), row, 6)),
            parse_timestamp_ms(PQgetvalue(result.get(), row, 7)),
            std::stod(PQgetvalue(result.get(), row, 8)),
            std::stod(PQgetvalue(result.get(), row, 12)),
            std::stod(PQgetvalue(result.get(), row, 13)),
            std::stod(PQgetvalue(result.get(), row, 14)),
            std::stod(PQgetvalue(result.get(), row, 15)),
            split_entity_list(PQgetvalue(result.get(), row, 16))};
        output.push_back({std::move(article), PQgetvalue(result.get(), row, 2), PQgetvalue(result.get(), row, 9),
                          PQgetvalue(result.get(), row, 10), PQgetvalue(result.get(), row, 11),
                          split_double_list(PQgetvalue(result.get(), row, 17))});
    }
    Result commit(execute_query(lease.connection, "COMMIT")); require_result(commit.get());
    return output;
    } catch (...) {
        Result rollback(execute_query(lease.connection, "ROLLBACK")); static_cast<void>(rollback); throw;
    }
}

std::vector<NewsArticle> PostgresPool::news_articles_at_cutoff(
    std::string_view symbol, const std::int64_t window_start_unix_ms,
    const std::int64_t cutoff_unix_ms, const std::size_t limit) const {
    if (symbol.empty() || window_start_unix_ms < 0 || cutoff_unix_ms < window_start_unix_ms ||
        limit == 0 || limit > 1000) {
        throw std::invalid_argument("news citation query requires a symbol, ordered window, and limit from 1 to 1000");
    }
    const auto lease = impl_->acquire();
    const std::string symbol_value(symbol), window_start = epoch_ms(window_start_unix_ms),
        cutoff = epoch_ms(cutoff_unix_ms), limit_value = std::to_string(limit);
    const char* values[] = {symbol_value.c_str(), window_start.c_str(), cutoff.c_str(), limit_value.c_str()};
    Result result(execute_query_params(
        lease.connection,
        "SELECT a.article_id,a.canonical_url,a.source_id,a.headline,a.body,"
        "EXTRACT(EPOCH FROM a.published_at)*1000,EXTRACT(EPOCH FROM a.retrieved_at)*1000,a.novelty_score,"
        "n.positive_probability,n.neutral_probability,n.negative_probability,n.sentiment_score,"
        "COALESCE((SELECT string_agg('company:'||e.entity_id,chr(31) ORDER BY e.entity_id) "
        "FROM news_article_entities e WHERE e.article_id=a.article_id AND e.entity_type='company'),'') "
        "FROM news_articles a JOIN news_nlp_features n ON n.article_id=a.article_id "
        "WHERE EXISTS (SELECT 1 FROM news_article_entities target WHERE target.article_id=a.article_id "
        "AND target.entity_type='etf' AND target.entity_id=$1) "
        "AND a.published_at>=to_timestamp($2::double precision/1000) "
        "AND a.published_at<=to_timestamp($3::double precision/1000) "
        "ORDER BY a.published_at DESC,a.article_id LIMIT $4::integer",
        4, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    std::vector<NewsArticle> output;
    output.reserve(static_cast<std::size_t>(PQntuples(result.get())));
    for (int row = 0; row < PQntuples(result.get()); ++row) {
        output.push_back({PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1),
                          PQgetvalue(result.get(), row, 2), PQgetvalue(result.get(), row, 3),
                          PQgetvalue(result.get(), row, 4), parse_timestamp_ms(PQgetvalue(result.get(), row, 5)),
                          parse_timestamp_ms(PQgetvalue(result.get(), row, 6)), std::stod(PQgetvalue(result.get(), row, 7)),
                          std::stod(PQgetvalue(result.get(), row, 8)), std::stod(PQgetvalue(result.get(), row, 9)),
                          std::stod(PQgetvalue(result.get(), row, 10)), std::stod(PQgetvalue(result.get(), row, 11)),
                          split_entity_list(PQgetvalue(result.get(), row, 12))});
    }
    return output;
}

void PostgresPool::persist_daily_news_features(std::string_view symbol, std::string_view trading_date,
                                               std::string_view cutoff_timestamp, std::string_view latest_article_timestamp,
                                               std::string_view feature_schema_hash, std::string_view features_json,
                                               int article_count, std::string_view coverage_status,
                                               std::string_view missing_warnings_json) {
    const auto lease = impl_->acquire();
    const std::string symbol_value(symbol), date_value(trading_date), cutoff(cutoff_timestamp), latest(latest_article_timestamp), schema(feature_schema_hash), features(features_json), count = std::to_string(article_count), status(coverage_status), warnings(missing_warnings_json);
    const char* values[] = {symbol_value.c_str(), date_value.c_str(), cutoff.c_str(), latest.c_str(), schema.c_str(), features.c_str(), count.c_str(), status.c_str(), warnings.c_str()};
    Result result(execute_query_params(lease.connection, "INSERT INTO etf_daily_news_features(symbol,trading_date,cutoff_timestamp,latest_eligible_article_at,feature_schema_hash,features,article_count,coverage_status,missing_source_warnings) VALUES($1,$2::date,$3::timestamptz,NULLIF($4,'')::timestamptz,$5,$6::jsonb,$7,$8,$9::jsonb) ON CONFLICT(symbol,trading_date) DO UPDATE SET cutoff_timestamp=EXCLUDED.cutoff_timestamp,latest_eligible_article_at=EXCLUDED.latest_eligible_article_at,feature_schema_hash=EXCLUDED.feature_schema_hash,features=EXCLUDED.features,article_count=EXCLUDED.article_count,coverage_status=EXCLUDED.coverage_status,missing_source_warnings=EXCLUDED.missing_source_warnings", 9, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get());
}

void PostgresPool::persist_research_signal(std::string_view source_event_id, std::string_view symbol,
                                           std::string_view trading_date, std::string_view run_kind,
                                           std::string_view cutoff_timestamp, std::string_view window_start_timestamp,
                                           std::string_view coverage_status, const int article_count,
                                           const bool model_validated, std::string_view feature_schema_hash,
                                           std::string_view document_json) {
    if (source_event_id.empty() || symbol.empty() || trading_date.empty() || article_count < 0 ||
        document_json.empty()) {
        throw std::invalid_argument("research signal persistence requires event, symbol, date, count, and document");
    }
    const auto lease = impl_->acquire();
    const std::string event_id(source_event_id), symbol_value(symbol), date_value(trading_date),
        run_kind_value(run_kind), cutoff(cutoff_timestamp), window_start(window_start_timestamp),
        coverage(coverage_status), count = std::to_string(article_count),
        validated = model_validated ? "true" : "false", schema(feature_schema_hash), document(document_json);
    const char* values[] = {event_id.c_str(), symbol_value.c_str(), date_value.c_str(), run_kind_value.c_str(),
                            cutoff.c_str(), window_start.c_str(), coverage.c_str(), count.c_str(),
                            validated.c_str(), schema.c_str(), document.c_str()};
    Result result(execute_query_params(
        lease.connection,
        "INSERT INTO research_signals(source_event_id,symbol,trading_date,run_kind,cutoff_timestamp,"
        "window_start_timestamp,coverage_status,article_count,model_validated,feature_schema_hash,document) "
        "VALUES($1,$2,$3::date,$4,$5::timestamptz,$6::timestamptz,$7,$8,$9::boolean,$10,$11::jsonb) "
        "ON CONFLICT(source_event_id) WHERE source_event_id IS NOT NULL DO UPDATE SET "
        "run_kind=EXCLUDED.run_kind,cutoff_timestamp=EXCLUDED.cutoff_timestamp,"
        "window_start_timestamp=EXCLUDED.window_start_timestamp,coverage_status=EXCLUDED.coverage_status,"
        "article_count=EXCLUDED.article_count,model_validated=EXCLUDED.model_validated,"
        "feature_schema_hash=EXCLUDED.feature_schema_hash,document=EXCLUDED.document",
        11, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get());
}

NewsFeatureSnapshot PostgresPool::news_snapshot(std::string_view symbol, std::string_view trading_date,
                                                std::size_t article_limit,
                                                const bool latest_on_or_before) const {
    const auto lease = impl_->acquire();
    NewsFeatureSnapshot output;
    output.symbol = symbol; output.trading_date = trading_date;
    const std::string symbol_value(symbol), date_value(trading_date), limit = std::to_string(article_limit);
    const char* daily_values[] = {symbol_value.c_str(), date_value.c_str()};
    const char* exact_daily_query = "SELECT trading_date::text,cutoff_timestamp::text,COALESCE(latest_eligible_article_at::text,''),feature_schema_hash,features::text,coverage_status,missing_source_warnings::text FROM etf_daily_news_features WHERE symbol=$1 AND trading_date=$2::date";
    const char* latest_daily_query = "SELECT trading_date::text,cutoff_timestamp::text,COALESCE(latest_eligible_article_at::text,''),feature_schema_hash,features::text,coverage_status,missing_source_warnings::text FROM etf_daily_news_features WHERE symbol=$1 AND trading_date<=$2::date ORDER BY trading_date DESC LIMIT 1";
    Result daily(execute_query_params(lease.connection,
        latest_on_or_before ? latest_daily_query : exact_daily_query,
        2, nullptr, daily_values, nullptr, nullptr, 0));
    require_result(daily.get(), PGRES_TUPLES_OK);
    if (PQntuples(daily.get()) == 0) return output;
    output.trading_date = PQgetvalue(daily.get(), 0, 0);
    output.cutoff_timestamp = PQgetvalue(daily.get(), 0, 1); output.latest_eligible_article_at = PQgetvalue(daily.get(), 0, 2); output.feature_schema_hash = PQgetvalue(daily.get(), 0, 3); output.features_json = PQgetvalue(daily.get(), 0, 4); output.coverage_status = PQgetvalue(daily.get(), 0, 5); output.missing_source_warnings_json = PQgetvalue(daily.get(), 0, 6);
    const char* article_values[] = {symbol_value.c_str(), output.trading_date.c_str(), limit.c_str()};
    Result articles(execute_query_params(lease.connection, "SELECT a.article_id,a.canonical_url,a.source_id,a.headline,a.body,EXTRACT(EPOCH FROM a.published_at)*1000,EXTRACT(EPOCH FROM a.retrieved_at)*1000,a.novelty_score,COALESCE(n.positive_probability,0),COALESCE(n.neutral_probability,0),COALESCE(n.negative_probability,0),COALESCE(n.sentiment_score,0),COALESCE((SELECT string_agg(e.entity_id,chr(31)) FROM news_article_entities e WHERE e.article_id=a.article_id AND e.entity_type='company'),'') FROM news_articles a LEFT JOIN news_nlp_features n ON n.article_id=a.article_id WHERE EXISTS (SELECT 1 FROM news_article_entities e WHERE e.article_id=a.article_id AND e.entity_type='etf' AND e.entity_id=$1) AND a.published_at >= ($2::date::timestamp AT TIME ZONE 'America/New_York') AND a.published_at <= (SELECT cutoff_timestamp FROM etf_daily_news_features WHERE symbol=$1 AND trading_date=$2::date) ORDER BY a.published_at DESC,a.article_id LIMIT $3", 3, nullptr, article_values, nullptr, nullptr, 0));
    // Query errors must never look like a successfully retrieved empty news day.
    require_result(articles.get(), PGRES_TUPLES_OK);
    {
        for (int row = 0; row < PQntuples(articles.get()); ++row) {
            NewsArticle article{PQgetvalue(articles.get(), row, 0), PQgetvalue(articles.get(), row, 1), PQgetvalue(articles.get(), row, 2), PQgetvalue(articles.get(), row, 3), PQgetvalue(articles.get(), row, 4), parse_timestamp_ms(PQgetvalue(articles.get(), row, 5)), parse_timestamp_ms(PQgetvalue(articles.get(), row, 6)), std::stod(PQgetvalue(articles.get(), row, 7)), std::stod(PQgetvalue(articles.get(), row, 8)), std::stod(PQgetvalue(articles.get(), row, 9)), std::stod(PQgetvalue(articles.get(), row, 10)), std::stod(PQgetvalue(articles.get(), row, 11)), split_entity_list(PQgetvalue(articles.get(), row, 12))};
            output.articles.push_back(std::move(article));
        }
    }
    return output;
}

std::optional<StoredResearchSignal> PostgresPool::research_signal(
    std::string_view symbol, std::string_view trading_date,
    const bool latest_on_or_before) const {
    const auto lease = impl_->acquire();
    const std::string symbol_value(symbol), date_value(trading_date);
    const char* values[] = {symbol_value.c_str(), date_value.c_str()};
    constexpr char exact_query[] =
        "SELECT source_event_id,symbol,trading_date::text,generated_at::text,run_kind,"
        "cutoff_timestamp::text,coverage_status,article_count,model_validated,feature_schema_hash,document::text "
        "FROM research_signals WHERE symbol=$1 AND trading_date=$2::date AND source_event_id IS NOT NULL "
        "ORDER BY cutoff_timestamp DESC,generated_at DESC LIMIT 1";
    constexpr char latest_query[] =
        "SELECT source_event_id,symbol,trading_date::text,generated_at::text,run_kind,"
        "cutoff_timestamp::text,coverage_status,article_count,model_validated,feature_schema_hash,document::text "
        "FROM research_signals WHERE symbol=$1 AND trading_date<=$2::date AND source_event_id IS NOT NULL "
        "ORDER BY trading_date DESC,cutoff_timestamp DESC,generated_at DESC LIMIT 1";
    Result result(execute_query_params(lease.connection,
        latest_on_or_before ? latest_query : exact_query,
        2, nullptr, values, nullptr, nullptr, 0));
    require_result(result.get(), PGRES_TUPLES_OK);
    if (PQntuples(result.get()) == 0) return std::nullopt;
    return StoredResearchSignal{
        PQgetvalue(result.get(), 0, 0), PQgetvalue(result.get(), 0, 1), PQgetvalue(result.get(), 0, 2),
        PQgetvalue(result.get(), 0, 3), PQgetvalue(result.get(), 0, 4), PQgetvalue(result.get(), 0, 5),
        PQgetvalue(result.get(), 0, 6), std::stoi(PQgetvalue(result.get(), 0, 7)),
        PQgetvalue(result.get(), 0, 8) == std::string{"t"}, PQgetvalue(result.get(), 0, 9),
        PQgetvalue(result.get(), 0, 10)};
}

DatabaseConfig database_config_from_environment() {
    DatabaseConfig config;
    config.connection_string = env_value("DATABASE_URL");
    if (config.connection_string.empty()) {
        config.connection_string =
            "host=" + env_value("POSTGRES_HOST", "localhost") +
            " port=" + env_value("POSTGRES_PORT", "5432") +
            " dbname=" + env_value("POSTGRES_DB", "market_data") +
            " user=" + env_value("POSTGRES_USER", "market_app") +
            " password=" + env_value("POSTGRES_PASSWORD") +
            " sslmode=" + env_value("POSTGRES_SSLMODE", "prefer");
    }
    if (const auto value = env_value("POSTGRES_POOL_SIZE"); !value.empty()) config.pool_size = static_cast<std::size_t>(std::stoul(value));
    const auto sync = env_value("ARRAKIS_PG_SYNCHRONOUS_COMMIT", "on");
    const auto delay = env_value("ARRAKIS_PG_COMMIT_DELAY_US");
    const auto siblings = env_value("ARRAKIS_PG_COMMIT_SIBLINGS");
    const auto options = parse_durability_session_options(
        sync, delay.empty() ? std::nullopt : std::optional<std::string_view>{delay},
        siblings.empty() ? std::nullopt : std::optional<std::string_view>{siblings});
    config.synchronous_commit = std::string(options.synchronous_commit);
    config.commit_delay_us = options.commit_delay_us;
    config.commit_siblings = options.commit_siblings;
    return config;
}

}  // namespace arrakis::database
