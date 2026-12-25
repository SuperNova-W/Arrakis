#include "arrakis/market/normalization.hpp"
#include "arrakis/market/finnhub_message.hpp"
#include "arrakis/runtime/config.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "arrakis/capture/capture_replay.hpp"
#include "arrakis/market/trade_spool.hpp"
#include "dead_letter_event.pb.h"
#include "late_trade_event.pb.h"
#include "trade_event.pb.h"

#include <chrono>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cmath>

namespace {
constexpr std::string_view kRawTopic = "market.raw.trades";
constexpr std::string_view kFiveMinuteTopic = "market.bars.5m";
constexpr std::string_view kRetentionTopic = "market.offset.retention.fixture";
constexpr std::string_view kPhysicalRetentionTopic = "market.offset.physical-retention.fixture";
constexpr std::string_view kTransactionVisibilityTopic = "market.transaction.visibility.fixture";
constexpr std::string_view kDeliveryObserverTopic = "market.delivery.observer.fixture";
constexpr std::string_view kBackpressureTopic = "market.producer.backpressure.fixture";
constexpr std::string_view kCaptureReplayTopic = "market.capture.replay.fixture";
constexpr std::uint64_t kBaseTimeMs = 1893456000000ULL;

std::uint64_t receive_time_now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}
std::vector<std::byte> bytes(std::string_view text);

void publish_aborted_transaction(std::string_view brokers) {
    arrakis::streaming::KafkaProducer producer(brokers, "transaction-visibility-fixture",
        "arrakis-abort-visibility-fixture-" + std::to_string(::getpid()));
    producer.ensure_topic(kTransactionVisibilityTopic, 1, 1);
    producer.begin_transaction();
    const auto payload = bytes("aborted-output-must-not-be-visible");
    producer.publish(kTransactionVisibilityTopic, "XLK", payload);
    producer.flush(std::chrono::seconds(10));
    producer.abort_transaction(std::chrono::seconds(10));
    std::cout << "PASS: aborted Kafka transaction completed\n";
}

void assert_transaction_visibility(std::string_view brokers) {
    const auto group = "transaction-read-committed-" + std::to_string(::getpid());
    arrakis::streaming::KafkaConsumer downstream(brokers, group, kTransactionVisibilityTopic);
    const auto visible = downstream.poll(std::chrono::seconds(2));
    if (visible) throw std::runtime_error("read_committed downstream observed an aborted transactional output");
    std::cout << "PASS: default downstream isolation hides aborted Kafka transaction output\n";
}

void assert_delivery_observer_is_not_transport_failure(std::string_view brokers) {
    const auto payload = bytes("observer-exception-does-not-change-broker-ack");
    arrakis::streaming::KafkaProducer producer(brokers, "delivery-observer-fixture-v1");
    producer.ensure_topic(kDeliveryObserverTopic, 1, 1);
    producer.publish_observed(kDeliveryObserverTopic, "XLK", payload,
        [](bool) { throw std::runtime_error("synthetic observer failure"); });
    producer.flush(std::chrono::seconds(10));
    if (producer.delivery_failures() != 0U || producer.delivery_observer_errors() != 1U)
        throw std::runtime_error("delivery observer error was misclassified as a broker delivery failure");
    arrakis::streaming::KafkaConsumer consumer(brokers,
        "delivery-observer-inspector-" + std::to_string(::getpid()), kDeliveryObserverTopic);
    const auto record = consumer.poll(std::chrono::seconds(10));
    if (!record || record->payload != payload)
        throw std::runtime_error("successful broker delivery was not visible after observer failure");
    std::cout << "PASS: observer exception counted separately; acknowledged Kafka record remains visible\n";
}

std::vector<std::byte> bytes(std::string_view text) {
    std::vector<std::byte> result;
    result.reserve(text.size());
    for (const auto character : text) result.push_back(static_cast<std::byte>(character));
    return result;
}

void publish_trades(arrakis::streaming::KafkaProducer& producer, const std::uint64_t base_time_ms,
                    const bool include_first_minute_carry = false) {
    for (const auto& symbol : arrakis::runtime::default_etf_universe()) {
        if (include_first_minute_carry) {
            const auto event_time = base_time_ms + 10000ULL;
            const arrakis::market::NormalizedTrade carry{
                "stream-fixture:" + symbol + ":carry:" + std::to_string(event_time), "integration-fixture",
                symbol, 105.0, 1.0, event_time, {}, {}, receive_time_now_ms()
            };
            producer.publish(kRawTopic, symbol, arrakis::streaming::serialize_trade(carry));
        }
        for (int minute = 0; minute < 5; ++minute) {
            const auto event_time = base_time_ms + static_cast<std::uint64_t>(minute) * 60000ULL + 1000ULL;
            const auto price = 100.0 + static_cast<double>(minute);
            const arrakis::market::NormalizedTrade trade{
                "stream-fixture:" + symbol + ":" + std::to_string(event_time), "integration-fixture",
                symbol, price, 1.0, event_time, {}, {}, receive_time_now_ms()
            };
            const auto payload = arrakis::streaming::serialize_trade(trade);
            producer.publish(kRawTopic, symbol, payload);
        }
        const auto event_time = base_time_ms + 310000ULL;
        const arrakis::market::NormalizedTrade advance{
            "stream-fixture:" + symbol + ":advance:" + std::to_string(event_time), "integration-fixture", symbol,
            105.0, 1.0, event_time, {}, {}, receive_time_now_ms()
        };
        const auto payload = arrakis::streaming::serialize_trade(advance);
        producer.publish(kRawTopic, symbol, payload);
    }
    producer.flush(std::chrono::seconds(10));
}

