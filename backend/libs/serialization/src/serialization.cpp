#include "arrakis/serialization/serialization.hpp"

#include "market_bar.pb.h"
#include "late_trade_event.pb.h"
#include "dead_letter_event.pb.h"
#include "trade_event.pb.h"

#include <chrono>
#include <stdexcept>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <limits>
#include <cmath>

namespace arrakis::streaming {
namespace {
constexpr std::size_t kMaxSourceBytes = 128;
constexpr std::size_t kMaxSymbolBytes = 32;
constexpr std::size_t kMaxEventIdBytes = 256;
constexpr std::size_t kMaxCorrelationIdBytes = 256;
constexpr std::size_t kMaxLoadSourceBytes = 64;
constexpr std::size_t kMaxConditionCount = 32;
constexpr std::size_t kMaxConditionBytes = 128;
constexpr std::size_t kMaxConditionTotalBytes = 512;

bool bounded_trade_strings(const market::NormalizedTrade& trade) {
    if (trade.event_id.empty() || trade.event_id.size() > kMaxEventIdBytes ||
        trade.source.size() > kMaxSourceBytes || trade.symbol.empty() || trade.symbol.size() > kMaxSymbolBytes ||
        trade.source_occurrence_id.size() > kMaxEventIdBytes ||
        trade.legacy_content_event_id.size() > kMaxEventIdBytes ||
        trade.correlation_id.size() > kMaxCorrelationIdBytes || trade.load_source.size() > kMaxLoadSourceBytes ||
        trade.conditions.size() > kMaxConditionCount) return false;
    std::size_t total = 0;
    for (const auto& condition : trade.conditions) {
        if (condition.size() > kMaxConditionBytes || condition.size() > kMaxConditionTotalBytes - total) return false;
        total += condition.size();
    }
    return true;
}

template <typename Message>
std::vector<std::byte> encode(const Message& message) {
    std::string bytes;
    if (!message.SerializeToString(&bytes)) throw std::runtime_error("protobuf serialization failed");
    std::vector<std::byte> result(bytes.size());
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
}

std::string hex_encode(std::span<const std::byte> bytes) {
    std::ostringstream encoded;
    encoded << "hex:" << std::hex << std::setfill('0');
    for (const auto byte : bytes) {
        encoded << std::setw(2) << std::to_integer<unsigned int>(byte);
    }
    return encoded.str();
}
}

std::vector<std::byte> serialize_trade(const market::NormalizedTrade& trade) {
    if (!bounded_trade_strings(trade) || trade.source_timestamp_unix_ms == 0U ||
        trade.source_timestamp_unix_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        trade.received_timestamp_unix_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        !std::isfinite(trade.price) || trade.price <= 0.0 ||
        !std::isfinite(trade.volume) || trade.volume < 0.0 ||
        !std::isfinite(trade.replay_factor) || trade.replay_factor <= 0.0) {
        throw std::invalid_argument("NormalizedTrade contains values outside the TradeEvent domain");
    }
    if (!trade.source_occurrence_id.empty() && trade.event_id != trade.source_occurrence_id)
        throw std::invalid_argument("TradeEvent event_id must equal the source occurrence ID when present");
    ::market::events::v1::TradeEvent message;
    auto* metadata = message.mutable_metadata();
    metadata->set_event_id(trade.event_id);
    metadata->set_event_time_unix_ms(static_cast<std::int64_t>(trade.source_timestamp_unix_ms));
    metadata->set_produced_time_unix_ms(static_cast<std::int64_t>(trade.received_timestamp_unix_ms));
    metadata->set_producer("finnhub-ingestion-v1");
    metadata->set_schema_version("trade-event-v1");
    metadata->set_correlation_id(trade.correlation_id);
    message.set_symbol(trade.symbol); message.set_price(trade.price); message.set_volume(trade.volume);
    message.set_source_timestamp_unix_ms(static_cast<std::int64_t>(trade.source_timestamp_unix_ms));
    message.set_received_timestamp_unix_ms(static_cast<std::int64_t>(trade.received_timestamp_unix_ms));
    message.set_source(trade.source);
    for (const auto& condition : trade.conditions) message.add_trade_conditions(condition);
    message.set_source_occurrence_id(trade.source_occurrence_id);
    message.set_legacy_content_event_id(trade.legacy_content_event_id.empty() ? trade.event_id : trade.legacy_content_event_id);
    message.set_load_source(trade.load_source);
    message.set_replay_factor(trade.replay_factor);
    if (trade.capture_receive_timestamp_unix_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        trade.replay_started_at_unix_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        trade.replay_offset_ns < 0) {
        throw std::invalid_argument("TradeEvent replay timestamp/offset is outside its wire range");
    }
    message.set_capture_receive_timestamp_unix_ms(static_cast<std::int64_t>(trade.capture_receive_timestamp_unix_ms));
    message.set_replay_started_at_unix_ms(static_cast<std::int64_t>(trade.replay_started_at_unix_ms));
    message.set_replay_offset_ns(trade.replay_offset_ns);
    if (trade.source_clock_domain.size() > 256U ||
        (trade.source_receive_monotonic_ns != 0U && trade.source_clock_domain.empty()))
        throw std::invalid_argument("TradeEvent source receive clock provenance is invalid");
    message.set_source_receive_monotonic_ns(trade.source_receive_monotonic_ns);
    message.set_source_clock_domain(trade.source_clock_domain);
    return encode(message);
}

market::NormalizedTrade deserialize_trade(std::span<const std::byte> bytes) {
    ::market::events::v1::TradeEvent message;
    if (!message.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) throw std::runtime_error("invalid TradeEvent protobuf");
    if (!message.has_metadata() || message.metadata().event_id().empty() || message.symbol().empty()) throw std::runtime_error("TradeEvent missing identity");
    // Empty schema versions are accepted for pre-versioned legacy records;
    // any explicit version must be the supported semantic contract.
    if (!message.metadata().schema_version().empty() &&
        message.metadata().schema_version() != "trade-event-v1")
        throw std::runtime_error("unsupported TradeEvent schema version");
    if (message.metadata().event_id().size() > kMaxEventIdBytes || message.symbol().size() > kMaxSymbolBytes ||
        message.source().size() > kMaxSourceBytes || message.source_occurrence_id().size() > kMaxEventIdBytes ||
        message.legacy_content_event_id().size() > kMaxEventIdBytes ||
        message.metadata().correlation_id().size() > kMaxCorrelationIdBytes ||
        message.load_source().size() > kMaxLoadSourceBytes ||
        message.trade_conditions_size() > static_cast<int>(kMaxConditionCount))
        throw std::runtime_error("TradeEvent identity or annotation exceeds the supported bound");
    std::size_t condition_bytes = 0;
    for (const auto& condition : message.trade_conditions()) {
        if (condition.size() > kMaxConditionBytes || condition.size() > kMaxConditionTotalBytes - condition_bytes)
            throw std::runtime_error("TradeEvent condition values exceed the supported byte limit");
        condition_bytes += condition.size();
    }
    if (message.source_timestamp_unix_ms() <= 0 || message.received_timestamp_unix_ms() < 0 ||
        !std::isfinite(message.price()) || message.price() <= 0.0 ||
        !std::isfinite(message.volume()) || message.volume() < 0.0) {
        throw std::runtime_error("TradeEvent contains invalid timestamp, price, or volume");
    }
    market::NormalizedTrade result;
    result.event_id = message.metadata().event_id(); result.source = message.source(); result.symbol = message.symbol();
    result.price = message.price(); result.volume = message.volume();
    result.source_timestamp_unix_ms = static_cast<std::uint64_t>(message.source_timestamp_unix_ms());
    result.received_timestamp_unix_ms = static_cast<std::uint64_t>(message.received_timestamp_unix_ms());
    result.conditions.assign(message.trade_conditions().begin(), message.trade_conditions().end());
    result.source_occurrence_id = message.source_occurrence_id();
    result.legacy_content_event_id = message.legacy_content_event_id().empty()
        ? result.event_id : message.legacy_content_event_id();
    result.load_source = message.load_source().empty() ? result.source : message.load_source();
    result.replay_factor = message.replay_factor() == 0.0 ? 1.0 : message.replay_factor();
    if (message.capture_receive_timestamp_unix_ms() < 0 || message.replay_started_at_unix_ms() < 0 ||
        message.replay_offset_ns() < 0) {
        throw std::runtime_error("TradeEvent replay provenance timestamps/offset are invalid");
    }
    result.capture_receive_timestamp_unix_ms = static_cast<std::uint64_t>(message.capture_receive_timestamp_unix_ms());
    result.replay_started_at_unix_ms = static_cast<std::uint64_t>(message.replay_started_at_unix_ms());
    result.replay_offset_ns = message.replay_offset_ns();
    if (message.source_clock_domain().size() > 256U ||
        (message.source_receive_monotonic_ns() != 0U && message.source_clock_domain().empty()))
        throw std::runtime_error("TradeEvent source receive clock provenance is invalid");
    result.source_receive_monotonic_ns = message.source_receive_monotonic_ns();
    result.source_clock_domain = message.source_clock_domain();
    if (!std::isfinite(result.replay_factor) || result.replay_factor <= 0.0)
        throw std::runtime_error("TradeEvent replay factor must be finite and positive");
    if (!result.source_occurrence_id.empty() && result.event_id != result.source_occurrence_id)
        throw std::runtime_error("TradeEvent metadata ID disagrees with its source occurrence ID");
    return result;
}

std::vector<std::byte> serialize_bar(const bar_aggregator::MarketBar& bar) {
    ::market::events::v1::MarketBar message;
    auto* metadata = message.mutable_metadata(); metadata->set_event_id(bar.event_id); metadata->set_event_time_unix_ms(bar.bar_end.time_since_epoch().count());
    metadata->set_producer("bar-aggregator-v1"); metadata->set_schema_version("market-bar-v1");
    message.set_symbol(bar.symbol); message.set_interval(bar.interval); message.set_bar_start_unix_ms(bar.bar_start.time_since_epoch().count());
    message.set_bar_end_unix_ms(bar.bar_end.time_since_epoch().count()); message.set_open(bar.open); message.set_high(bar.high); message.set_low(bar.low);
    message.set_close(bar.close); message.set_volume(bar.volume); message.set_trade_count(bar.trade_count);
    message.set_first_trade_timestamp_unix_ms(bar.first_trade_time.time_since_epoch().count()); message.set_last_trade_timestamp_unix_ms(bar.last_trade_time.time_since_epoch().count());
    message.set_finalized(bar.finalized);
    message.set_source_min_received_timestamp_unix_ms(
        static_cast<std::int64_t>(bar.source_min_received_timestamp_unix_ms));
    message.set_source_max_received_timestamp_unix_ms(
        static_cast<std::int64_t>(bar.source_max_received_timestamp_unix_ms));
    return encode(message);
}

bar_aggregator::MarketBar deserialize_bar(std::span<const std::byte> bytes) {
    ::market::events::v1::MarketBar message;
    if (!message.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) throw std::runtime_error("invalid MarketBar protobuf");
    if (message.symbol().empty() || !message.has_metadata()) throw std::runtime_error("MarketBar missing symbol or metadata");
    if (message.metadata().schema_version() != "market-bar-v1") throw std::runtime_error("unsupported MarketBar schema version");
    const auto source_min_received = message.source_min_received_timestamp_unix_ms();
    const auto source_max_received = message.source_max_received_timestamp_unix_ms();
    if (source_min_received < 0 || source_max_received < 0 ||
        ((source_min_received == 0) != (source_max_received == 0)) ||
        (source_min_received > 0 && source_min_received > source_max_received)) {
        throw std::runtime_error("MarketBar source receive-time bounds are invalid");
    }
    bar_aggregator::MarketBar result;
    result.event_id = message.metadata().event_id(); result.symbol = message.symbol(); result.interval = message.interval();
    result.bar_start = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{message.bar_start_unix_ms()}};
    result.bar_end = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{message.bar_end_unix_ms()}};
    result.open = message.open(); result.high = message.high(); result.low = message.low(); result.close = message.close(); result.volume = message.volume(); result.trade_count = message.trade_count();
    result.first_trade_time = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{message.first_trade_timestamp_unix_ms()}};
    result.last_trade_time = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{message.last_trade_timestamp_unix_ms()}};
    result.finalized = message.finalized();
    result.source_min_received_timestamp_unix_ms = static_cast<std::uint64_t>(source_min_received);
    result.source_max_received_timestamp_unix_ms = static_cast<std::uint64_t>(source_max_received);
    return result;
}

