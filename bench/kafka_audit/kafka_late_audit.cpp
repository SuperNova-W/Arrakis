#include "arrakis/market/normalization.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#include "late_trade_event.pb.h"

#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::map<std::int32_t, std::int64_t> read_offsets(const std::string& topic, const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open output start-offset file");
    std::map<std::int32_t, std::int64_t> result;
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::string row_topic, partition, offset;
        if (!std::getline(fields, row_topic, ':') || !std::getline(fields, partition, ':') ||
            !std::getline(fields, offset) || row_topic != topic) continue;
        result.emplace(static_cast<std::int32_t>(std::stol(partition)), std::stoll(offset));
    }
    if (result.empty()) throw std::runtime_error("offset file has no entries for late output topic");
    return result;
}

arrakis::market::NormalizedTrade expected_trade(const std::string& input_path, const std::string& occurrence) {
    std::ifstream input(input_path);
    if (!input) throw std::runtime_error("cannot open source fixture JSONL");
    std::string line;
    while (std::getline(input, line)) {
        const auto row = boost::json::parse(line).as_object();
        if (boost::json::value_to<std::string>(row.at("occurrence_id")) != occurrence) continue;
        arrakis::market::NormalizedTrade trade;
        trade.event_id = boost::json::value_to<std::string>(row.at("event_id"));
        trade.source_occurrence_id = occurrence;
        trade.source = "synthetic-fault-fixture";
        trade.symbol = boost::json::value_to<std::string>(row.at("symbol"));
        trade.source_timestamp_unix_ms = boost::json::value_to<std::uint64_t>(row.at("event_time_ms"));
        trade.price = boost::json::value_to<double>(row.at("price"));
        trade.volume = boost::json::value_to<double>(row.at("volume"));
        trade.received_timestamp_unix_ms = boost::json::value_to<std::uint64_t>(row.at("received_timestamp_unix_ms"));
        trade.source_receive_monotonic_ns = boost::json::value_to<std::uint64_t>(row.at("source_receive_monotonic_ns"));
        trade.source_clock_domain = boost::json::value_to<std::string>(row.at("source_clock_domain"));
        trade.load_source = "synthetic";
        return trade;
    }
    throw std::runtime_error("expected late occurrence is absent from source fixture");
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 11) throw std::invalid_argument(
            "usage: arrakis-kafka-late-audit BROKERS LATE_TOPIC SOURCE_TOPIC OUTPUT.jsonl START_OFFSETS.txt INPUT.jsonl OCCURRENCE_ID SOURCE_PARTITION SOURCE_OFFSET EXPECTED_WATERMARK_MS");
        const std::string brokers = argv[1], late_topic = argv[2], source_topic = argv[3];
        const std::string output_path = argv[4], offsets_path = argv[5], input_path = argv[6];
        const std::string expected_occurrence = argv[7];
        const auto source_partition = static_cast<std::int32_t>(std::stol(argv[8]));
        const auto source_offset = std::stoll(argv[9]);
        const auto expected_watermark = std::stoll(argv[10]);
        if (source_partition < 0 || source_offset < 0 || expected_watermark < 0)
            throw std::invalid_argument("source partition, offset, and expected watermark must be non-negative");
        const auto trade = expected_trade(input_path, expected_occurrence);
        const auto expected_payload = arrakis::streaming::serialize_trade(trade);
        const auto expected_late_id = "bar-aggregator:late:" + source_topic + ":" +
            std::to_string(source_partition) + ":" + std::to_string(source_offset);
        const auto expected_window_start = static_cast<std::int64_t>(trade.source_timestamp_unix_ms / 60000U * 60000U);
        const auto expected_window_end = expected_window_start + 60000;
        const auto group = "arrakis-late-audit-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        arrakis::streaming::KafkaConsumer consumer(brokers, group, late_topic, true);
        const auto starts = read_offsets(late_topic, offsets_path);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!consumer.assigned() && std::chrono::steady_clock::now() < deadline)
            static_cast<void>(consumer.poll(std::chrono::milliseconds(100)));
        if (!consumer.assigned()) throw std::runtime_error("timed out waiting for late audit consumer assignment");
        const auto partition_count = consumer.topic_partition_count(late_topic);
        if (starts.size() != static_cast<std::size_t>(partition_count))
            throw std::runtime_error("late output start offsets do not cover every partition");
        for (std::int32_t partition = 0; partition < partition_count; ++partition)
            consumer.seek(late_topic, partition, starts.at(partition));

        std::map<std::string, boost::json::object> observed;
        std::size_t deliveries = 0;
        auto last_record = std::chrono::steady_clock::now();
        const auto audit_deadline = last_record + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < audit_deadline) {
            const auto record = consumer.poll(std::chrono::milliseconds(200));
            if (!record) {
                if (!observed.empty() && std::chrono::steady_clock::now() - last_record >= std::chrono::milliseconds(500)) break;
                continue;
            }
            ++deliveries;
            last_record = std::chrono::steady_clock::now();
            market::events::v1::LateTradeEvent event;
            if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size())))
                throw std::runtime_error("read_committed late output is not a LateTradeEvent protobuf");
            const auto& id = event.metadata().event_id();
            if (id.empty() || event.late_output_id() != id || event.symbol() != trade.symbol ||
                event.trade_event_id() != trade.event_id || event.source_occurrence_id() != expected_occurrence ||
                event.source_topic() != source_topic || event.source_partition() != source_partition ||
                event.source_offset() != source_offset || event.source_key() != trade.symbol ||
                event.source_timestamp_unix_ms() != static_cast<std::int64_t>(trade.source_timestamp_unix_ms) ||
                event.finalized_window_start_unix_ms() != expected_window_start ||
                event.finalized_window_end_unix_ms() != expected_window_end ||
                event.watermark_unix_ms() != expected_watermark || event.reason() != "bar already finalized" ||
                event.original_payload().size() != expected_payload.size() ||
                !std::equal(expected_payload.begin(), expected_payload.end(),
                    reinterpret_cast<const std::byte*>(event.original_payload().data())))
                throw std::runtime_error("read_committed late output fields/original source payload mismatch");
            boost::json::object row{{"late_output_id", id}, {"symbol", event.symbol()},
                {"trade_event_id", event.trade_event_id()}, {"source_occurrence_id", event.source_occurrence_id()},
                {"source_timestamp_unix_ms", event.source_timestamp_unix_ms()}, {"reason", event.reason()},
                {"source_topic", event.source_topic()}, {"source_partition", event.source_partition()},
                {"source_offset", event.source_offset()}, {"source_key", event.source_key()},
                {"finalized_window_start_unix_ms", event.finalized_window_start_unix_ms()},
                {"finalized_window_end_unix_ms", event.finalized_window_end_unix_ms()},
                {"watermark_unix_ms", event.watermark_unix_ms()},
                {"original_payload_bytes", event.original_payload().size()}};
            if (!observed.emplace(id, std::move(row)).second)
                throw std::runtime_error("duplicate committed late output ID: " + id);
        }
        if (deliveries != 1U || observed.size() != 1U || observed.begin()->first != expected_late_id)
            throw std::runtime_error("expected exactly one committed late output with deterministic source identity");
        std::ofstream output(output_path, std::ios::trunc);
        if (!output) throw std::runtime_error("cannot create late audit JSONL");
        output << boost::json::serialize(observed.begin()->second) << '\n';
        if (!output) throw std::runtime_error("failed writing late audit result");
        std::cout << "isolation=read_committed deliveries=1 unique_late_ids=1 original_source_payload=exact"
                  << " late_output_id=" << expected_late_id << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-kafka-late-audit: " << error.what() << '\n';
        return 1;
    }
}