void publish_capture(std::string_view brokers, const std::string& capture_path, const double speed,
                     std::string_view topic) {
    const auto capture = arrakis::capture::read_capture(capture_path);
    arrakis::streaming::KafkaProducer producer(brokers, "market-stream-capture-replay-v1");
    producer.ensure_topic(topic, 1, 1);
    const auto origin = std::chrono::steady_clock::now();
    const auto replay_started_at_ms = receive_time_now_ms();
    std::uint64_t frames = 0;
    std::uint64_t trades = 0;
    arrakis::capture::replay_paced(capture, speed, origin,
        [](const auto deadline) { std::this_thread::sleep_until(deadline); },
        [&](const arrakis::capture::Record& record, const std::int64_t scheduled_offset_ns) {
            if (record.receive_unix_ns < 0) throw std::runtime_error("capture receive timestamp must be non-negative");
            const auto received_ms = static_cast<std::uint64_t>(record.receive_unix_ns / 1'000'000);
            auto normalized = arrakis::market::normalize_finnhub_frame(
                record.raw_frame, "finnhub", capture.session_id,
                record.record_index, record.frame_index, received_ms,
                static_cast<std::uint64_t>(record.receive_monotonic_ns),
                arrakis::market::finnhub_receive_clock_domain(capture.session_id));
            for (auto& trade : normalized) {
                trade.capture_receive_timestamp_unix_ms = received_ms;
                trade.received_timestamp_unix_ms = receive_time_now_ms();
                trade.replay_started_at_unix_ms = replay_started_at_ms;
                trade.replay_offset_ns = scheduled_offset_ns;
                trade.load_source = capture.source == "synthetic" ? "synthetic" : "real_captured_replay";
                trade.replay_factor = speed;
                const auto payload = arrakis::streaming::serialize_trade(trade);
                producer.publish(topic, trade.symbol, payload);
                ++trades;
            }
            ++frames;
        });
    producer.flush(std::chrono::seconds(30));
    std::cout << "capture_replay_source=" << (capture.source == "synthetic" ? "synthetic" : "real_captured_replay")
              << " original_source=" << capture.source << " replay_factor=" << speed
              << " frames=" << frames << " parsed_trades=" << trades << '\n';
}

void assert_capture_occurrences(std::string_view brokers, std::string_view group,
                               std::string_view session_id, const double speed,
                               const std::string& capture_path) {
    const auto capture = arrakis::capture::read_capture(capture_path);
    if (capture.session_id != session_id)
        throw std::runtime_error("assert capture session differs from packed capture");
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kCaptureReplayTopic);
    const std::unordered_set<std::string> expected{
        std::string(session_id) + ":0:0:0", std::string(session_id) + ":0:0:1",
        std::string(session_id) + ":1:1:0", std::string(session_id) + ":1:1:1"};
    std::unordered_map<std::string, arrakis::market::NormalizedTrade> observed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    auto idle_since = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() < deadline &&
           (observed.size() < expected.size() || std::chrono::steady_clock::now() - idle_since < std::chrono::milliseconds(500))) {
        const auto record = consumer.poll(std::chrono::milliseconds(50));
        if (!record) continue;
        const auto trade = arrakis::streaming::deserialize_trade(record->payload);
        if (!expected.contains(trade.source_occurrence_id)) continue;
        idle_since = std::chrono::steady_clock::now();
        if (trade.event_id != trade.source_occurrence_id || trade.load_source != "synthetic" ||
            trade.source != "finnhub" || std::abs(trade.replay_factor - speed) > 1e-9 ||
            trade.capture_receive_timestamp_unix_ms == 0 ||
            trade.received_timestamp_unix_ms <= trade.capture_receive_timestamp_unix_ms ||
            trade.replay_started_at_unix_ms == 0 || trade.replay_offset_ns < 0) {
            throw std::runtime_error("capture replay TradeEvent omitted stable identity or replay provenance");
        }
        if (!observed.emplace(trade.source_occurrence_id, trade).second)
            throw std::runtime_error("capture replay emitted a frame trade occurrence more than once");
    }
    if (observed.size() != expected.size()) throw std::runtime_error("capture replay did not emit exactly four annotated frame trades");
    if (observed.at(std::string(session_id) + ":0:0:0").legacy_content_event_id !=
        observed.at(std::string(session_id) + ":1:1:0").legacy_content_event_id ||
        observed.at(std::string(session_id) + ":0:0:1").legacy_content_event_id !=
        observed.at(std::string(session_id) + ":1:1:1").legacy_content_event_id) {
        throw std::runtime_error("content-identical frame arrivals did not preserve matching legacy hashes");
    }
    for (const auto& capture_record : capture.records) {
        const auto received_ms = static_cast<std::uint64_t>(capture_record.receive_unix_ns / 1'000'000);
        const auto source_trades = arrakis::market::normalize_finnhub_frame(
            capture_record.raw_frame, "finnhub", capture.session_id,
            capture_record.record_index, capture_record.frame_index, received_ms,
            static_cast<std::uint64_t>(capture_record.receive_monotonic_ns),
            arrakis::market::finnhub_receive_clock_domain(capture.session_id));
        for (const auto& source_trade : source_trades) {
            const auto replayed = observed.find(source_trade.source_occurrence_id);
            if (replayed == observed.end() ||
                arrakis::market::semantic_trade_sha256(source_trade) !=
                    arrakis::market::semantic_trade_sha256(replayed->second) ||
                source_trade.source_receive_monotonic_ns != replayed->second.source_receive_monotonic_ns ||
                source_trade.source_clock_domain != replayed->second.source_clock_domain)
                throw std::runtime_error("capture replay semantic trade differs from source normalization");
        }
    }
    std::cout << "PASS: two identical two-trade frames emitted four distinct capture occurrences exactly once\n";
}

