#include "arrakis/market/normalization.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"

#include <boost/json.hpp>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    try {
        if (argc != 4) throw std::invalid_argument("usage: arrakis-kafka-trace-publisher INPUT.jsonl BROKERS TOPIC");
        std::ifstream input(argv[1]);
        if (!input) throw std::runtime_error("cannot open trace input");
        arrakis::streaming::KafkaProducer producer(argv[2], "arrakis-seeded-fault-fixture");
        producer.ensure_topic(argv[3], 1, 1);
        std::string line;
        std::size_t deliveries = 0;
        std::size_t bytes = 0;
        while (std::getline(input, line)) {
            bytes += line.size() + 1U;
            if (bytes > 256U * 1024U * 1024U || ++deliveries > 5'000'000U)
                throw std::runtime_error("trace exceeds bounded input size/record limit");
            const auto row = boost::json::parse(line).as_object();
            if (boost::json::value_to<std::string>(row.at("type")) != "trade")
                throw std::runtime_error("publisher accepts trade rows only");
            arrakis::market::NormalizedTrade trade;
            trade.event_id = boost::json::value_to<std::string>(row.at("event_id"));
            trade.source_occurrence_id = boost::json::value_to<std::string>(row.at("occurrence_id"));
            trade.source = "synthetic-fault-fixture";
            trade.symbol = boost::json::value_to<std::string>(row.at("symbol"));
            trade.source_timestamp_unix_ms = boost::json::value_to<std::uint64_t>(row.at("event_time_ms"));
            trade.price = boost::json::value_to<double>(row.at("price"));
            trade.volume = boost::json::value_to<double>(row.at("volume"));
            trade.received_timestamp_unix_ms = boost::json::value_to<std::uint64_t>(row.at("received_timestamp_unix_ms"));
            trade.source_receive_monotonic_ns = boost::json::value_to<std::uint64_t>(row.at("source_receive_monotonic_ns"));
            trade.source_clock_domain = boost::json::value_to<std::string>(row.at("source_clock_domain"));
            trade.load_source = "synthetic";
            const auto payload = arrakis::streaming::serialize_trade(trade);
            producer.publish(argv[3], trade.symbol, payload);
        }
        producer.flush(std::chrono::seconds(30));
        if (producer.delivery_failures() != 0U) throw std::runtime_error("Kafka producer reported failed deliveries");
        std::cout << "source_label=synthetic published_rows=" << deliveries << " topic=" << argv[3]
                  << " delivery_failures=" << producer.delivery_failures() << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-kafka-trace-publisher: " << error.what() << '\n';
        return 1;
    }
}