std::vector<std::byte> serialize_late_trade(
    const market::NormalizedTrade& trade, std::string_view reason,
    std::string_view source_topic, std::int32_t source_partition,
    std::int64_t source_offset, std::string_view source_key,
    std::span<const std::byte> original_payload,
    std::int64_t finalized_window_start_ms, std::int64_t finalized_window_end_ms,
    std::int64_t watermark_ms) {
    ::market::events::v1::LateTradeEvent message;
    const auto late_output_id = "bar-aggregator:late:" + std::string(source_topic) + ":" +
        std::to_string(source_partition) + ":" + std::to_string(source_offset);
    const auto produced_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    auto* metadata = message.mutable_metadata(); metadata->set_event_id(late_output_id); metadata->set_event_time_unix_ms(static_cast<std::int64_t>(trade.source_timestamp_unix_ms)); metadata->set_produced_time_unix_ms(produced_time_ms); metadata->set_producer("bar-aggregator-v1"); metadata->set_schema_version("late-trade-v2"); metadata->set_correlation_id(trade.correlation_id);
    message.set_symbol(trade.symbol); message.set_trade_event_id(trade.event_id); message.set_source_timestamp_unix_ms(static_cast<std::int64_t>(trade.source_timestamp_unix_ms)); message.set_reason(std::string(reason));
    message.set_original_payload(reinterpret_cast<const char*>(original_payload.data()), original_payload.size());
    message.set_source_topic(std::string(source_topic)); message.set_source_partition(source_partition);
    message.set_source_offset(source_offset); message.set_source_key(std::string(source_key));
    message.set_late_output_id(late_output_id);
    message.set_finalized_window_start_unix_ms(finalized_window_start_ms);
    message.set_finalized_window_end_unix_ms(finalized_window_end_ms);
    message.set_watermark_unix_ms(watermark_ms);
    message.set_source_occurrence_id(trade.source_occurrence_id);
    message.set_legacy_content_event_id(trade.legacy_content_event_id.empty() ? trade.event_id : trade.legacy_content_event_id);
    return encode(message);
}

