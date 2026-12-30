#include "arrakis/market/finnhub_message.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/market/trade_silence.hpp"
#include "arrakis/news/market_window.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/runtime/config.hpp"
#include "arrakis/runtime/metrics.hpp"
#include "arrakis/market/trade_spool.hpp"
#include "arrakis/capture/capture_recorder.hpp"
#include "arrakis/capture/bounded_async.hpp"
#include "arrakis/observability/stage_trace.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/json.hpp>
#include <openssl/err.h>
#include <openssl/ssl.h>

#include <charconv>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <random>
#include <atomic>
#include <unordered_set>
#include <limits>

namespace { 
volatile std::sig_atomic_t g_running = 1;
constexpr std::chrono::milliseconds kLiveReadTimeout{180'000};
constexpr std::chrono::seconds kStableConnection{60};
// 18 liquid ETFs never pause this long while the market is open.
constexpr std::chrono::seconds kTradeSilenceLimit{180};
void stop_signal(int) { g_running = 0; } }

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using arrakis::capture::run_bounded_async;

namespace {

struct Options {
    std::vector<std::string> symbols;
    std::size_t max_events{};
    std::uint64_t fixture_rate{};
    std::string fixture_path;
    std::string capture_path;
    std::size_t capture_max_records{};
    std::size_t capture_max_bytes{};
    std::size_t capture_max_seconds{};
    std::size_t capture_idle_seconds{};
    bool capture_records_set{};
    bool capture_bytes_set{};
    bool capture_seconds_set{};
    bool capture_idle_set{};
};

class KafkaReconnect final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

[[nodiscard]] std::string environment_or(const char* name, std::string fallback) {
    const char* value = std::getenv(name);
    return value == nullptr || std::string_view(value).empty() ? std::move(fallback) : value;
}

[[nodiscard]] std::uint64_t parse_u64_environment(const char* name, std::uint64_t fallback) {
    const char* value = std::getenv(name);
    if (value == nullptr || std::string_view(value).empty()) return fallback;
    std::uint64_t result{};
    const std::string_view text(value);
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
    if (error != std::errc{} || end != text.data() + text.size() || result == 0) {
        throw std::runtime_error(std::string(name) + " must be a positive integer");
    }
    return result;
}

void wait_for_test_spool_ack_failpoint(const std::uint64_t last_sequence) {
#if defined(ARRAKIS_TEST_FAILPOINTS)
    const char* enabled = std::getenv("ARRAKIS_TEST_FAILPOINT_AFTER_KAFKA_FLUSH_BEFORE_SPOOL_ACK");
    if (enabled == nullptr || std::string_view(enabled) != "1") return;

    const char* sequence_value = std::getenv("ARRAKIS_TEST_FAILPOINT_SPOOL_SEQUENCE");
    if (sequence_value == nullptr || *sequence_value == '\0')
        throw std::runtime_error("test spool-ack failpoint requires ARRAKIS_TEST_FAILPOINT_SPOOL_SEQUENCE");
    std::uint64_t target_sequence{};
    const std::string_view sequence_text(sequence_value);
    const auto [sequence_end, sequence_error] = std::from_chars(
        sequence_text.data(), sequence_text.data() + sequence_text.size(), target_sequence);
    if (sequence_error != std::errc{} || sequence_end != sequence_text.data() + sequence_text.size() ||
        target_sequence == 0U)
        throw std::runtime_error("test spool-ack failpoint sequence must be a positive integer");
    if (last_sequence != target_sequence) return;

    const char* release_value = std::getenv("ARRAKIS_TEST_FAILPOINT_RELEASE_FILE");
    if (release_value == nullptr || *release_value == '\0')
        throw std::runtime_error("test spool-ack failpoint requires ARRAKIS_TEST_FAILPOINT_RELEASE_FILE");
    const std::filesystem::path release_file(release_value);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::cout << "ARRAKIS_TEST_FAILPOINT_READY after_kafka_flush_before_spool_ack last_sequence="
              << last_sequence << " pending_release=" << release_file.string() << std::endl;
    while (std::chrono::steady_clock::now() < deadline) {
        if (std::filesystem::exists(release_file)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    throw std::runtime_error("test spool-ack failpoint timed out waiting for its release file");
#else
    (void)last_sequence;
#endif
}

[[nodiscard]] std::string trim_upper(std::string_view input) {
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.front())) != 0) {
        input.remove_prefix(1);
    }
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.back())) != 0) {
        input.remove_suffix(1);
    }
    if (input.empty()) {
        throw std::runtime_error("--symbols cannot contain empty values");
    }

    std::string result(input);
    std::ranges::transform(result, result.begin(), [](unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });
    return result;
}