void publish_ordering_trades(arrakis::streaming::KafkaProducer& producer, const std::uint64_t base_time_ms) {
    for (const auto& symbol : arrakis::runtime::default_etf_universe()) {
        for (int minute = 0; minute < 5; ++minute) {
            const auto event_time = base_time_ms + static_cast<std::uint64_t>(minute) * 60000ULL + 1000ULL;
            const auto price = 100.0 + static_cast<double>(minute);
            const arrakis::market::NormalizedTrade trade{
                "ordering:" + symbol + ":" + std::to_string(event_time), "integration-ordering-fixture",
                symbol, price, 1.0, event_time, {}, {}, receive_time_now_ms()
            };
            producer.publish(kRawTopic, symbol, arrakis::streaming::serialize_trade(trade));

            if (minute == 1) {
                // The 61-second event has moved the watermark to 56 seconds.
                // This 58-second trade is out of order but still precedes the
                // minute bar's 60-second end and must be retained.
                const auto delayed_time = base_time_ms + 58000ULL;
                const arrakis::market::NormalizedTrade delayed{
                    "ordering-within-lateness:" + symbol, "integration-ordering-fixture",
                    symbol, 100.5, 1.0, delayed_time, {}, {}, receive_time_now_ms()
                };
                producer.publish(kRawTopic, symbol, arrakis::streaming::serialize_trade(delayed));
            }
        }

        const auto advance_time = base_time_ms + 310000ULL;
        const arrakis::market::NormalizedTrade advance{
            "ordering:advance:" + symbol, "integration-ordering-fixture", symbol,
            105.0, 1.0, advance_time, {}, {}, receive_time_now_ms()
        };
        producer.publish(kRawTopic, symbol, arrakis::streaming::serialize_trade(advance));

        // The five-minute bar is now finalized. This prior-minute trade must
        // be rejected and dead-lettered with its original source coordinates.
        const auto late_time = base_time_ms + 58000ULL;
        const arrakis::market::NormalizedTrade too_late{
            "ordering-after-finalize:" + symbol, "integration-ordering-fixture",
            symbol, 99.5, 1.0, late_time, {}, {}, receive_time_now_ms()
        };
        producer.publish(kRawTopic, symbol, arrakis::streaming::serialize_trade(too_late));
    }
    producer.flush(std::chrono::seconds(10));
}

void publish_single_late_trade(arrakis::streaming::KafkaProducer& producer, std::uint64_t base_time_ms) {
    const auto publish = [&](std::string id, std::uint64_t timestamp_ms, double price) {
        const arrakis::market::NormalizedTrade trade{
            std::move(id), "late-replay-fixture", "XLK", price, 1.0, timestamp_ms, {}, {}, receive_time_now_ms()
        };
        producer.publish(kRawTopic, trade.symbol, arrakis::streaming::serialize_trade(trade));
    };
    publish("late-replay:primary:" + std::to_string(base_time_ms), base_time_ms + 61000ULL, 100.0);
    publish("late-replay:advance:" + std::to_string(base_time_ms), base_time_ms + 310000ULL, 101.0);
    publish("late-replay:event:" + std::to_string(base_time_ms), base_time_ms + 61000ULL, 99.0);
    producer.flush(std::chrono::seconds(10));
}

void assert_late_trade_replay(std::string_view brokers, std::string_view group, std::string_view expected_trade_id) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, "market.late.trades");
    std::size_t matches = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline && matches < 1U) {
        const auto record = consumer.poll(std::chrono::milliseconds(500));
        if (!record) continue;
        market::events::v1::LateTradeEvent event;
        if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size())))
            throw std::runtime_error("late replay output was not a protobuf event");
        if (event.trade_event_id() != expected_trade_id) continue;
        const auto expected_id = "bar-aggregator:late:" + event.source_topic() + ":" +
            std::to_string(event.source_partition()) + ":" + std::to_string(event.source_offset());
        if (event.metadata().event_id() != expected_id || event.source_topic() != kRawTopic ||
            event.source_key() != "XLK" || event.original_payload().empty()) {
            throw std::runtime_error("late replay output identity/source metadata was inconsistent");
        }
        ++matches;
    }
    if (matches != 1U) throw std::runtime_error("expected one durable late output intent after source-offset replay");
    const auto duplicate_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < duplicate_deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds(200));
        if (!record) continue;
        market::events::v1::LateTradeEvent event;
        if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size())))
            throw std::runtime_error("late replay output was not a protobuf event");
        if (event.trade_event_id() == expected_trade_id)
            throw std::runtime_error("acknowledged late intent was physically republished after source replay");
    }
    std::cout << "PASS: late output intent and occurrence identity survived publish-before-offset crash without republishing\n";
}

void republish_bars(arrakis::streaming::KafkaProducer& producer, const std::uint64_t base_time_ms) {
    for (const auto& symbol : arrakis::runtime::default_etf_universe()) {
        const auto start = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{static_cast<std::int64_t>(base_time_ms)}};
        const auto first = start + std::chrono::seconds(1);
        const auto last = start + std::chrono::minutes(4) + std::chrono::seconds(1);
        const arrakis::bar_aggregator::MarketBar bar{
            symbol + ":5m:" + std::to_string(kBaseTimeMs), symbol, "5m", start,
            start + std::chrono::minutes(5), 100.0, 104.0, 100.0, 104.0, 5.0, 5,
            first, last, true
        };
        const auto payload = arrakis::streaming::serialize_bar(bar);
        producer.publish(kFiveMinuteTopic, symbol, payload);
    }
    producer.flush(std::chrono::seconds(10));
}

void publish_malformed(arrakis::streaming::KafkaProducer& producer) {
    const auto payload = bytes("not-a-protobuf");
    producer.publish(kRawTopic, "integration-invalid", payload);
    producer.flush(std::chrono::seconds(10));
}

void publish_oversized_trade_id(arrakis::streaming::KafkaProducer& producer) {
    ::market::events::v1::TradeEvent event;
    event.mutable_metadata()->set_event_id(std::string(257, 'x'));
    event.mutable_metadata()->set_schema_version("trade-event-v1");
    event.set_symbol("XLK");
    event.set_source("finnhub");
    event.set_source_timestamp_unix_ms(1'700'000'000'000LL);
    event.set_price(100.0);
    event.set_volume(1.0);
    std::string encoded;
    if (!event.SerializeToString(&encoded)) throw std::runtime_error("failed to encode oversized-ID fixture");
    producer.publish(kRawTopic, "integration-oversized-id", bytes(encoded));
    producer.flush(std::chrono::seconds(10));
}

void publish_backpressure_probe(arrakis::streaming::KafkaProducer& producer) {
    producer.publish(kBackpressureTopic, "XLK", bytes("backpressure-fixture:first"));
    std::cout << "BACKPRESSURE_FIRST_QUEUED" << std::endl;
    producer.publish(kBackpressureTopic, "XLK", bytes("backpressure-fixture:second"));
    producer.flush(std::chrono::seconds(10));
    if (producer.queue_full_retries() == 0U) {
        throw std::runtime_error("broker outage did not exercise producer queue backpressure");
    }
    std::cout << "PASS: producer resumed after broker recovery and delivered both queued records\n";
}