bool same_late_trade(std::span<const std::byte> left, std::span<const std::byte> right) {
    const auto stable_content = [](std::span<const std::byte> bytes, std::string& content) {
        ::market::events::v1::LateTradeEvent message;
        if (!message.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) return false;
        message.mutable_metadata()->clear_produced_time_unix_ms();
        message.clear_watermark_unix_ms();
        return message.SerializeToString(&content);
    };
    std::string left_content;
    std::string right_content;
    return stable_content(left, left_content) && stable_content(right, right_content) && left_content == right_content;
}

std::vector<std::byte> serialize_dead_letter(std::string_view service, std::span<const std::byte> original,
                                             std::string_view code, std::string_view description,
                                             std::int64_t received_time_ms, std::string_view source_topic,
                                             std::int32_t source_partition, std::int64_t source_offset,
                                             std::string_view source_key) {
    ::market::events::v1::DeadLetterEvent message;
    auto* metadata = message.mutable_metadata();
    metadata->set_event_time_unix_ms(received_time_ms);
    metadata->set_producer(std::string(service));
    metadata->set_schema_version("dead-letter-v2");
    if (!source_topic.empty() && source_partition >= 0 && source_offset >= 0) {
        metadata->set_event_id(std::string(service) + ":dead-letter:" + std::string(source_topic) + ":" +
                               std::to_string(source_partition) + ":" + std::to_string(source_offset));
    } else {
        metadata->set_event_id(std::string(service) + ":dead-letter:" + std::to_string(received_time_ms));
    }
    message.set_source_service(std::string(service));
    message.set_original_payload(hex_encode(original));
    message.set_original_payload_bytes(reinterpret_cast<const char*>(original.data()), original.size());
    message.set_error_code(std::string(code));
    message.set_error_description(std::string(description));
    message.set_received_timestamp_unix_ms(received_time_ms);
    message.set_source_topic(std::string(source_topic));
    message.set_source_partition(source_partition);
    message.set_source_offset(source_offset);
    message.set_source_key(std::string(source_key));
    return encode(message);
}
}
