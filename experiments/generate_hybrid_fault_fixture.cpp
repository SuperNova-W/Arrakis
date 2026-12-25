#include <boost/json.hpp>

#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    try {
        if (argc != 3) throw std::invalid_argument("usage: arrakis-generate-hybrid-fault-fixture OUTPUT.jsonl BASE_TIME_MS");
        const std::uint64_t base = std::stoull(argv[2]);
        constexpr std::array symbols{"XLC", "XLY", "XLP", "XLE", "XLF", "XLV", "XLI", "XLB", "XLRE", "XLK", "XLU", "SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
        std::ofstream out(argv[1], std::ios::trunc);
        if (!out) throw std::runtime_error("cannot create fixture");
        std::uint64_t ordinal = 0;
        std::uint64_t receive_ns = 100'000'000;
        for (const auto* symbol : symbols) {
            for (std::uint64_t minute = 0; minute < 5; ++minute) {
                const auto event_ms = base + minute * 60'000 + 1'000;
                const auto id = std::string("stream-fixture:") + symbol + ":" + std::to_string(event_ms);
                const boost::json::object row{{"type", "trade"}, {"symbol", symbol}, {"occurrence_id", id},
                    {"event_id", id}, {"event_time_ms", event_ms}, {"receive_monotonic_ns", receive_ns},
                    {"input_ordinal", ordinal}, {"price", 100.0 + static_cast<double>(minute)}, {"volume", 1.0}};
                out << boost::json::serialize(row) << '\n';
                ++ordinal;
                receive_ns += 100'000'000;
            }
            const auto event_ms = base + 310'000;
            const auto id = std::string("stream-fixture:") + symbol + ":advance:" + std::to_string(event_ms);
            const boost::json::object row{{"type", "trade"}, {"symbol", symbol}, {"occurrence_id", id},
                {"event_id", id}, {"event_time_ms", event_ms}, {"receive_monotonic_ns", receive_ns},
                {"input_ordinal", ordinal}, {"price", 105.0}, {"volume", 1.0}};
            out << boost::json::serialize(row) << '\n';
            ++ordinal;
            receive_ns += 100'000'000;
        }
        if (!out) throw std::runtime_error("failed while writing fixture");
        std::cout << "source_label=synthetic occurrences=" << ordinal << " symbols=" << symbols.size()
                  << " base_event_time_ms=" << base << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-generate-hybrid-fault-fixture: " << error.what() << '\n';
        return 1;
    }
}