void verify_backpressure_probe(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kBackpressureTopic);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::vector<std::string> observed;
    while (std::chrono::steady_clock::now() < deadline && observed.size() < 2U) {
        const auto record = consumer.poll(std::chrono::milliseconds(250));
        if (!record) continue;
        const std::string payload(reinterpret_cast<const char*>(record->payload.data()),
                                  record->payload.size());
        if (payload != "backpressure-fixture:first" && payload != "backpressure-fixture:second") {
            throw std::runtime_error("backpressure probe received an unexpected record");
        }
        observed.push_back(payload);
    }
    if (observed.size() != 2U || observed[0] != "backpressure-fixture:first" ||
        observed[1] != "backpressure-fixture:second") {
        throw std::runtime_error("backpressure probe did not deliver both records in order");
    }
    const auto idle_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < idle_deadline) {
        if (consumer.poll(std::chrono::milliseconds(100))) {
            throw std::runtime_error("backpressure probe produced a duplicate or unexpected extra record");
        }
    }
    std::cout << "PASS: both backpressure probe records arrived once and in order\n";
}

void publish_unsupported_symbol(arrakis::streaming::KafkaProducer& producer) {
    const arrakis::market::NormalizedTrade trade{
        "unsupported-symbol-event", "integration-fixture", "NOT_AN_ETF", 100.0, 1.0,
        kBaseTimeMs + 3600000ULL, {}, {}, receive_time_now_ms()
    };
    producer.publish(kRawTopic, trade.symbol, arrakis::streaming::serialize_trade(trade));
    producer.flush(std::chrono::seconds(10));
}

void assert_dead_letter(std::string_view brokers, std::string_view group,
                        std::string_view expected_key, std::string_view expected_error) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, "dead-letter.events");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds(500));
        if (!record) continue;
        market::events::v1::DeadLetterEvent event;
        if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size()))) {
            throw std::runtime_error("dead-letter record was not a protobuf event");
        }
        if (event.source_topic() == kRawTopic && event.source_key() == expected_key) {
            if (event.error_code() != expected_error || event.original_payload_bytes().empty() ||
                event.source_partition() < 0 || event.source_offset() < 0) {
                throw std::runtime_error("dead-letter event omitted original payload or source coordinates");
            }
            if (expected_error == "invalid_trade_event") {
                if (expected_key == "integration-invalid" && event.original_payload_bytes() != "not-a-protobuf") {
                    throw std::runtime_error("malformed dead-letter did not preserve its original payload");
                }
                if (expected_key == "integration-oversized-id") {
                    ::market::events::v1::TradeEvent rejected;
                    if (!rejected.ParseFromString(event.original_payload_bytes()) ||
                        rejected.metadata().event_id().size() != 257U) {
                        throw std::runtime_error("oversized-ID dead-letter did not preserve the complete protobuf payload");
                    }
                }
            } else {
                const auto trade = arrakis::streaming::deserialize_trade(bytes(event.original_payload_bytes()));
                if (trade.symbol != expected_key) {
                    throw std::runtime_error("unsupported-symbol dead-letter did not preserve its trade");
                }
            }
            std::cout << "PASS: source record was dead-lettered with payload and source coordinates\n";
            return;
        }
    }
    throw std::runtime_error("timed out waiting for malformed record in dead-letter topic");
}

void assert_dead_letter_replay_duplicate(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, "dead-letter.events");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::optional<std::string> event_id;
    std::optional<std::int32_t> source_partition;
    std::optional<std::int64_t> source_offset;
    std::size_t matching_records = 0;
    while (std::chrono::steady_clock::now() < deadline && matching_records < 2U) {
        const auto record = consumer.poll(std::chrono::milliseconds(500));
        if (!record) continue;
        market::events::v1::DeadLetterEvent event;
        if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size()))) {
            throw std::runtime_error("dead-letter replay record was not a protobuf event");
        }
        if (event.source_topic() != kRawTopic || event.source_key() != "integration-invalid") continue;
        if (event.error_code() != "invalid_trade_event" ||
            event.original_payload_bytes() != "not-a-protobuf" ||
            event.source_partition() < 0 || event.source_offset() < 0 ||
            event.metadata().event_id().empty()) {
            throw std::runtime_error("replayed dead-letter omitted its stable identity or source data");
        }
        if (!event_id) {
            event_id = event.metadata().event_id();
            source_partition = event.source_partition();
            source_offset = event.source_offset();
        } else if (*event_id != event.metadata().event_id() ||
                   *source_partition != event.source_partition() ||
                   *source_offset != event.source_offset()) {
            throw std::runtime_error("dead-letter replay changed the source event identity");
        }
        ++matching_records;
    }
    if (matching_records < 2U) {
        throw std::runtime_error("source event did not replay after DLQ publish before source commit");
    }
    std::cout << "PASS: DLQ publish-before-source-commit crash replayed the same source event\n";
}

void assert_late_trade_side_output(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, "market.late.trades");
    const auto expected_symbols = arrakis::runtime::default_etf_universe();
    std::unordered_set<std::string> observed_symbols;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline && observed_symbols.size() < expected_symbols.size()) {
        const auto record = consumer.poll(std::chrono::milliseconds(500));
        if (!record) continue;
        market::events::v1::LateTradeEvent event;
        if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size()))) {
            throw std::runtime_error("late-trade side output was not a protobuf event");
        }
        if (event.source_topic() != kRawTopic || event.source_key().empty() ||
            event.original_payload().empty() || event.source_partition() < 0 || event.source_offset() < 0 ||
            event.late_output_id().empty() || event.metadata().event_id() != event.late_output_id() ||
            event.finalized_window_end_unix_ms() <= event.finalized_window_start_unix_ms() ||
            event.watermark_unix_ms() < event.finalized_window_end_unix_ms()) {
            throw std::runtime_error("late-trade event omitted raw input, source coordinates or finalized-window context");
        }
        const auto source_trade = arrakis::streaming::deserialize_trade(bytes(event.original_payload()));
        const auto expected_event_id = "ordering-after-finalize:" + source_trade.symbol;
        if (source_trade.event_id != expected_event_id || event.source_key() != source_trade.symbol) {
            throw std::runtime_error("late-trade event did not preserve the expected source trade");
        }
        observed_symbols.insert(source_trade.symbol);
    }
    if (observed_symbols.size() != expected_symbols.size()) {
        throw std::runtime_error("timed out waiting for a finalized-window late-trade side output for every symbol");
    }
    std::cout << "PASS: late trades were routed to the dedicated side topic with raw input and source coordinates\n";
}