[[nodiscard]] std::vector<std::string> split_symbols(std::string_view input) {
    std::vector<std::string> symbols;
    std::size_t start = 0;
    while (start <= input.size()) {
        const auto end = input.find(',', start);
        const auto token = input.substr(start, end == std::string_view::npos ? input.size() - start
                                                                            : end - start);
        symbols.push_back(trim_upper(token));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return symbols;
}

[[nodiscard]] std::size_t parse_size(std::string_view value, std::string_view option) {
    std::size_t result{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc{} || end != value.data() + value.size()) {
        throw std::runtime_error(std::string(option) + " must be a non-negative integer");
    }
    return result;
}

void print_usage(std::ostream& output) {
    output << "Usage: market-ingestion [--symbols IWM,SPY] [--max-events N] [--fixture FILE]\n"
              "       [--capture FILE --capture-max-records N --capture-max-bytes N --capture-max-seconds N --capture-idle-seconds N]\n"
              "       [--fixture-rate FRAMES_PER_SECOND]\n"
              "\n"
              "Environment:\n"
              "  FINNHUB_API_KEY      Finnhub API token (live mode only)\n"
              "\n"
              "Defaults to the configured ETF universe. A max-events value of 0 streams until interrupted.\n"
              "Live frame capture is off unless all five --capture options are explicitly supplied.\n"
              "Fixture files are JSONL Finnhub trade frames and use the same validation and Kafka path as live data.\n";
}

[[nodiscard]] Options parse_options(int argc, char* argv[]) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            print_usage(std::cout);
            std::exit(EXIT_SUCCESS);
        }
        if (index + 1 >= argc) {
            throw std::runtime_error("Missing value for option: " + std::string(argument));
        }
        const std::string_view value = argv[++index];
        if (argument == "--symbols") {
            options.symbols = split_symbols(value);
        } else if (argument == "--max-events") {
            options.max_events = parse_size(value, argument);
        } else if (argument == "--fixture-rate") {
            options.fixture_rate = static_cast<std::uint64_t>(parse_size(value, argument));
        } else if (argument == "--fixture") {
            options.fixture_path = value;
        } else if (argument == "--capture") {
            options.capture_path = value;
        } else if (argument == "--capture-max-records") {
            options.capture_max_records = parse_size(value, argument);
            options.capture_records_set = true;
        } else if (argument == "--capture-max-bytes") {
            options.capture_max_bytes = parse_size(value, argument);
            options.capture_bytes_set = true;
        } else if (argument == "--capture-max-seconds") {
            options.capture_max_seconds = parse_size(value, argument);
            options.capture_seconds_set = true;
        } else if (argument == "--capture-idle-seconds") {
            options.capture_idle_seconds = parse_size(value, argument);
            options.capture_idle_set = true;
        } else {
            throw std::runtime_error("Unknown option: " + std::string(argument));
        }
    }
    const bool any_capture_limit = options.capture_records_set || options.capture_bytes_set ||
                                   options.capture_seconds_set || options.capture_idle_set;
    if (options.capture_path.empty() && any_capture_limit)
        throw std::runtime_error("capture limits require --capture FILE");
    if (!options.capture_path.empty()) {
        if (!options.fixture_path.empty() || !options.capture_records_set || !options.capture_bytes_set ||
            !options.capture_seconds_set || !options.capture_idle_set)
            throw std::runtime_error("--capture requires all explicit record, byte, duration, and idle caps and live mode");
        if (options.capture_max_records == 0U || options.capture_max_records > arrakis::capture::kDefaultMaxRecords ||
            options.capture_max_bytes < 1024U || options.capture_max_bytes > arrakis::capture::kDefaultMaxFileBytes ||
            options.capture_max_seconds == 0U || options.capture_max_seconds > 3600U ||
            options.capture_idle_seconds == 0U || options.capture_idle_seconds > 120U)
            throw std::runtime_error("capture caps outside supported bounds (records 1..5M, bytes 1KiB..256MiB, duration 1..3600s, idle 1..120s)");
    }
    if (options.fixture_rate != 0 && options.fixture_path.empty())
        throw std::runtime_error("--fixture-rate is available only with --fixture");
    if (options.fixture_rate > 1'000'000'000ULL)
        throw std::runtime_error("--fixture-rate must be at most 1000000000");
    return options;
}

[[nodiscard]] std::string required_environment_variable(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || std::string_view(value).empty()) {
        throw std::runtime_error(
            std::string("Missing environment variable ") + name +
            ". Set it locally; never commit Finnhub credentials."
        );
    }
    return value;
}

[[nodiscard]] std::string make_capture_session_id() {
    std::random_device entropy;
    std::ostringstream session_id;
    session_id << "live-" << static_cast<std::uint64_t>(
        std::chrono::system_clock::now().time_since_epoch().count())
        << '-' << std::hex << entropy() << entropy();
    return session_id.str();
}

