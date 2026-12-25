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
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using boost::json::object;
struct Expected final { std::int64_t source_offset{}, final_watermark_ms{}; };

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
        if (!result.emplace(static_cast<std::int32_t>(std::stol(partition)), std::stoll(offset)).second)
            throw std::runtime_error("duplicate partition in output start-offset file");
    }
    if (result.empty()) throw std::runtime_error("offset file has no entries for late output topic");
    return result;
}

std::map<std::string, Expected> read_expected(const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open late-output expectations JSONL");
    std::map<std::string, Expected> result;
    std::string line;
    while (std::getline(input, line)) {
        if (result.size() >= 1'000'000U) throw std::runtime_error("late expectation limit exceeded");
        const auto row = boost::json::parse(line).as_object();
        const auto id = boost::json::value_to<std::string>(row.at("occurrence_id"));
        const auto source_offset = boost::json::value_to<std::int64_t>(row.at("source_offset"));
        const auto final_watermark =
            boost::json::value_to<std::int64_t>(row.at("final_watermark_ms"));
        if (id.empty() || source_offset < 0 || final_watermark < 0 ||
            !result.emplace(id, Expected{source_offset, final_watermark}).second)
            throw std::runtime_error("invalid or duplicate expected late occurrence");
    }
    if (result.empty()) throw std::runtime_error("late expectation file is empty");
    return result;
}