void count_raw_trades(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kRawTopic);
    const auto allowed_symbols = arrakis::runtime::default_etf_universe();
    const std::unordered_set<std::string> allowed(allowed_symbols.begin(), allowed_symbols.end());
    std::uint64_t raw_records = 0;
    std::uint64_t supported_trade_events = 0;
    bool observed_record = false;
    auto last_record = std::chrono::steady_clock::now();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds(250));
        if (record) {
            observed_record = true;
            last_record = std::chrono::steady_clock::now();
            ++raw_records;
            try {
                const auto trade = arrakis::streaming::deserialize_trade(record->payload);
                if (allowed.contains(trade.symbol)) ++supported_trade_events;
            } catch (const std::exception&) {
                // Malformed and unsupported messages do not increment the
                // aggregator's accepted-trade metric.
            }
        } else if (observed_record &&
                   std::chrono::steady_clock::now() - last_record >= std::chrono::seconds(2)) {
            std::cout << "PASS: raw_trade_records=" << raw_records
                      << " supported_trade_events=" << supported_trade_events << '\n';
            return;
        }
    }
    throw std::runtime_error(observed_record
        ? "raw-topic count did not reach an idle tail"
        : "raw-topic count did not receive any records");
}

void assert_spool_replay(std::string_view brokers, std::string_view group,
                         const std::string& fixture_path, const std::string& manifest_path) {
    std::ifstream fixture(fixture_path);
    std::string first_frame;
    if (!fixture || !std::getline(fixture, first_frame)) {
        throw std::runtime_error("could not read the Finnhub spool-replay fixture");
    }
    const auto frame = arrakis::market::parse_finnhub_frame(first_frame);
    std::unordered_set<std::string> fixture_content_ids;
    for (std::size_t index = 0; index < frame.trades.size(); ++index) {
        fixture_content_ids.insert(arrakis::market::normalize_trade(frame.trades[index], "finnhub", index).event_id);
    }
    if (fixture_content_ids.empty()) throw std::runtime_error("spool-replay fixture contains no trades");

    std::unordered_map<std::string, std::string> expected_spool_payloads;
    std::ifstream manifest(manifest_path);
    std::string line;
    while (std::getline(manifest, line)) {
        const auto separator = line.find('\t');
        if (separator == std::string::npos || separator == 0 || separator + 1U == line.size())
            throw std::runtime_error("invalid spool identity manifest row");
        if (!expected_spool_payloads.emplace(line.substr(0, separator), line.substr(separator + 1U)).second)
            throw std::runtime_error("duplicate occurrence in spool identity manifest");
    }
    if (!manifest.eof() || expected_spool_payloads.empty())
        throw std::runtime_error("could not read a nonempty spool identity manifest");

    arrakis::streaming::KafkaConsumer consumer(brokers, group, kRawTopic);
    std::unordered_map<std::string, std::uint64_t> spool_matches;
    std::unordered_set<std::string> fresh_fixture_ids;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    auto last_record = std::chrono::steady_clock::now();
    bool observed_record = false;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds(250));
        if (record) {
            observed_record = true;
            last_record = std::chrono::steady_clock::now();
            try {
                const auto trade = arrakis::streaming::deserialize_trade(record->payload);
                std::string payload_hex;
                constexpr char digits[] = "0123456789abcdef";
                payload_hex.reserve(record->payload.size() * 2U);
                for (const auto byte : record->payload) {
                    const auto value = std::to_integer<unsigned char>(byte);
                    payload_hex.push_back(digits[value >> 4U]);
                    payload_hex.push_back(digits[value & 0x0fU]);
                }
                if (const auto expected = expected_spool_payloads.find(trade.event_id);
                    expected != expected_spool_payloads.end() && expected->second == payload_hex) {
                    ++spool_matches[trade.event_id];
                }
                if (fixture_content_ids.contains(trade.legacy_content_event_id) &&
                    !expected_spool_payloads.contains(trade.event_id)) {
                    fresh_fixture_ids.insert(trade.event_id);
                }
            } catch (const std::exception&) {
            }
        } else if (observed_record &&
                   std::chrono::steady_clock::now() - last_record >= std::chrono::seconds(2)) {
            break;
        }
    }
    if (spool_matches.size() != expected_spool_payloads.size())
        throw std::runtime_error("Kafka did not receive every original spool occurrence with its exact serialized payload");
    for (const auto& [event_id, payload] : expected_spool_payloads) {
        (void)payload;
        if (spool_matches[event_id] != 1U)
            throw std::runtime_error("original spool occurrence was missing or appeared more than once");
    }
    if (fresh_fixture_ids.size() != fixture_content_ids.size())
        throw std::runtime_error("fresh fixture publications did not have distinct occurrence IDs for every content hash");
    std::cout << "PASS: " << expected_spool_payloads.size()
              << " original spool IDs and payloads preserved; " << fresh_fixture_ids.size()
              << " identical-content fixture trades used distinct occurrence IDs\n";
}