void run_capture_only(const Options& options, const arrakis::runtime::IngestionConfig& config) {
    if (options.capture_path.empty()) throw std::invalid_argument("capture-only mode requires --capture FILE");
    const auto session_id = make_capture_session_id();
    arrakis::capture::Recorder recorder(
        options.capture_path, session_id, options.capture_max_bytes, options.capture_max_records);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(options.capture_max_seconds);
    const auto symbols = options.symbols.empty() ? config.symbols : options.symbols;
    if (symbols.empty()) throw std::runtime_error("capture requires at least one subscribed symbol");
    const auto api_key = required_environment_variable("FINNHUB_API_KEY");
    const auto host = config.websocket_host;
    const auto target = config.websocket_path + "?token=" + api_key;

    asio::io_context context;
    ssl::context tls_context(ssl::context::tls_client);
    if (const char* ca_file = std::getenv("ARRAKIS_INGESTION_CA_FILE");
        ca_file != nullptr && std::string_view(ca_file).size() > 0U) {
        tls_context.load_verify_file(ca_file);
    } else {
        tls_context.set_default_verify_paths();
    }
    tls_context.set_verify_mode(ssl::verify_peer);
    tcp::resolver resolver(context);
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> stream(context, tls_context);
    if (!SSL_set_tlsext_host_name(stream.next_layer().native_handle(), host.data()))
        throw std::runtime_error("Could not configure provider TLS server name");
    stream.next_layer().set_verify_callback(ssl::host_name_verification(host));

    const auto operation_timeout = [&] {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        return std::min(std::chrono::milliseconds(options.capture_idle_seconds * 1000U), remaining);
    };
    const auto cancel_socket = [&] {
        boost::system::error_code ignored;
        beast::get_lowest_layer(stream).socket().cancel(ignored);
        beast::get_lowest_layer(stream).socket().close(ignored);
    };

    try {
        tcp::resolver::results_type endpoints;
        run_bounded_async(context, operation_timeout(), [&](auto completion) {
            resolver.async_resolve(host, config.websocket_port,
                [completion = std::move(completion), &endpoints](
                    const boost::system::error_code& error, const tcp::resolver::results_type& result) mutable {
                    if (!error) endpoints = result;
                    completion(error);
                });
        }, [&] { resolver.cancel(); });
        run_bounded_async(context, operation_timeout(), [&](auto completion) {
            asio::async_connect(beast::get_lowest_layer(stream).socket(), endpoints, completion);
        }, cancel_socket);
        run_bounded_async(context, operation_timeout(), [&](auto completion) {
            stream.next_layer().async_handshake(ssl::stream_base::client, completion);
        }, cancel_socket);
        websocket::stream_base::timeout ws_timeout;
        ws_timeout.handshake_timeout = std::chrono::seconds(30);
        // The explicit async operation timer below owns the idle cap. Beast's
        // internal idle timer leaves an outstanding io_context handler that
        // context.run() would drain after every successful read, blocking the
        // next message until the socket times out.
        ws_timeout.idle_timeout = websocket::stream_base::none();
        ws_timeout.keep_alive_pings = false;
        stream.set_option(ws_timeout);
        stream.read_message_max(arrakis::capture::kMaxRawFrameBytes);
        stream.set_option(websocket::stream_base::decorator([](websocket::request_type& request) {
            request.set(http::field::user_agent, "Arrakis/0.1 Boost.Beast capture");
            request.set(http::field::content_type, "application/json");
        }));
        run_bounded_async(context, operation_timeout(), [&](auto completion) {
            stream.async_handshake(std::string(host), target, completion);
        }, cancel_socket);
        stream.text(true);
        for (const auto& symbol : symbols) {
            const auto subscribe = boost::json::serialize(boost::json::object{
                {"type", "subscribe"}, {"symbol", symbol}});
            run_bounded_async(context, operation_timeout(), [&](auto completion) {
                stream.async_write(asio::buffer(subscribe), completion);
            }, cancel_socket);
        }

        std::string stop_reason = "duration_limit";
        while (g_running != 0 && recorder.record_count() < options.capture_max_records &&
               std::chrono::steady_clock::now() < deadline) {
            beast::flat_buffer buffer(arrakis::capture::kMaxRawFrameBytes);
            try {
                run_bounded_async(context, operation_timeout(), [&](auto completion) {
                    stream.async_read(buffer, completion);
                }, cancel_socket);
            } catch (const boost::system::system_error& error) {
                if (error.code() == asio::error::timed_out || error.code() == beast::error::timeout) {
                    stop_reason = std::chrono::steady_clock::now() >= deadline
                        ? "duration_limit" : "idle_limit";
                    break;
                }
                if (error.code() == websocket::error::buffer_overflow) {
                    stop_reason = "frame_byte_limit";
                    break;
                }
                if (error.code() == websocket::error::message_too_big) {
                    stop_reason = "frame_byte_limit";
                    break;
                }
                throw;
            }
            const auto received = arrakis::observability::stage_stamp();
            const auto raw_frame = beast::buffers_to_string(buffer.data());
            try {
                recorder.append(raw_frame, received.unix_ns, received.monotonic_ns);
            } catch (const std::length_error&) {
                stop_reason = "byte_limit";
                break;
            }
        }
        if (recorder.record_count() == options.capture_max_records) stop_reason = "record_limit";
        else if (g_running == 0) stop_reason = "interrupted";
        cancel_socket();
        if (recorder.record_count() > 0U) recorder.finalize();
        std::cout << "capture_status=" << (recorder.record_count() == 0U ? "empty" : "complete")
                  << " stop_reason=" << stop_reason << " records=" << recorder.record_count()
                  << " output=" << options.capture_path << " session_id=" << session_id << '\n';
    } catch (...) {
        cancel_socket();
        if (recorder.record_count() > 0U)
            std::cerr << "capture finalization failed; bounded raw frame spool preserved at "
                      << recorder.partial_path() << '\n';
        throw;
    }
}

void observe_trade_silence(arrakis::market::TradeSilence& silence, arrakis::runtime::Metrics& metrics) {
    const bool market_open = arrakis::news::regular_session_open(arrakis::news::market_window_at(
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now())));
    metrics.set("finnhub_open_market_silence_seconds",
                silence.observe(arrakis::market::TradeSilence::Clock::now(), market_open).count());
}

