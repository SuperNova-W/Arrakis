#include "arrakis/market/normalization.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace arrakis::market {
namespace {
constexpr std::size_t kMaxSourceBytes = 128;
constexpr std::size_t kMaxSymbolBytes = 32;
constexpr std::size_t kMaxOccurrenceIdBytes = 256;
constexpr std::size_t kMaxConditionCount = 32;
constexpr std::size_t kMaxConditionBytes = 128;
constexpr std::size_t kMaxConditionTotalBytes = 512;

std::string normalized_symbol(std::string_view input) {
    std::size_t first = 0;
    while (first < input.size() && std::isspace(static_cast<unsigned char>(input[first])) != 0) ++first;
    std::size_t last = input.size();
    while (last > first && std::isspace(static_cast<unsigned char>(input[last - 1])) != 0) --last;
    std::string result(input.substr(first, last - first));
    if (result.size() > kMaxSymbolBytes) throw std::runtime_error("trade symbol exceeds its supported length");
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return result;
}
std::string number(double value) { std::ostringstream stream; stream << std::setprecision(15) << value; return stream.str(); }
std::string sha256_hex(std::string_view value) {
    unsigned char digest[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto byte : digest) output << std::setw(2) << static_cast<unsigned int>(byte);
    return output.str();
}
void append_field(std::string& target, std::string_view value) {
    target += std::to_string(value.size());
    target.push_back(':');
    target.append(value);
    target.push_back('|');
}
}

std::string semantic_trade_sha256(const NormalizedTrade& trade) {
    std::string canonical{"trade-semantic-v1|"};
    append_field(canonical, trade.source);
    append_field(canonical, trade.symbol);
    append_field(canonical, std::to_string(trade.source_timestamp_unix_ms));
    append_field(canonical, std::to_string(std::bit_cast<std::uint64_t>(trade.price)));
    const double canonical_volume = trade.volume == 0.0 ? 0.0 : trade.volume;
    append_field(canonical, std::to_string(std::bit_cast<std::uint64_t>(canonical_volume)));
    for (const auto& condition : trade.conditions) append_field(canonical, condition);
    return sha256_hex(canonical);
}

NormalizedTrade normalize_trade(const TradeEvent& trade, std::string_view source, std::size_t sequence) {
    if (source.empty() || source.size() > kMaxSourceBytes)
        throw std::runtime_error("trade source is empty or exceeds its supported length");
    if (trade.conditions.size() > kMaxConditionCount)
        throw std::runtime_error("trade has too many condition values");
    std::size_t condition_bytes = 0;
    for (const auto& condition : trade.conditions) {
        if (condition.size() > kMaxConditionBytes || condition.size() > kMaxConditionTotalBytes - condition_bytes)
            throw std::runtime_error("trade condition values exceed the supported byte limit");
        condition_bytes += condition.size();
    }
    const auto symbol = normalized_symbol(trade.symbol);
    if (symbol.empty()) throw std::runtime_error("trade symbol is empty");
    if (!std::isfinite(trade.price) || trade.price <= 0.0) throw std::runtime_error("trade price must be positive and finite");
    if (!std::isfinite(trade.size) || trade.size < 0.0) throw std::runtime_error("trade volume must be non-negative and finite");
    if (trade.timestamp_ms == 0U) throw std::runtime_error("trade timestamp is invalid");
    if (trade.timestamp_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw std::runtime_error("trade timestamp exceeds the protobuf signed timestamp range");
    NormalizedTrade result;
    result.source = std::string(source); result.symbol = symbol; result.price = trade.price; result.volume = trade.size;
    result.source_timestamp_unix_ms = trade.timestamp_ms; result.conditions = trade.conditions;
    std::ostringstream canonical;
    canonical << result.source << '|' << result.symbol << '|' << result.source_timestamp_unix_ms << '|'
              << number(result.price) << '|' << number(result.volume) << '|' << sequence;
    for (const auto& condition : result.conditions) canonical << '|' << condition;
    result.event_id = result.source + ":sha256:" + sha256_hex(canonical.str());
    result.legacy_content_event_id = result.event_id;
    return result;
}

std::string finnhub_trade_occurrence_id(const std::string_view capture_session_id,
                                        const std::uint64_t record_index,
                                        const std::uint64_t frame_index,
                                        const std::size_t trade_index) {
    if (capture_session_id.empty() || capture_session_id.size() > 128U)
        throw std::invalid_argument("capture session ID must contain 1..128 bytes");
    auto id = std::string(capture_session_id) + ":" + std::to_string(record_index) + ":" +
           std::to_string(frame_index) + ":" + std::to_string(trade_index);
    if (id.size() > kMaxOccurrenceIdBytes) throw std::invalid_argument("capture occurrence ID exceeds its supported length");
    return id;
}

std::string finnhub_receive_clock_domain(std::string_view source_session_id) {
    if (source_session_id.empty() || source_session_id.size() > 128U)
        throw std::invalid_argument("source session ID for monotonic receive clock is invalid");
    return "finnhub-receive-v1:" + std::string(source_session_id);
}

std::vector<NormalizedTrade> normalize_finnhub_frame(
    std::string_view raw_frame, std::string_view source, std::string_view capture_session_id,
    std::uint64_t record_index, std::uint64_t frame_index,
    std::uint64_t received_timestamp_unix_ms, std::uint64_t source_receive_monotonic_ns,
    std::string_view source_clock_domain) {
    if (capture_session_id.empty() || capture_session_id.size() > 128U)
        throw std::invalid_argument("capture session ID must contain 1..128 bytes");
    const auto frame = parse_finnhub_frame(raw_frame);
    std::vector<NormalizedTrade> result;
    result.reserve(frame.trades.size());
    for (std::size_t index = 0; index < frame.trades.size(); ++index) {
        auto trade = normalize_trade(frame.trades[index], source, index);
        trade.received_timestamp_unix_ms = received_timestamp_unix_ms;
        trade.capture_receive_timestamp_unix_ms = received_timestamp_unix_ms;
        trade.source_receive_monotonic_ns = source_receive_monotonic_ns;
        trade.source_clock_domain = std::string(source_clock_domain);
        trade.source_occurrence_id = finnhub_trade_occurrence_id(
            capture_session_id, record_index, frame_index, index);
        trade.event_id = trade.source_occurrence_id;
        result.push_back(std::move(trade));
    }
    return result;
}
}  // namespace arrakis::market