void assert_ingestion_ack_replay(std::string_view brokers, std::string_view group,
                                 const std::size_t expected_unique_records,
                                 const std::string& manifest_path) {
    std::unordered_map<std::string, std::string> expected_replay_payloads;
    std::ifstream manifest(manifest_path);
    std::string line;
    while (std::getline(manifest, line)) {
        const auto separator = line.find('\t');
        if (separator == std::string::npos || separator == 0U || separator + 1U == line.size())
            throw std::runtime_error("invalid spool identity manifest row");
        if (!expected_replay_payloads.emplace(line.substr(0, separator), line.substr(separator + 1U)).second)
            throw std::runtime_error("duplicate occurrence in spool identity manifest");
    }
    if (!manifest.eof() || expected_replay_payloads.empty())
        throw std::runtime_error("could not read nonempty acknowledgement-boundary spool manifest");

    const auto payload_hex = [](const std::vector<std::byte>& payload) {
        constexpr char digits[] = "0123456789abcdef";
        std::string result;
        result.reserve(payload.size() * 2U);
        for (const auto byte : payload) {
            const auto value = std::to_integer<unsigned char>(byte);
            result.push_back(digits[value >> 4U]);
            result.push_back(digits[value & 0x0fU]);
        }
        return result;
    };

    arrakis::streaming::KafkaConsumer consumer(brokers, group, kRawTopic);
    std::unordered_map<std::string, std::size_t> physical_count_by_id;
    std::unordered_map<std::string, std::string> first_payload_by_id;
    std::unordered_set<std::string> business_effect_ids;
    std::size_t physical_records = 0;
    const auto expected_physical_records = expected_unique_records + expected_replay_payloads.size();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    auto last_record = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() < deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds(250));
        if (!record) {
            if (physical_records == expected_physical_records &&
                std::chrono::steady_clock::now() - last_record >= std::chrono::seconds(2)) break;
            continue;
        }
        last_record = std::chrono::steady_clock::now();
        ++physical_records;
        const auto trade = arrakis::streaming::deserialize_trade(record->payload);
        const auto encoded_payload = payload_hex(record->payload);
        const auto [known_payload, inserted] = first_payload_by_id.emplace(trade.event_id, encoded_payload);
        if (!inserted && known_payload->second != encoded_payload)
            throw std::runtime_error("same occurrence ID was redelivered with a different serialized payload");
        ++physical_count_by_id[trade.event_id];
        business_effect_ids.insert(trade.event_id);
        if (const auto expected = expected_replay_payloads.find(trade.event_id);
            expected != expected_replay_payloads.end() && expected->second != encoded_payload)
            throw std::runtime_error("spooled occurrence did not retain its exact serialized payload after restart");
    }

    if (physical_records != expected_physical_records)
        throw std::runtime_error("Kafka physical record count did not match the expected single replay");
    if (business_effect_ids.size() != expected_unique_records)
        throw std::runtime_error("idempotent downstream contribution count differs from unique occurrence count");
    for (const auto& [event_id, payload] : expected_replay_payloads) {
        (void)payload;
        if (physical_count_by_id[event_id] != 2U)
            throw std::runtime_error("ack-boundary occurrence was not physically redelivered exactly once");
    }
    for (const auto& [event_id, count] : physical_count_by_id) {
        const auto expected_count = expected_replay_payloads.contains(event_id) ? 2U : 1U;
        if (count != expected_count)
            throw std::runtime_error("unexpected duplicate/missing physical delivery for occurrence " + event_id);
    }
    std::cout << "PASS: physical_records=" << physical_records
              << " replayed_occurrences=" << expected_replay_payloads.size()
              << " idempotent_business_effects=" << business_effect_ids.size() << '\n';
}

void write_spool_manifest(const std::string& spool_directory, const std::string& manifest_path) {
    arrakis::market::TradeSpool spool(spool_directory, 200000, 268435456);
    std::ofstream output(manifest_path, std::ios::trunc);
    if (!output) throw std::runtime_error("could not create spool identity manifest");
    constexpr char digits[] = "0123456789abcdef";
    for (const auto& record : spool.pending_records()) {
        const auto trade = arrakis::streaming::deserialize_trade(record.payload);
        output << trade.event_id << '\t';
        for (const auto byte : record.payload) {
            const auto value = std::to_integer<unsigned char>(byte);
            output << digits[value >> 4U] << digits[value & 0x0fU];
        }
        output << '\n';
    }
    output.flush();
    if (!output || spool.pending_records().empty())
        throw std::runtime_error("spool identity manifest was empty or could not be written");
    std::cout << "PASS: captured " << spool.pending_records().size()
              << " pending occurrence IDs and exact serialized payloads\n";
}

void rebalance_probe(std::string_view brokers, std::string_view group, std::chrono::seconds duration) {
    bool observed_assignment = false;
    std::uint64_t records_consumed = 0;
    {
        arrakis::streaming::KafkaConsumer consumer(brokers, group, kRawTopic);
        const auto deadline = std::chrono::steady_clock::now() + duration;
        while (std::chrono::steady_clock::now() < deadline) {
            if (consumer.poll(std::chrono::milliseconds(250))) ++records_consumed;
            const bool assigned = consumer.assigned();
            if (assigned && !observed_assignment) {
                observed_assignment = true;
                std::cout << "REBALANCE_PROBE_READY" << std::endl;
            }
        }
    }
    if (!observed_assignment) throw std::runtime_error("rebalance probe never received a partition assignment");
    std::cout << "PASS: temporary group member left without committing; records consumed=" << records_consumed << '\n';
}

void rebalance_commit_probe(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer primary(brokers, group, kRawTopic);
    std::vector<std::int32_t> initial_assignment;
    std::optional<arrakis::streaming::KafkaRecord> first_record;
    const auto initial_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    while (std::chrono::steady_clock::now() < initial_deadline &&
           (initial_assignment.empty() || !first_record)) {
        if (const auto record = primary.poll(std::chrono::milliseconds(100))) first_record = record;
        initial_assignment = primary.assigned_partitions();
    }
    if (initial_assignment.empty() || !first_record) {
        throw std::runtime_error("primary consumer did not receive assignment and fixture record");
    }

    arrakis::streaming::KafkaConsumer secondary(brokers, group, kRawTopic);
    std::vector<std::int32_t> primary_assignment;
    std::vector<std::int32_t> secondary_assignment;
    const auto rebalance_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    while (std::chrono::steady_clock::now() < rebalance_deadline) {
        static_cast<void>(primary.poll(std::chrono::milliseconds(100)));
        static_cast<void>(secondary.poll(std::chrono::milliseconds(100)));
        primary_assignment = primary.assigned_partitions();
        secondary_assignment = secondary.assigned_partitions();
        if (!primary_assignment.empty() && !secondary_assignment.empty() &&
            primary_assignment.size() < initial_assignment.size()) {
            break;
        }
    }
    if (secondary_assignment.empty() || primary_assignment.size() >= initial_assignment.size()) {
        throw std::runtime_error("second member did not cause a visible partition reassignment");
    }

    const auto lost_partition = std::find_if(
        initial_assignment.begin(), initial_assignment.end(), [&](const std::int32_t partition) {
            return std::find(primary_assignment.begin(), primary_assignment.end(), partition) ==
                primary_assignment.end();
        });
    if (lost_partition == initial_assignment.end()) {
        throw std::runtime_error("rebalanced primary consumer did not lose a partition");
    }
    const auto lost_next_offset = first_record->partition == *lost_partition
        ? first_record->offset + 1
        : 0;
    if (primary.commit_position(kRawTopic, *lost_partition, lost_next_offset)) {
        throw std::runtime_error("consumer committed an offset for a partition it no longer owns");
    }
    if (primary.commit_deferrals() == 0) {
        throw std::runtime_error("unowned partition commit was not recorded as deferred");
    }

    bool acknowledged_owned_commit = false;
    if (std::find(primary_assignment.begin(), primary_assignment.end(), first_record->partition) !=
        primary_assignment.end()) {
        acknowledged_owned_commit = primary.commit(*first_record);
    }
    const auto owned_commit_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!acknowledged_owned_commit && std::chrono::steady_clock::now() < owned_commit_deadline) {
        const auto record = primary.poll(std::chrono::milliseconds(100));
        if (!record) continue;
        const auto current_assignment = primary.assigned_partitions();
        if (std::find(current_assignment.begin(), current_assignment.end(), record->partition) ==
            current_assignment.end()) {
            continue;
        }
        acknowledged_owned_commit = primary.commit(*record);
    }
    if (!acknowledged_owned_commit) {
        throw std::runtime_error("commit of a record on a currently assigned partition was not acknowledged");
    }
    std::cout << "PASS: synchronous commit acknowledged an owned partition and deferred a revoked partition\n";
}

