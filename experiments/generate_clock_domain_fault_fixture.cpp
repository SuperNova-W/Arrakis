#include <boost/json.hpp>

#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>

namespace {
using boost::json::object;

void row(std::ofstream& out, const std::string& symbol, const std::string& id,
         std::uint64_t base_ms, std::uint64_t event_delta_ms,
         std::uint64_t delivery_receive_ns, std::uint64_t source_receive_ns, const std::string& domain,
         double price, double volume) {
    const object value{{"type", "trade"}, {"symbol", symbol}, {"occurrence_id", id}, {"event_id", id},
        {"event_time_ms", base_ms + event_delta_ms}, {"receive_monotonic_ns", delivery_receive_ns},
        {"source_receive_monotonic_ns", source_receive_ns}, {"source_clock_domain", domain},
        {"received_timestamp_unix_ms", base_ms + source_receive_ns / 1'000'000U},
        {"price", price}, {"volume", volume}};
    out << boost::json::serialize(value) << '\n';
    if (!out) throw std::runtime_error("failed writing source-clock fixture");
}
}

int main(int argc, char** argv) {
    try {
        if (argc < 3 || argc > 5) throw std::invalid_argument(
            "usage: arrakis-generate-clock-domain-fixture OUT_DIR BASE_TIME_MS [SEED=1] [IDENTICAL_REPLAYS=1]");
        const std::string dir = argv[1];
        const auto base = std::stoull(argv[2]);
        const std::uint64_t seed = argc >= 4 ? std::stoull(argv[3]) : 1U;
        const auto duplicate_count = argc >= 5 ? std::stoull(argv[4]) : 1U;
        if (duplicate_count > 1000U) throw std::invalid_argument("identical replay count must be <=1000");
        std::mt19937_64 random(seed);
        const auto event_first_ms = 20000U + random() % 20000U;
        const auto event_second_ms = 61000U + random() % 4000U;
        const auto event_post_rebase_ms = 62000U + random() % 1000U;
        const auto event_qqq_first_ms = 62000U + random() % 1500U;
        const auto event_qqq_advance_ms = 63000U + random() % 1500U;
        const auto event_late_ms = event_first_ms + 1000U + random() % (59000U - event_first_ms - 1000U);
        const auto price = [&random]() { return 90.0 + static_cast<double>(random() % 8000U) / 100.0; };
        const auto volume = [&random]() { return static_cast<double>(1U + random() % 80U) / 4.0; };
        const auto id = [seed](const std::string& symbol, const std::string& suffix) {
            return "clock-fixture:" + std::to_string(seed) + ":" + symbol + ":" + suffix;
        };
        std::ofstream before(dir + "/01-before-restart.jsonl");
        std::ofstream after(dir + "/02-after-restart.jsonl");
        std::ofstream combined(dir + "/clock-domain-replay.jsonl");
        if (!before || !after || !combined) throw std::runtime_error("cannot create fixture outputs");

        std::uint64_t delivery_ns = 1'000'000'000ULL;
        const auto emit_before = [&](const std::string& symbol, const std::string& id, std::uint64_t event_ms,
                                     std::uint64_t source_receive_ns, double price, double volume) {
            row(before, symbol, id, base, event_ms, delivery_ns, source_receive_ns, "source-clock-one", price, volume);
            row(combined, symbol, id, base, event_ms, delivery_ns, source_receive_ns, "source-clock-one", price, volume);
            delivery_ns += 100'000'000ULL;
        };
        const auto emit_after = [&](const std::string& symbol, const std::string& id, std::uint64_t event_ms,
                                    std::uint64_t source_receive_ns, const std::string& domain, double price, double volume) {
            row(after, symbol, id, base, event_ms, delivery_ns, source_receive_ns, domain, price, volume);
            row(combined, symbol, id, base, event_ms, delivery_ns, source_receive_ns, domain, price, volume);
            delivery_ns += 100'000'000ULL;
        };

        // Window 0-60s remains open under 5s event-time lag until idleness promotes XLK.
        const auto first_price = price(), first_volume = volume();
        emit_before("XLK", id("XLK", "first"), event_first_ms, 10'000'000'000ULL, first_price, first_volume);
        // Identical deliveries must bypass the policy clock and exact-ledger insert.
        for (std::uint64_t replay = 0; replay < duplicate_count; ++replay)
            emit_before("XLK", id("XLK", "first"), event_first_ms, 10'000'000'000ULL, first_price, first_volume);
        const auto second_price = price(), second_volume = volume();
        emit_before("XLK", id("XLK", "second"), event_second_ms, 20'000'000'000ULL, second_price, second_volume);

        // Replay one old-domain duplicate after process restart. Then deliberately
        // rebase the durable policy to a recorder's restarted monotonic domain.
        emit_after("XLK", id("XLK", "second"), event_second_ms, 20'000'000'000ULL, "source-clock-one", second_price, second_volume);
        emit_after("QQQ", id("QQQ", "domain-rebase"), event_qqq_first_ms, 5'000'000'000ULL, "source-clock-two", price(), volume());
        emit_after("XLK", id("XLK", "post-rebase"), event_post_rebase_ms, 6'000'000'000ULL, "source-clock-two", price(), volume());
        emit_after("QQQ", id("QQQ", "advance"), event_qqq_advance_ms, 7'000'000'000ULL, "source-clock-two", price(), volume());
        // The source occurrence clock jumps forward; this event must be late after
        // the feed-idleness promotion, and must not be confused with the replay above.
        emit_after("XLK", id("XLK", "late"), event_late_ms, 8'000'000'000ULL, "source-clock-two", price(), volume());
        std::cout << "source_label=synthetic fixture=source_clock_domain_restart seed=" << seed << " base_event_time_ms=" << base
                  << " before_restart_rows=" << (2U + duplicate_count) << " after_restart_rows=5 total_delivery_rows=" << (7U + duplicate_count)
                  << " expected_distinct_occurrences=6 expected_transport_replays=" << (duplicate_count + 1U)
                  << " source_domains=source-clock-one,source-clock-two expected_idle_late_xlk=1\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-generate-clock-domain-fixture: " << error.what() << '\n';
        return 1;
    }
}
