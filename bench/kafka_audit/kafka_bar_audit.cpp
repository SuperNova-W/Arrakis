#include "arrakis/streaming/kafka.hpp"
#include "market_bar.pb.h"

#include <boost/json.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    try {
        if (argc < 5 || argc > 7) throw std::invalid_argument("usage: arrakis-kafka-bar-audit BROKERS TOPIC EXPECTED_COUNT OUTPUT.jsonl [START_OFFSETS.txt [IDLE_MS=2000]]");
        const std::string brokers = argv[1], topic = argv[2], output = argv[4];
        const auto expected = static_cast<std::size_t>(std::stoull(argv[3]));
        const auto idle_ms = argc >= 7 ? std::stoull(argv[6]) : 2000U;
        if (expected == 0 || expected > 1'000'000U) throw std::invalid_argument("expected count outside 1..1000000");
        if (idle_ms < 100U || idle_ms > 30000U) throw std::invalid_argument("idle drain bound outside 100..30000ms");
        const auto group = "arrakis-output-audit-" + topic + "-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        arrakis::streaming::KafkaConsumer consumer(brokers, group, topic, true);
        std::map<std::int32_t, std::int64_t> start_offsets;
        if (argc >= 6) {
            std::ifstream offsets(argv[5]);
            if (!offsets) throw std::runtime_error("cannot open start-offset file");
            std::string line;
            while (std::getline(offsets, line)) {
                std::istringstream fields(line);
                std::string observed_topic, partition, offset;
                if (!std::getline(fields, observed_topic, ':') || !std::getline(fields, partition, ':') ||
                    !std::getline(fields, offset) || observed_topic != topic) continue;
                start_offsets.emplace(static_cast<std::int32_t>(std::stol(partition)), std::stoll(offset));
            }
            const auto assignment_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!consumer.assigned() && std::chrono::steady_clock::now() < assignment_deadline)
                static_cast<void>(consumer.poll(std::chrono::milliseconds(100)));
            if (!consumer.assigned()) throw std::runtime_error("timed out waiting for audit consumer assignment");
            const auto partitions = consumer.topic_partition_count(topic);
            if (start_offsets.size() != static_cast<std::size_t>(partitions))
                throw std::runtime_error("offset file does not cover every output partition");
            for (std::int32_t partition = 0; partition < partitions; ++partition)
                consumer.seek(topic, partition, start_offsets.at(partition));
        }
        std::map<std::string, boost::json::object> observed;
        std::size_t deliveries = 0;
        auto last_record = std::chrono::steady_clock::now();
        const auto deadline = last_record + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto record = consumer.poll(std::chrono::milliseconds(200));
            if (!record) {
                if (observed.size() >= expected && std::chrono::steady_clock::now() - last_record >= std::chrono::milliseconds(idle_ms)) break;
                continue;
            }
            last_record = std::chrono::steady_clock::now();
            ++deliveries;
            market::events::v1::MarketBar bar;
            if (!bar.ParseFromArray(record->payload.data(), static_cast<int>(record->payload.size())))
                throw std::runtime_error("read_committed topic record is not a MarketBar protobuf");
            const auto& id = bar.metadata().event_id();
            if (id.empty() || bar.symbol().empty() || (bar.interval() != "1m" && bar.interval() != "5m") || !bar.finalized())
                throw std::runtime_error("read_committed output lacks a finalized bar identity");
            boost::json::object row{{"bar_id", id}, {"symbol", bar.symbol()}, {"interval", bar.interval()},
                {"window_start_ms", bar.bar_start_unix_ms()}, {"window_end_ms", bar.bar_end_unix_ms()},
                {"open", bar.open()}, {"high", bar.high()}, {"low", bar.low()}, {"close", bar.close()},
                {"volume", bar.volume()}, {"trade_count", bar.trade_count()},
                {"first_trade_time_ms", bar.first_trade_timestamp_unix_ms()},
                {"last_trade_time_ms", bar.last_trade_timestamp_unix_ms()},
                {"source_min_received_timestamp_unix_ms", bar.source_min_received_timestamp_unix_ms()},
                {"source_max_received_timestamp_unix_ms", bar.source_max_received_timestamp_unix_ms()}};
            if (!observed.emplace(id, std::move(row)).second)
                throw std::runtime_error("duplicate committed Kafka output bar ID: " + id);
        }
        if (deliveries != expected || observed.size() != expected)
            throw std::runtime_error("read_committed output count mismatch: expected=" + std::to_string(expected) +
                " deliveries=" + std::to_string(deliveries) + " unique_bar_ids=" + std::to_string(observed.size()));
        std::ofstream out(output, std::ios::trunc);
        if (!out) throw std::runtime_error("cannot create audit output");
        for (const auto& [_, row] : observed) out << boost::json::serialize(row) << '\n';
        if (!out) throw std::runtime_error("failed writing audit output");
        std::cout << "isolation=read_committed deliveries=" << deliveries << " unique_bar_ids=" << observed.size()
                  << " duplicate_ids=0 topic=" << topic << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-kafka-bar-audit: " << error.what() << '\n';
        return 1;
    }
}