void prepare_offset_retention_gap(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kRetentionTopic);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds(250));
        if (!record) continue;
        if (!consumer.commit(*record)) {
            throw std::runtime_error("consumer did not synchronously commit the retention fixture offset");
        }
        std::cout << record->partition << ' ' << arrakis::streaming::checked_next_offset(
            arrakis::streaming::checked_next_offset(record->offset)) << '\n';
        return;
    }
    throw std::runtime_error("consumer timed out before preparing a retention-gap fixture");
}

void assert_offset_retention_gap_rejected(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kRetentionTopic);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    try {
        while (std::chrono::steady_clock::now() < deadline) {
            if (consumer.poll(std::chrono::milliseconds(250))) {
                throw std::runtime_error("consumer returned data after its committed offset expired");
            }
        }
    } catch (const std::exception& error) {
        if (std::string_view{error.what()}.find("outside retained offset range") != std::string_view::npos) {
            std::cout << "PASS: consumer failed closed when its committed offset expired from retention\n";
            return;
        }
        throw;
    }
    throw std::runtime_error("consumer did not reject the committed offset outside retention");
}

void prepare_physical_retention_gap(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kPhysicalRetentionTopic);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto record = consumer.poll(std::chrono::milliseconds{250});
        if (!record) continue;
        if (!consumer.commit(*record)) {
            throw std::runtime_error("consumer did not synchronously commit the physical-retention fixture offset");
        }
        std::cout << "PASS: committed an offset inside the first physical-retention segment\n";
        return;
    }
    throw std::runtime_error("consumer timed out before preparing a physical-retention fixture");
}

void assert_physical_retention_gap_rejected(std::string_view brokers, std::string_view group) {
    arrakis::streaming::KafkaConsumer consumer(brokers, group, kPhysicalRetentionTopic);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
    try {
        while (std::chrono::steady_clock::now() < deadline) {
            if (consumer.poll(std::chrono::milliseconds{250})) {
                throw std::runtime_error("consumer returned data after its segment expired from time retention");
            }
        }
    } catch (const std::exception& error) {
        if (std::string_view{error.what()}.find("outside retained offset range") != std::string_view::npos) {
            std::cout << "PASS: time-based segment retention advanced the log start beyond the committed offset\n";
            return;
        }
        throw;
    }
    throw std::runtime_error("time-based Kafka retention did not make the committed offset stale");
}
}

