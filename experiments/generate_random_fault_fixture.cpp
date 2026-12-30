#include <boost/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    try {
        if (argc != 5) throw std::invalid_argument("usage: arrakis-generate-random-fault-fixture OUTPUT.jsonl BASE_TIME_MS SEED MAX_DUPLICATES_PER_TRADE");
        const std::uint64_t base = std::stoull(argv[2]);
        const std::uint64_t seed = std::stoull(argv[3]);
        const auto duplicate_max = static_cast<std::uint32_t>(std::stoul(argv[4]));
        if (duplicate_max > 20U) throw std::invalid_argument("duplicate maximum must be <=20");
        std::mt19937_64 random(seed);
        std::vector<std::size_t> order{0, 1, 2, 3, 4};
        std::shuffle(order.begin(), order.end(), random);
        std::uniform_int_distribution<std::uint32_t> duplicate_count(0U, duplicate_max);
        std::ofstream out(argv[1], std::ios::trunc);
        if (!out) throw std::runtime_error("cannot create fixture");
        constexpr std::string_view symbol = "XLK";
        std::uint64_t ordinal = 0;
        std::uint64_t receive_ns = 1'000'000'000ULL;
        std::uint64_t unique = 0, replays = 0;
        const auto emit = [&](const std::string& occurrence, const std::string& event_id,
                              const std::uint64_t event_ms, const double price,
                              const std::uint64_t source_receive_ns, const std::uint64_t source_receive_unix_ms,
                              const std::uint64_t delivery_receive_ns, const std::uint64_t row_ordinal,
                              std::ofstream& output) {
            const boost::json::object row{{"type", "trade"}, {"symbol", symbol}, {"occurrence_id", occurrence},
                {"event_id", event_id}, {"event_time_ms", event_ms}, {"receive_monotonic_ns", delivery_receive_ns},
                {"source_receive_monotonic_ns", source_receive_ns}, {"source_clock_domain", "random-fixture-1"},
                {"received_timestamp_unix_ms", source_receive_unix_ms}, {"input_ordinal", row_ordinal},
                {"price", price}, {"volume", 1.0}};
            output << boost::json::serialize(row) << '\n';
            if (!output) throw std::runtime_error("failed while writing fixture");
        };
        for (const auto index : order) {
            const auto event_ms = base + 1'000U + static_cast<std::uint64_t>(index) * 1'000U;
            const auto occurrence = std::string("seeded-fault:XLK:") + std::to_string(index);
            const auto source_receive_ns = receive_ns;
            const auto source_receive_unix_ms = base + source_receive_ns / 1'000'000ULL;
            emit(occurrence, occurrence, event_ms, 100.0 + static_cast<double>(index),
                source_receive_ns, source_receive_unix_ms, receive_ns, ordinal++, out);
            ++unique;
            const auto replay_count = duplicate_count(random);
            for (std::uint32_t replay = 0; replay < replay_count; ++replay) {
                receive_ns += 100'000'000ULL;
                emit(occurrence, occurrence, event_ms, 100.0 + static_cast<double>(index),
                    source_receive_ns, source_receive_unix_ms, receive_ns, ordinal++, out);
                ++replays;
            }
            receive_ns += 100'000'000ULL;
        }
        const std::string advance_id = "seeded-fault:XLK:advance";
        emit(advance_id, advance_id, base + 310'000ULL, 105.0, receive_ns,
            base + receive_ns / 1'000'000ULL, receive_ns, ordinal++, out);
        ++unique;
        receive_ns += 100'000'000ULL;
        const std::string late_id = "seeded-fault:XLK:late-after-finalize";
        emit(late_id, late_id, base + 58'000ULL, 99.0, receive_ns,
            base + receive_ns / 1'000'000ULL, receive_ns, ordinal++, out);
        ++unique;
        std::cout << "source_label=synthetic seed=" << seed << " symbol=" << symbol << " base_event_time_ms=" << base
                  << " unique_occurrences=" << unique << " identical_transport_replays=" << replays
                  << " delivery_records=" << ordinal << " same_window_trade_order=randomized late_after_finalize=1\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-generate-random-fault-fixture: " << error.what() << '\n';
        return 1;
    }
}