std::map<std::string, arrakis::market::NormalizedTrade> read_trades(
    const std::string& path, const std::set<std::string>& wanted) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open source fixture JSONL");
    std::map<std::string, arrakis::market::NormalizedTrade> result;
    std::string line;
    std::size_t bytes = 0;
    while (std::getline(input, line)) {
        bytes += line.size() + 1U;
        if (bytes > 256U * 1024U * 1024U) throw std::runtime_error("source fixture exceeds 256 MiB");
        const auto row = boost::json::parse(line).as_object();
        const auto id = boost::json::value_to<std::string>(row.at("occurrence_id"));
        if (!wanted.contains(id) || result.contains(id)) continue;
        arrakis::market::NormalizedTrade trade;
        trade.event_id = boost::json::value_to<std::string>(row.at("event_id"));
        trade.source_occurrence_id = id;
        trade.source = "synthetic-fault-fixture";
        trade.symbol = boost::json::value_to<std::string>(row.at("symbol"));
        trade.source_timestamp_unix_ms = boost::json::value_to<std::uint64_t>(row.at("event_time_ms"));
        trade.price = boost::json::value_to<double>(row.at("price"));
        trade.volume = boost::json::value_to<double>(row.at("volume"));
        trade.received_timestamp_unix_ms = boost::json::value_to<std::uint64_t>(row.at("received_timestamp_unix_ms"));
        trade.source_receive_monotonic_ns = boost::json::value_to<std::uint64_t>(row.at("source_receive_monotonic_ns"));
        trade.source_clock_domain = boost::json::value_to<std::string>(row.at("source_clock_domain"));
        trade.load_source = "synthetic";
        result.emplace(id, std::move(trade));
    }
    if (result.size() != wanted.size()) throw std::runtime_error("some expected late occurrence is absent from source fixture");
    return result;
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 9) throw std::invalid_argument(
            "usage: arrakis-kafka-late-batch-audit BROKERS LATE_TOPIC SOURCE_TOPIC EXPECTED_COUNT OUTPUT.jsonl START_OFFSETS.txt INPUT.jsonl EXPECTATIONS.jsonl");
        const std::string brokers = argv[1], late_topic = argv[2], source_topic = argv[3];
        const auto expected_count = static_cast<std::size_t>(std::stoull(argv[4]));
        const std::string output_path = argv[5], offsets_path = argv[6], input_path = argv[7], expected_path = argv[8];
        if (expected_count == 0 || expected_count > 1'000'000U) throw std::invalid_argument("expected count outside 1..1000000");
        const auto expectations = read_expected(expected_path);
        if (expectations.size() != expected_count) throw std::runtime_error("expected count differs from expectation rows");
        std::set<std::string> wanted;
        for (const auto& [id, _] : expectations) wanted.insert(id);
        const auto trades = read_trades(input_path, wanted);
        const auto group = "arrakis-late-audit-batch-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        arrakis::streaming::KafkaConsumer consumer(brokers, group, late_topic, true);
        const auto starts = read_offsets(late_topic, offsets_path);
        const auto assignment_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!consumer.assigned() && std::chrono::steady_clock::now() < assignment_deadline)
            static_cast<void>(consumer.poll(std::chrono::milliseconds(100)));
        if (!consumer.assigned()) throw std::runtime_error("timed out waiting for late audit consumer assignment");
        const auto partition_count = consumer.topic_partition_count(late_topic);
        if (starts.size() != static_cast<std::size_t>(partition_count))
            throw std::runtime_error("late output start offsets do not cover every partition");
        for (std::int32_t partition = 0; partition < partition_count; ++partition)
            consumer.seek(late_topic, partition, starts.at(partition));

        std::set<std::string> seen;
        std::size_t deliveries = 0;
        boost::json::array audited;
        auto last_record = std::chrono::steady_clock::now();
        const auto deadline = last_record + std::chrono::seconds(120);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto record = consumer.poll(std::chrono::milliseconds(200));
            if (!record) {
                if (seen.size() == expected_count && std::chrono::steady_clock::now() - last_record >= std::chrono::milliseconds(500)) break;
                continue;
            }
            ++deliveries;
            last_record = std::chrono::steady_clock::now();
            market::events::v1::LateTradeEvent event;
            if (!event.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size())))
                throw std::runtime_error("read_committed record is not a LateTradeEvent protobuf");
            const auto occurrence = event.source_occurrence_id();
            const auto exp = expectations.find(occurrence);
            const auto trade_it = trades.find(occurrence);
            if (exp == expectations.end() || trade_it == trades.end())
                throw std::runtime_error("unexpected committed LateTradeEvent occurrence: " + occurrence);
            const auto& trade = trade_it->second;
            const auto expected_id = "bar-aggregator:late:" + source_topic + ":0:" + std::to_string(exp->second.source_offset);
            const auto expected_payload = arrakis::streaming::serialize_trade(trade);
            const auto expected_window_start = static_cast<std::int64_t>(trade.source_timestamp_unix_ms / 60000U * 60000U);
            const auto expected_window_end = expected_window_start + 60000;
            // The checkpoint manifest records the final watermark after the
            // whole fixture, while the event captures the watermark at the
            // late record's offset. Validate the event-time window bound and
            // monotonic final bound instead of comparing those distinct times
            // for equality.
            std::vector<std::string> mismatches;
            if (event.metadata().event_id() != expected_id) mismatches.emplace_back("metadata.event_id");
            if (event.late_output_id() != expected_id) mismatches.emplace_back("late_output_id");
            if (event.symbol() != trade.symbol) mismatches.emplace_back("symbol");
            if (event.trade_event_id() != trade.event_id) mismatches.emplace_back("trade_event_id");
            if (event.source_topic() != source_topic) mismatches.emplace_back("source_topic");
            if (event.source_partition() != 0) mismatches.emplace_back("source_partition");
            if (event.source_offset() != exp->second.source_offset) mismatches.emplace_back("source_offset");
            if (event.source_key() != trade.symbol) mismatches.emplace_back("source_key");
            if (event.source_timestamp_unix_ms() != static_cast<std::int64_t>(trade.source_timestamp_unix_ms))
                mismatches.emplace_back("source_timestamp_unix_ms");
            if (event.reason() != "bar already finalized") mismatches.emplace_back("reason");
            if (event.finalized_window_start_unix_ms() != expected_window_start)
                mismatches.emplace_back("finalized_window_start_unix_ms");
            if (event.finalized_window_end_unix_ms() != expected_window_end)
                mismatches.emplace_back("finalized_window_end_unix_ms");
            if (event.watermark_unix_ms() < expected_window_end) mismatches.emplace_back("watermark_before_window_end");
            if (event.watermark_unix_ms() > exp->second.final_watermark_ms)
                mismatches.emplace_back("watermark_after_final_checkpoint");
            if (event.original_payload().size() != expected_payload.size() ||
                !std::equal(expected_payload.begin(), expected_payload.end(),
                    reinterpret_cast<const std::byte*>(event.original_payload().data())))
                mismatches.emplace_back("original_payload_bytes");
            if (!mismatches.empty()) {
                std::ostringstream details;
                for (std::size_t i = 0; i < mismatches.size(); ++i) {
                    if (i != 0U) details << ',';
                    details << mismatches[i];
                }
                details << "; occurrence=" << occurrence << "; source_offset="
                        << event.source_offset() << "; watermark=" << event.watermark_unix_ms()
                        << "; window_end=" << expected_window_end << "; final_watermark="
                        << exp->second.final_watermark_ms << "; payload_bytes="
                        << event.original_payload().size() << '/' << expected_payload.size();
                throw std::runtime_error("LateTradeEvent mismatch: " + details.str());
            }
            if (!seen.insert(expected_id).second) throw std::runtime_error("duplicate committed LateTradeEvent ID: " + expected_id);
            audited.emplace_back(object{{"late_output_id", expected_id}, {"source_occurrence_id", occurrence},
                {"source_topic", source_topic}, {"source_partition", 0},
                {"source_offset", exp->second.source_offset}, {"reason", event.reason()},
                {"finalized_window_start_unix_ms", event.finalized_window_start_unix_ms()},
                {"finalized_window_end_unix_ms", event.finalized_window_end_unix_ms()},
                {"watermark_unix_ms", event.watermark_unix_ms()},
                {"final_watermark_ms", exp->second.final_watermark_ms},
                {"original_payload_bytes", event.original_payload().size()}});
        }
        if (deliveries != expected_count || seen.size() != expected_count)
            throw std::runtime_error("read_committed late count mismatch: expected=" + std::to_string(expected_count) +
                " deliveries=" + std::to_string(deliveries) + " unique_ids=" + std::to_string(seen.size()));
        std::ofstream output(output_path, std::ios::trunc);
        if (!output) throw std::runtime_error("cannot create batch late audit JSONL");
        for (const auto& row : audited) output << boost::json::serialize(row) << '\n';
        if (!output) throw std::runtime_error("failed writing late audit result");
        std::cout << "isolation=read_committed deliveries=" << deliveries << " unique_late_ids=" << seen.size()
                  << " duplicate_ids=0 exact_original_source_payloads=" << seen.size() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-kafka-late-batch-audit: " << error.what() << '\n';
        return 1;
    }
}