int main(int argc, char** argv) {
    try {
    if (argc < 3) throw std::invalid_argument("usage: market-stream-fixture MODE BROKERS [BASE_TIME_MS|CONSUMER_GROUP]");
        const std::string_view mode(argv[1]);
        const std::string_view brokers(argv[2]);
        if (mode == "publish-aborted-transaction") {
            publish_aborted_transaction(brokers);
            return 0;
        }
        if (mode == "assert-transaction-visibility") {
            assert_transaction_visibility(brokers);
            return 0;
        }
        if (mode == "assert-delivery-observer") {
            assert_delivery_observer_is_not_transport_failure(brokers);
            return 0;
        }
        if (mode == "assert-dead-letter") {
            if (argc != 4 && argc != 6) {
                throw std::invalid_argument("assert-dead-letter requires a group and optional expected key/code");
            }
            assert_dead_letter(brokers, argv[3], argc == 6 ? argv[4] : "integration-invalid",
                               argc == 6 ? argv[5] : "invalid_trade_event");
            return 0;
        }
        if (mode == "publish-oversized-trade-id") {
            arrakis::streaming::KafkaProducer producer(brokers, "market-stream-fixture-v1");
            publish_oversized_trade_id(producer);
            std::cout << "PASS: published oversized trade identity fixture\n";
            return 0;
        }
        if (mode == "assert-dead-letter-replay") {
            if (argc != 4) {
                throw std::invalid_argument("assert-dead-letter-replay requires a unique consumer group");
            }
            assert_dead_letter_replay_duplicate(brokers, argv[3]);
            return 0;
        }
        if (mode == "assert-late-trades") {
            if (argc != 4) throw std::invalid_argument("assert-late-trades requires a unique consumer group");
            assert_late_trade_side_output(brokers, argv[3]);
            return 0;
        }
        if (mode == "assert-late-replay") {
            if (argc != 5) throw std::invalid_argument("assert-late-replay requires a group and expected trade occurrence ID");
            assert_late_trade_replay(brokers, argv[3], argv[4]);
            return 0;
        }
        if (mode == "publish-capture") {
            if (argc != 5 && argc != 6) throw std::invalid_argument("publish-capture requires a capture path, replay factor and optional topic");
            const double speed = std::stod(argv[4]);
            if (!std::isfinite(speed) || speed <= 0.0) throw std::invalid_argument("replay factor must be finite and positive");
            publish_capture(brokers, argv[3], speed, argc == 6 ? std::string_view(argv[5]) : kRawTopic);
            return 0;
        }
        if (mode == "assert-capture-occurrences") {
            if (argc != 7) throw std::invalid_argument("assert-capture-occurrences requires a group, session ID, replay factor, and capture path");
            const double speed = std::stod(argv[5]);
            if (!std::isfinite(speed) || speed <= 0.0) throw std::invalid_argument("replay factor must be finite and positive");
            assert_capture_occurrences(brokers, argv[3], argv[4], speed, argv[6]);
            return 0;
        }
        if (mode == "pack-capture") {
            if (argc != 7) throw std::invalid_argument("pack-capture requires input JSONL, output path, source and session ID");
            arrakis::capture::pack_jsonl(argv[3], argv[4], argv[5], argv[6]);
            return 0;
        }
        if (mode == "count-raw-trades") {
            if (argc != 4) throw std::invalid_argument("count-raw-trades requires a unique consumer group");
            count_raw_trades(brokers, argv[3]);
            return 0;
        }
        if (mode == "assert-spool-replay") {
            if (argc != 6) throw std::invalid_argument("assert-spool-replay requires a group, fixture path and spool manifest");
            assert_spool_replay(brokers, argv[3], argv[4], argv[5]);
            return 0;
        }
        if (mode == "assert-ingestion-ack-replay") {
            if (argc != 6) throw std::invalid_argument(
                "assert-ingestion-ack-replay requires group, unique record count and spool manifest");
            const auto expected_unique = static_cast<std::size_t>(std::stoull(argv[4]));
            assert_ingestion_ack_replay(brokers, argv[3], expected_unique, argv[5]);
            return 0;
        }
        if (mode == "capture-spool-manifest") {
            if (argc != 5) throw std::invalid_argument("capture-spool-manifest requires spool directory and output path");
            write_spool_manifest(argv[3], argv[4]);
            return 0;
        }
        if (mode == "rebalance-probe") {
            if (argc != 5) throw std::invalid_argument("rebalance-probe requires group and duration seconds");
            rebalance_probe(brokers, argv[3], std::chrono::seconds{std::stoll(argv[4])});
            return 0;
        }
        if (mode == "rebalance-commit-probe") {
            if (argc != 4) throw std::invalid_argument("rebalance-commit-probe requires a unique consumer group");
            rebalance_commit_probe(brokers, argv[3]);
            return 0;
        }
        if (mode == "prepare-offset-retention-gap") {
            if (argc != 4) throw std::invalid_argument("prepare-offset-retention-gap requires a unique consumer group");
            prepare_offset_retention_gap(brokers, argv[3]);
            return 0;
        }
        if (mode == "assert-offset-retention-gap-rejected") {
            if (argc != 4) throw std::invalid_argument("assert-offset-retention-gap-rejected requires a unique consumer group");
            assert_offset_retention_gap_rejected(brokers, argv[3]);
            return 0;
        }
        if (mode == "prepare-physical-retention-gap") {
            if (argc != 4) throw std::invalid_argument("prepare-physical-retention-gap requires a unique consumer group");
            prepare_physical_retention_gap(brokers, argv[3]);
            return 0;
        }
        if (mode == "assert-physical-retention-gap-rejected") {
            if (argc != 4) throw std::invalid_argument("assert-physical-retention-gap-rejected requires a unique consumer group");
            assert_physical_retention_gap_rejected(brokers, argv[3]);
            return 0;
        }
        if (mode == "verify-backpressure-probe") {
            if (argc != 4) throw std::invalid_argument("verify-backpressure-probe requires a unique consumer group");
            verify_backpressure_probe(brokers, argv[3]);
            return 0;
        }
        arrakis::streaming::KafkaProducer producer(brokers, "market-stream-fixture-v1");
        if (mode == "publish-trades") {
            const auto base_time_ms = argc >= 4 ? std::stoull(argv[3]) : kBaseTimeMs;
            publish_trades(producer, base_time_ms);
        }
        else if (mode == "publish-trades-with-carry") {
            const auto base_time_ms = argc >= 4 ? std::stoull(argv[3]) : kBaseTimeMs;
            publish_trades(producer, base_time_ms, true);
        }
        else if (mode == "publish-ordering-trades") {
            if (argc != 4) throw std::invalid_argument("publish-ordering-trades requires a base event time in ms");
            publish_ordering_trades(producer, std::stoull(argv[3]));
        }
        else if (mode == "publish-single-late") {
            if (argc != 4) throw std::invalid_argument("publish-single-late requires a base event time in ms");
            publish_single_late_trade(producer, std::stoull(argv[3]));
        }
        else if (mode == "republish-bars") {
            const auto base_time_ms = argc >= 4 ? std::stoull(argv[3]) : kBaseTimeMs;
            republish_bars(producer, base_time_ms);
        }
        else if (mode == "publish-malformed") publish_malformed(producer);
        else if (mode == "publish-unsupported-symbol") publish_unsupported_symbol(producer);
        else if (mode == "publish-offset-retention-records") {
            for (int index = 0; index < 5; ++index) {
                const auto payload = bytes("retention-fixture:" + std::to_string(index));
                producer.publish(kRetentionTopic, "XLK", payload);
            }
        }
        else if (mode == "publish-physical-retention-initial") {
            for (int index = 0; index < 2; ++index) {
                const auto payload = bytes("physical-retention-fixture:" + std::to_string(index));
                producer.publish(kPhysicalRetentionTopic, "XLK", payload);
            }
        }
        else if (mode == "publish-physical-retention-roll") {
            const auto payload = bytes("physical-retention-fixture:roll");
            producer.publish(kPhysicalRetentionTopic, "XLK", payload);
        }
        else if (mode == "publish-backpressure-probe") publish_backpressure_probe(producer);
        else throw std::invalid_argument("unsupported market stream fixture mode");
        producer.flush(std::chrono::seconds{10});
        std::cout << "PASS: published " << mode << " fixture\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "market-stream-fixture: " << error.what() << '\n';
        return 1;
    }
}