template <typename WebSocket>
void write_json(WebSocket& stream, const boost::json::object& object) {
    const auto payload = boost::json::serialize(object);
    stream.write(asio::buffer(payload));
}

template <typename WebSocket>
[[nodiscard]] arrakis::market::FinnhubFrame read_frame(WebSocket& stream) {
    beast::flat_buffer buffer;
    stream.read(buffer);
    return arrakis::market::parse_finnhub_frame(beast::buffers_to_string(buffer.data()));
}

void run(const Options& options, const arrakis::runtime::IngestionConfig& config,
         arrakis::runtime::Metrics& metrics, arrakis::market::TradeSpool& spool,
         arrakis::capture::Recorder* capture_recorder,
         const std::chrono::steady_clock::time_point capture_deadline,
         const std::string& source_session_id, std::uint64_t& next_frame_index,
         arrakis::market::TradeSilence& silence) {
    const auto brokers = [] { const char* value = std::getenv("KAFKA_BOOTSTRAP_SERVERS"); return value == nullptr ? std::string("localhost:9092") : std::string(value); }();
    arrakis::streaming::KafkaProducer producer(brokers, "finnhub-ingestion-v1");
    auto& stage_trace = arrakis::observability::stage_trace();
    const auto& symbols = options.symbols.empty() ? config.symbols : options.symbols;
    const std::unordered_set<std::string> allowed_symbols(symbols.begin(), symbols.end());
    std::size_t event_count = 0;

    const auto update_spool_gauges = [&] {
        metrics.set("market_ingestion_spool_pending_records",
                    static_cast<std::int64_t>(spool.pending_records().size()));
        metrics.set("market_ingestion_spool_pending_bytes",
                    static_cast<std::int64_t>(spool.pending_bytes()));
        metrics.set("market_ingestion_spool_capacity_records",
                    static_cast<std::int64_t>(parse_u64_environment("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_RECORDS", 200'000)));
        metrics.set("market_ingestion_spool_capacity_bytes",
                    static_cast<std::int64_t>(parse_u64_environment("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_BYTES", 268'435'456)));
    };
    update_spool_gauges();

    if (!spool.pending_records().empty()) {
        const auto pending = spool.pending_records();
        std::vector<std::string> pending_symbols;
        pending_symbols.reserve(pending.size());
        for (const auto& record : pending) {
            try {
                pending_symbols.push_back(arrakis::streaming::deserialize_trade(record.payload).symbol);
            } catch (const std::exception& error) {
                throw arrakis::market::TradeSpoolIntegrityError(
                    "pending spool record is not a valid TradeEvent: " + std::string(error.what()));
            }
        }
        try {
            for (std::size_t index = 0; index < pending.size(); ++index) {
                producer.publish(config.raw_trade_topic, pending_symbols[index], pending[index].payload);
            }
            producer.flush(std::chrono::seconds(30));
            if (producer.delivery_failures() != 0U) {
                throw std::runtime_error("Kafka reported an asynchronous delivery failure during spool replay");
            }
            wait_for_test_spool_ack_failpoint(pending.back().sequence);
            spool.acknowledge_through(pending.back().sequence);
            metrics.increment("market_ingestion_spool_replayed_records_total", pending.size());
            update_spool_gauges();
            std::cout << "{\"service\":\"market-ingestion\",\"event\":\"spool_replay_completed\",\"records\":"
                      << pending.size() << ",\"last_sequence\":" << pending.back().sequence << "}\n";
        } catch (const arrakis::market::TradeSpoolError&) {
            throw;
        } catch (const std::exception& error) {
            metrics.increment("market_ingestion_spool_replay_failures_total");
            metrics.set("kafka_delivery_failures_total", static_cast<std::int64_t>(producer.delivery_failures()));
            metrics.set("kafka_delivery_observer_errors_total",
                        static_cast<std::int64_t>(producer.delivery_observer_errors()));
            metrics.set("kafka_producer_queue_full_retries_total",
                        static_cast<std::int64_t>(producer.queue_full_retries()));
            throw KafkaReconnect("Kafka spool replay failed; retrying before reading Finnhub: " +
                                 std::string(error.what()));
        }
    }

    const auto process_frame = [&](const arrakis::market::FinnhubFrame& frame,
                                   arrakis::observability::StageStamp received,
                                   arrakis::observability::StageStamp parsed,
                                   const std::uint64_t frame_index) {
        for (const auto& control : frame.controls) {
            if (control.kind == arrakis::market::ControlKind::error) {
                throw std::runtime_error("Finnhub error: " + control.message);
            }
            if (!control.message.empty()) std::cerr << "Finnhub: " << control.message << '\n';
        }
        const auto available = options.max_events == 0 || event_count >= options.max_events
            ? frame.trades.size()
            : std::min(frame.trades.size(), options.max_events - event_count);
        std::vector<arrakis::market::NormalizedTrade> normalized_trades;
        std::vector<std::vector<std::byte>> payloads;
        normalized_trades.reserve(available);
        payloads.reserve(available);
        for (std::size_t sequence = 0; sequence < available; ++sequence) {
            const auto& trade = frame.trades[sequence];
            arrakis::market::NormalizedTrade normalized;
            try {
                normalized = arrakis::market::normalize_trade(trade, "finnhub", sequence);
                if (!allowed_symbols.contains(normalized.symbol)) throw std::runtime_error("symbol is not in configured ETF universe");
            } catch (const std::exception& error) {
                metrics.increment("finnhub_malformed_messages_total");
                std::cerr << "{\"service\":\"market-ingestion\",\"error_code\":\"invalid_trade\",\"error\":\""
                          << error.what() << "\"}\n";
                ++event_count;
                continue;
            }

            normalized.received_timestamp_unix_ms = static_cast<std::uint64_t>(received.unix_ns / 1'000'000);
            normalized.capture_receive_timestamp_unix_ms = normalized.received_timestamp_unix_ms;
            normalized.load_source = options.fixture_path.empty() ? "live" : "synthetic";
            normalized.source_receive_monotonic_ns = static_cast<std::uint64_t>(received.monotonic_ns);
            normalized.source_clock_domain = arrakis::market::finnhub_receive_clock_domain(source_session_id);
            normalized.source_occurrence_id = arrakis::market::finnhub_trade_occurrence_id(
                source_session_id, frame_index, frame_index, sequence);
            normalized.event_id = normalized.source_occurrence_id;
            if (stage_trace.enabled()) {
                if (normalized.source_timestamp_unix_ms <= 9'223'372'036'854ULL)
                    stage_trace.mark_external(normalized.event_id, "exchange", "provider=finnhub/event_time",
                        static_cast<std::int64_t>(normalized.source_timestamp_unix_ms * 1'000'000));
                stage_trace.mark(normalized.event_id, "websocket_receive", {}, received.unix_ns, received.monotonic_ns);
                stage_trace.mark(normalized.event_id, "parse_complete", {}, parsed.unix_ns, parsed.monotonic_ns);
            }
            payloads.push_back(arrakis::streaming::serialize_trade(normalized));
            normalized_trades.push_back(std::move(normalized));
            ++event_count;
        }
        if (payloads.empty())
          return;

        std::vector<std::uint64_t> sequences;
        try {
          arrakis::runtime::ScopedMetricsTimer timer(
              metrics, "market_ingestion_spool_append_seconds");
          sequences = spool.append_batch(payloads);
          if (stage_trace.enabled()) {
            for (const auto &trade : normalized_trades)
              stage_trace.mark(trade.event_id, "spool_append_complete",
                               "parse_complete");
          }
          metrics.increment("market_ingestion_spool_appended_records_total",
                            payloads.size());
          update_spool_gauges();
        } catch (const arrakis::market::TradeSpoolCapacityExceeded &) {
          metrics.increment("market_ingestion_spool_capacity_failures_total");
          throw;
        } catch (const arrakis::market::TradeSpoolError &) {
          metrics.increment("market_ingestion_spool_append_failures_total");
          throw;
        }

        try {
          for (std::size_t index = 0; index < normalized_trades.size();
               ++index) {
            const auto &trade = normalized_trades[index];
            const auto enqueue_start = std::chrono::steady_clock::now();
            metrics.observe_seconds("arrakis_stage_duration_seconds{stage=\"receive_to_enqueue\"}",
                std::chrono::duration<double>(enqueue_start -
                    std::chrono::steady_clock::time_point(std::chrono::nanoseconds(received.monotonic_ns))).count());
            if (stage_trace.enabled()) stage_trace.mark(trade.event_id, "producer_enqueue_begin");
            producer.publish_observed(
                config.raw_trade_topic, trade.symbol, payloads[index],
                [id = trade.event_id, &stage_trace, &metrics, enqueue_start](bool success) {
                  metrics.observe_seconds("arrakis_stage_duration_seconds{stage=\"enqueue_to_ack\"}",
                      std::chrono::duration<double>(std::chrono::steady_clock::now() - enqueue_start).count());
                  if (stage_trace.enabled()) stage_trace.mark(id,
                      success ? "produce_ack" : "kafka_raw_delivery_failed", "");
                });
            if (stage_trace.enabled()) stage_trace.mark(trade.event_id, "producer_enqueue_return");
            producer.poll_events(std::chrono::milliseconds(0));
          }
          producer.flush(std::chrono::seconds(30));
          metrics.set("kafka_delivery_failures_total",
                      static_cast<std::int64_t>(producer.delivery_failures()));
          metrics.set(
              "kafka_delivery_observer_errors_total",
              static_cast<std::int64_t>(producer.delivery_observer_errors()));
          metrics.set("kafka_producer_queue_full_retries_total",
                      static_cast<std::int64_t>(producer.queue_full_retries()));
          if (producer.delivery_failures() != 0U) {
            throw std::runtime_error(
                "Kafka reported an asynchronous delivery failure");
          }
          wait_for_test_spool_ack_failpoint(sequences.back());
        } catch (const std::exception &error) {
          metrics.increment("kafka_trade_publish_failure_total");
          metrics.set("kafka_delivery_failures_total",
                      static_cast<std::int64_t>(producer.delivery_failures()));
          metrics.set(
              "kafka_delivery_observer_errors_total",
              static_cast<std::int64_t>(producer.delivery_observer_errors()));
          metrics.set("kafka_producer_queue_full_retries_total",
                      static_cast<std::int64_t>(producer.queue_full_retries()));
          std::cerr << "{\"service\":\"market-ingestion\",\"event\":\"kafka_"
                       "publish_failed\",\"spooled_records\":"
                    << payloads.size() << ",\"error\":\"" << error.what()
                    << "\"}\n";
          throw KafkaReconnect(
              "Kafka publish failed; frame is durable in the local spool: " +
              std::string(error.what()));
        }

        try {
            arrakis::runtime::ScopedMetricsTimer timer(metrics, "market_ingestion_spool_ack_seconds");
            spool.acknowledge_through(sequences.back());
            update_spool_gauges();
        } catch (const arrakis::market::TradeSpoolError&) {
            metrics.increment("market_ingestion_spool_ack_failures_total");
            throw;
        }
        for (const auto& normalized : normalized_trades) {
            metrics.increment("finnhub_trade_events_total");
            metrics.increment("kafka_trade_publish_success_total");
            // Per-trade lines are for fixture tests; live volume is covered by metrics.
            if (!options.fixture_path.empty())
                std::cout << "{\"service\":\"market-ingestion\",\"symbol\":\"" << normalized.symbol
                          << "\",\"event_id\":\"" << normalized.event_id << "\"}\n";
        }
    };

    if (!options.fixture_path.empty()) {
        std::ifstream fixture(options.fixture_path);
        if (!fixture) throw std::runtime_error("Unable to open fixture: " + options.fixture_path);
        std::string line;
        const auto fixture_origin = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
        std::uint64_t fixture_frame_index{};
        while (g_running != 0 && std::getline(fixture, line)) {
            if (line.empty()) continue;
            if (options.fixture_rate != 0) {
                const auto offset_ns = fixture_frame_index * 1'000'000'000ULL / options.fixture_rate;
                const auto due = fixture_origin + std::chrono::nanoseconds(offset_ns);
                std::this_thread::sleep_until(due);
            }
            ++fixture_frame_index;
            const auto received = arrakis::observability::stage_stamp();
            arrakis::market::FinnhubFrame frame;
            try {
                frame = arrakis::market::parse_finnhub_frame(line);
                metrics.increment("finnhub_messages_received_total");
            } catch (const std::exception& error) {
                metrics.increment("finnhub_malformed_messages_total");
                std::cerr << "{\"service\":\"market-ingestion\",\"error_code\":\"malformed_finnhub_message\",\"error\":\"" << error.what() << "\"}\n";
                continue;
            }
            process_frame(frame, received, arrakis::observability::stage_stamp(), next_frame_index++);
            if (options.max_events != 0 && event_count >= options.max_events) break;
        }
        producer.flush(std::chrono::seconds(5));
        return;
    }

    const auto api_key = required_environment_variable("FINNHUB_API_KEY");
    const auto host = config.websocket_host;
    const auto target = config.websocket_path + "?token=" + api_key;

    asio::io_context io_context;
    ssl::context tls_context(ssl::context::tls_client);
    tls_context.set_default_verify_paths();
    tls_context.set_verify_mode(ssl::verify_peer);

    tcp::resolver resolver(io_context);
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> stream(io_context, tls_context);
    const auto operation_timeout = [&] {
        if (capture_recorder == nullptr) return std::chrono::milliseconds(30'000);
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            capture_deadline - std::chrono::steady_clock::now());
        return std::min(std::chrono::milliseconds(options.capture_idle_seconds * 1000U), remaining);
    };

    if (!SSL_set_tlsext_host_name(stream.next_layer().native_handle(), host.data())) {
        const auto error_code = static_cast<int>(::ERR_get_error());
        throw beast::system_error(
            beast::error_code(error_code, asio::error::get_ssl_category()),
            "Unable to configure TLS server name"
        );
    }
    stream.next_layer().set_verify_callback(ssl::host_name_verification(std::string(host)));

    tcp::resolver::results_type endpoints;
    if (capture_recorder != nullptr) {
        run_bounded_async(io_context, operation_timeout(),
            [&](auto completion) {
                resolver.async_resolve(host, config.websocket_port,
                    [completion = std::move(completion), &endpoints](
                        const boost::system::error_code& error, const tcp::resolver::results_type& result) mutable {
                        if (!error) endpoints = result;
                        completion(error);
                    });
            }, [&] { resolver.cancel(); });
        run_bounded_async(io_context, operation_timeout(),
            [&](auto completion) {
                asio::async_connect(beast::get_lowest_layer(stream).socket(), endpoints, completion);
            }, [&] {
                boost::system::error_code ignored;
                beast::get_lowest_layer(stream).socket().cancel(ignored);
                beast::get_lowest_layer(stream).socket().close(ignored);
            });
        run_bounded_async(io_context, operation_timeout(),
            [&](auto completion) { stream.next_layer().async_handshake(ssl::stream_base::client, completion); },
            [&] {
                boost::system::error_code ignored;
                beast::get_lowest_layer(stream).socket().cancel(ignored);
                beast::get_lowest_layer(stream).socket().close(ignored);
            });
    } else {
        endpoints = resolver.resolve(host, config.websocket_port);
        beast::get_lowest_layer(stream).expires_after(std::chrono::seconds(30));
        beast::get_lowest_layer(stream).connect(endpoints);
        stream.next_layer().handshake(ssl::stream_base::client);
    }

    beast::get_lowest_layer(stream).expires_never();
    stream.set_option(websocket::stream_base::timeout::suggested(beast::role_type::client));
    stream.set_option(websocket::stream_base::decorator([](websocket::request_type& request) {
        request.set(http::field::user_agent, "Arrakis/0.1 Boost.Beast");
        request.set(http::field::content_type, "application/json");
    }));
    if (capture_recorder != nullptr) {
        run_bounded_async(io_context, operation_timeout(),
            [&](auto completion) { stream.async_handshake(std::string(host), target, completion); },
            [&] {
                boost::system::error_code ignored;
                beast::get_lowest_layer(stream).socket().cancel(ignored);
                beast::get_lowest_layer(stream).socket().close(ignored);
            });
    } else {
        stream.handshake(std::string(host), target);
    }
    stream.text(true);

    for (const auto& symbol : symbols) {
        const auto subscribe = boost::json::serialize(boost::json::object{
            {"type", "subscribe"},
            {"symbol", symbol},
        });
        if (capture_recorder != nullptr) {
            run_bounded_async(io_context, operation_timeout(),
                [&](auto completion) {
                    stream.async_write(asio::buffer(subscribe), completion);
                }, [&] {
                    boost::system::error_code ignored;
                    beast::get_lowest_layer(stream).socket().cancel(ignored);
                    beast::get_lowest_layer(stream).socket().close(ignored);
                });
        } else {
            stream.write(asio::buffer(subscribe));
        }
    }
    metrics.increment("finnhub_connections_total");
    silence.subscribed(std::chrono::steady_clock::now());
    std::cout << "{\"service\":\"market-ingestion\",\"event\":\"finnhub_subscribed\",\"symbols\":"
              << symbols.size() << "}" << std::endl;

    while (g_running != 0 && (options.max_events == 0 || event_count < options.max_events) &&
           (capture_recorder == nullptr ||
            (capture_recorder->record_count() < options.capture_max_records &&
             std::chrono::steady_clock::now() < capture_deadline))) {
        if (capture_recorder != nullptr) {
            const auto now = std::chrono::steady_clock::now();
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(capture_deadline - now);
            if (remaining <= std::chrono::milliseconds::zero()) break;
        }
        beast::flat_buffer input_buffer(capture_recorder == nullptr ? 8U * 1024U * 1024U
                                                                      : arrakis::capture::kMaxRawFrameBytes);
        if (capture_recorder != nullptr) {
            run_bounded_async(io_context, operation_timeout(),
                [&](auto completion) { stream.async_read(input_buffer, completion); },
                [&] {
                    boost::system::error_code ignored;
                    beast::get_lowest_layer(stream).socket().cancel(ignored);
                    beast::get_lowest_layer(stream).socket().close(ignored);
                });
        } else {
            // Finnhub sends application pings even while the market is closed, so
            // silence means a dead connection. Reconnect instead of blocking forever.
            run_bounded_async(io_context, kLiveReadTimeout,
                [&](auto completion) { stream.async_read(input_buffer, completion); },
                [&] {
                    boost::system::error_code ignored;
                    beast::get_lowest_layer(stream).socket().cancel(ignored);
                    beast::get_lowest_layer(stream).socket().close(ignored);
                });
        }
        const auto received = arrakis::observability::stage_stamp();
        const auto raw_payload = beast::buffers_to_string(input_buffer.data());
        const auto frame_index = next_frame_index++;
        if (capture_recorder != nullptr)
            capture_recorder->append(raw_payload, received.unix_ns, received.monotonic_ns);
        arrakis::market::FinnhubFrame frame;
        try { frame = arrakis::market::parse_finnhub_frame(raw_payload); metrics.increment("finnhub_messages_received_total"); }
        catch (const std::exception& error) {
            metrics.increment("finnhub_malformed_messages_total");
            std::cerr << "{\"service\":\"market-ingestion\",\"error_code\":\"malformed_finnhub_message\",\"error\":\"" << error.what() << "\"}\n";
            continue;
        }
        if (!frame.trades.empty()) silence.trade_received(std::chrono::steady_clock::now());
        process_frame(frame, received, arrakis::observability::stage_stamp(), frame_index);
        observe_trade_silence(silence, metrics);
        // A subscription can be lost while Finnhub keeps sending pings, so silence is not a read timeout.
        if (capture_recorder == nullptr &&
            silence.connection_is_stale(std::chrono::steady_clock::now(), kTradeSilenceLimit)) {
            metrics.increment("finnhub_silent_reconnects_total");
            throw std::runtime_error("no trades while the market is open; subscribing again");
        }
    }

    if (capture_recorder == nullptr) {
        producer.flush(std::chrono::seconds(5));
    } else {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            capture_deadline - std::chrono::steady_clock::now());
        if (remaining > std::chrono::milliseconds::zero())
            producer.flush(std::min(std::chrono::milliseconds(5'000), remaining));
    }
    if (capture_recorder != nullptr) {
        boost::system::error_code ignored;
        beast::get_lowest_layer(stream).socket().shutdown(tcp::socket::shutdown_both, ignored);
        beast::get_lowest_layer(stream).socket().close(ignored);
    } else {
        stream.close(websocket::close_code::normal);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        std::signal(SIGINT, stop_signal); std::signal(SIGTERM, stop_signal);
        const auto options = parse_options(argc, argv);
        const auto config_path = [] { const char* value = std::getenv("ARRAKIS_INGESTION_CONFIG"); return value == nullptr ? std::string("config/ingestion.json") : std::string(value); }();
        const auto config = arrakis::runtime::load_ingestion_config(config_path);
        if (!options.capture_path.empty()) {
            run_capture_only(options, config);
            return EXIT_SUCCESS;
        }
        const auto spool_path = environment_or("ARRAKIS_MARKET_INGESTION_SPOOL_PATH", "var/spool/market-ingestion");
        const auto maximum_records = parse_u64_environment("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_RECORDS", 200'000);
        if (maximum_records > std::numeric_limits<std::size_t>::max()) {
            throw std::runtime_error("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_RECORDS exceeds this platform's size limit");
        }
        const auto maximum_bytes = parse_u64_environment("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_BYTES", 268'435'456);
        if (maximum_bytes > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            throw std::runtime_error("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_BYTES exceeds the metrics integer range");
        }
        if (maximum_records > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            throw std::runtime_error("ARRAKIS_MARKET_INGESTION_SPOOL_MAX_RECORDS exceeds the metrics integer range");
        }
        arrakis::market::TradeSpool spool(spool_path, static_cast<std::size_t>(maximum_records), maximum_bytes);
        const auto source_session_id = options.fixture_path.empty()
            ? make_capture_session_id() : "synthetic-" + make_capture_session_id();
        std::uint64_t next_frame_index = 0;
        std::unique_ptr<arrakis::capture::Recorder> capture_recorder;
        auto capture_deadline = std::chrono::steady_clock::time_point::max();
        if (!options.capture_path.empty()) {
            capture_recorder = std::make_unique<arrakis::capture::Recorder>(
                options.capture_path, source_session_id, options.capture_max_bytes, options.capture_max_records);
            capture_deadline = std::chrono::steady_clock::now() +
                               std::chrono::seconds(options.capture_max_seconds);
        }
        arrakis::runtime::Metrics metrics;
        arrakis::runtime::MetricsServer metrics_server(metrics, config.metrics_port);
        arrakis::market::TradeSilence silence(std::chrono::steady_clock::now());
        std::uint32_t delay_ms = config.initial_reconnect_delay_ms;
        std::mt19937 generator(std::random_device{}());
        while (g_running != 0) {
            const auto attempt_started = std::chrono::steady_clock::now();
            try {
                run(options, config, metrics, spool, capture_recorder.get(), capture_deadline,
                    source_session_id, next_frame_index, silence);
                if (capture_recorder && capture_recorder->record_count() > 0U)
                    capture_recorder->finalize();
                return EXIT_SUCCESS;
            } catch (const arrakis::market::TradeSpoolError& exception) {
                std::cerr << "{\"service\":\"market-ingestion\",\"fatal_error_code\":\"spool_failure\",\"error\":\""
                          << exception.what() << "\"}\n";
                return EXIT_FAILURE;
            } catch (const std::exception& exception) {
                if (capture_recorder && !capture_recorder->is_open()) {
                    std::cerr << "capture finalization failed; bounded raw frame spool preserved at "
                              << capture_recorder->partial_path() << '\n';
                    return EXIT_FAILURE;
                }
                if (capture_recorder && std::chrono::steady_clock::now() >= capture_deadline) {
                    if (capture_recorder->record_count() > 0U) capture_recorder->finalize();
                    return EXIT_SUCCESS;
                }
                observe_trade_silence(silence, metrics);
                if (std::chrono::steady_clock::now() - attempt_started >= kStableConnection)
                    delay_ms = config.initial_reconnect_delay_ms;
                std::cerr << "{\"service\":\"market-ingestion\",\"error\":\"" << exception.what() << "\",\"retry_ms\":" << delay_ms << "}\n";
                const auto jitter_percent = static_cast<int>(config.reconnect_jitter_percent);
                std::uniform_int_distribution<int> jitter(-jitter_percent, jitter_percent);
                const auto jittered = std::max<std::uint32_t>(100U, delay_ms * static_cast<std::uint32_t>(100 + jitter(generator)) / 100U);
                auto retry_delay = std::chrono::milliseconds(jittered);
                if (capture_recorder) {
                    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                        capture_deadline - std::chrono::steady_clock::now());
                    if (remaining <= std::chrono::milliseconds::zero()) {
                        if (capture_recorder->record_count() > 0U) capture_recorder->finalize();
                        return EXIT_SUCCESS;
                    }
                    retry_delay = std::min(retry_delay, remaining);
                }
                std::this_thread::sleep_for(retry_delay);
                if (capture_recorder && std::chrono::steady_clock::now() >= capture_deadline) {
                    if (capture_recorder->record_count() > 0U) capture_recorder->finalize();
                    return EXIT_SUCCESS;
                }
                delay_ms = std::min(delay_ms * 2U, config.maximum_reconnect_delay_ms);
            }
        }
    } catch (const std::exception& exception) {
        std::cerr << "market-ingestion: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
