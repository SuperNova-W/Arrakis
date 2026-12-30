#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/streaming/bloom_exact_classification.hpp"
#include "arrakis/streaming/dedup_filter.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#endif

namespace {
using Clock = std::chrono::steady_clock;
constexpr std::uint64_t kSeed = 0x5eed20261205ULL;
constexpr std::uint64_t kBloomSeed = 0x4b1d9a7cULL;
constexpr std::uint64_t kSliceMs = 60'000;
constexpr std::size_t kUniqueCount = 20'000;
constexpr double kDuplicateRate = 0.20;

struct Sample {
    std::string id;
    std::uint64_t time_ms{};
};

std::size_t allocator_live_bytes() {
#if defined(__APPLE__)
    malloc_statistics_t stats{};
    malloc_zone_statistics(malloc_default_zone(), &stats);
    return stats.size_in_use;
#else
    return 0;
#endif
}

std::vector<Sample> make_unique_ids(const std::size_t slices) {
    std::vector<Sample> result;
    result.reserve(kUniqueCount);
    const auto start = (1'700'000'000'000ULL / kSliceMs + 1U) * kSliceMs;
    const auto span = static_cast<std::uint64_t>(slices) * kSliceMs - 1U;
    for (std::size_t i = 0; i < kUniqueCount; ++i) {
        const auto offset = static_cast<std::uint64_t>(i) * span / static_cast<std::uint64_t>(kUniqueCount - 1U);
        result.push_back({"session-20261205:" + std::to_string(i / 100U) + ":" +
                              std::to_string(i % slices) + ":" + std::to_string(i),
                          start + offset});
    }
    std::sort(result.begin(), result.end(), [](const Sample& a, const Sample& b) { return a.time_ms < b.time_ms; });
    return result;
}

arrakis::market::NormalizedTrade as_trade(const Sample& sample) {
    arrakis::market::NormalizedTrade trade;
    trade.event_id = sample.id;
    trade.source = "finnhub";
    trade.symbol = "XLK";
    trade.price = 100.0;
    trade.volume = 1.0;
    trade.source_timestamp_unix_ms = sample.time_ms;
    trade.source_occurrence_id = sample.id;
    return trade;
}

void svg(const std::string& path, const std::vector<std::array<double, 3>>& points) {
    constexpr int width = 1000;
    constexpr int height = 640;
    constexpr double left = 92.0, right = 38.0, top = 54.0, bottom = 80.0;
    constexpr double max_x = 64'000.0;
    constexpr double max_y = 0.80;
    std::ofstream out(path);
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << width << "\" height=\"" << height
        << "\" viewBox=\"0 0 " << width << ' ' << height << "\">\n"
        << "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>\n"
        << "<text x=\"500\" y=\"28\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"20\">Rotating Bloom hint memory vs observed FPR</text>\n";
    const auto x = [&](double value) { return left + value / max_x * (width - left - right); };
    const auto y = [&](double value) { return top + (max_y - value) / max_y * (height - top - bottom); };
    for (int tick = 0; tick <= 4; ++tick) {
        const auto value = static_cast<double>(tick) / 5.0;
        out << "<line x1=\"" << left << "\" y1=\"" << y(value) << "\" x2=\"" << width-right
            << "\" y2=\"" << y(value) << "\" stroke=\"#dddddd\"/>\n"
            << "<text x=\"" << left-12 << "\" y=\"" << y(value)+4 << "\" text-anchor=\"end\" font-family=\"sans-serif\" font-size=\"12\">"
            << tick * 20 << "%</text>\n";
    }
    for (int tick = 0; tick <= 4; ++tick) {
        const double value = tick * 16'000.0;
        out << "<line x1=\"" << x(value) << "\" y1=\"" << top << "\" x2=\"" << x(value)
            << "\" y2=\"" << height-bottom << "\" stroke=\"#eeeeee\"/>\n"
            << "<text x=\"" << x(value) << "\" y=\"" << height-bottom+22 << "\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"12\">"
            << static_cast<int>(value / 1024.0) << " KiB</text>\n";
    }
    out << "<line x1=\"" << left << "\" y1=\"" << height-bottom << "\" x2=\"" << width-right << "\" y2=\"" << height-bottom << "\" stroke=\"#222\"/>\n"
        << "<line x1=\"" << left << "\" y1=\"" << top << "\" x2=\"" << left << "\" y2=\"" << height-bottom << "\" stroke=\"#222\"/>\n"
        << "<text x=\"520\" y=\"610\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"14\">Bloom class-owned bytes (all buckets)</text>\n"
        << "<text transform=\"translate(24 340) rotate(-90)\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"14\">Observed hint-positive rate for unseen IDs</text>\n"
        << "<line x1=\"" << left << "\" y1=\"" << y(0.01) << "\" x2=\"" << width-right << "\" y2=\"" << y(0.01) << "\" stroke=\"#bb3333\" stroke-dasharray=\"7 5\"/>\n"
        << "<text x=\"" << width-right-4 << "\" y=\"" << y(0.01)-6 << "\" text-anchor=\"end\" font-family=\"sans-serif\" font-size=\"12\" fill=\"#993333\">D009: 1%</text>\n";
    const std::array<const char*, 3> colors{"#1f77b4", "#ff7f0e", "#2ca02c"};
    for (const auto& point : points) {
        out << "<circle cx=\"" << x(point[0]) << "\" cy=\"" << y(point[1]) << "\" r=\"4\" fill=\""
            << colors[static_cast<std::size_t>(point[2])] << "\"/>\n";
    }
    out << "<text x=\"720\" y=\"54\" font-family=\"sans-serif\" font-size=\"12\" fill=\"#1f77b4\">2 retained slices</text>\n"
        << "<text x=\"720\" y=\"72\" font-family=\"sans-serif\" font-size=\"12\" fill=\"#ff7f0e\">4 retained slices</text>\n"
        << "<text x=\"720\" y=\"90\" font-family=\"sans-serif\" font-size=\"12\" fill=\"#2ca02c\">8 retained slices</text>\n"
        << "</svg>\n";
}

}  // namespace

int main(int argc, char** argv) {
    const std::string csv_path = argc > 1 ? argv[1] : "bench/dedup/results.csv";
    const std::string svg_path = argc > 2 ? argv[2] : "docs/figures/dedup-memory-fpr.svg";
    std::ofstream csv(csv_path);
    if (!csv) { std::cerr << "cannot write CSV: " << csv_path << '\n'; return 2; }
    csv << "structure,bits_per_id,retained_slices,unique_ids,duplicate_rate,event_time_span_ms,memory_bytes,allocator_delta_bytes,bytes_per_id,unseen_queries,false_positives,fpr,active_known_false_negatives,active_known_fnr,expired_id_hint_negatives,expired_id_hint_fnr,ns_per_op,seed,bloom_seed\n";
    std::vector<std::array<double, 3>> points;
    const std::array<std::size_t, 7> bits_values{4, 6, 8, 10, 12, 16, 20};
    const std::array<std::size_t, 3> slice_values{2, 4, 8};
    std::cout << std::fixed << std::setprecision(4);
    for (std::size_t slice_index = 0; slice_index < slice_values.size(); ++slice_index) {
        const auto slices = slice_values[slice_index];
        const auto unique = make_unique_ids(slices);
        const auto latest = unique.back().time_ms;
        std::mt19937_64 random(kSeed + slices);
        std::uniform_int_distribution<std::size_t> duplicate_pick(0, unique.size() - 1U);
        std::vector<Sample> stream = unique;
        const auto duplicate_count = static_cast<std::size_t>(static_cast<double>(kUniqueCount) * kDuplicateRate / (1.0 - kDuplicateRate));
        for (std::size_t i = 0; i < duplicate_count; ++i) stream.push_back(unique[duplicate_pick(random)]);

        // Mirror production's exact TTL containers: each ID is stored as a
        // dedup_cache_ key and again as a timestamp-index value.
        struct DedupState {
            std::string symbol;
            std::uint64_t event_time_ms{};
            std::string semantic_payload_sha256;
        };
        using DedupMap = std::unordered_map<std::string, DedupState>;
        using TimeMap = std::unordered_map<std::string, std::multimap<std::uint64_t, std::string>>;
        DedupMap dedup_cache;
        TimeMap dedup_by_symbol_time;
        std::size_t retained = 0;
        std::size_t exact_allocator_delta = 0;
        std::int64_t exact_ns = 0;
        {
            const auto alloc_before = allocator_live_bytes();
            const auto exact_begin = Clock::now();
            const auto horizon = static_cast<std::uint64_t>(slices) * kSliceMs;
            for (const auto& sample : stream) {
                auto& by_time = dedup_by_symbol_time["XLK"];
                while (!by_time.empty() && sample.time_ms > by_time.begin()->first &&
                       sample.time_ms - by_time.begin()->first > horizon) {
                    dedup_cache.erase(by_time.begin()->second);
                    by_time.erase(by_time.begin());
                }
                if (dedup_cache.contains(sample.id)) continue;
                dedup_cache.emplace(sample.id, DedupState{"XLK", sample.time_ms, std::string(64, 'a')});
                by_time.emplace(sample.time_ms, sample.id);
            }
            exact_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - exact_begin).count();
            exact_allocator_delta = allocator_live_bytes() - alloc_before;
            retained = dedup_cache.size();
        }
        csv << "exact_dedup_maps,0," << slices << ',' << kUniqueCount << ',' << kDuplicateRate << ','
            << (latest - unique.front().time_ms) << ',' << exact_allocator_delta << ',' << exact_allocator_delta << ','
            << static_cast<double>(exact_allocator_delta) / static_cast<double>(retained)
            << ",0,0,0,0,0,0,0," << static_cast<double>(exact_ns) / static_cast<double>(stream.size()) << ','
            << kSeed << ',' << kBloomSeed << '\n';

        const auto aggregator_alloc_before = allocator_live_bytes();
        arrakis::bar_aggregator::BarAggregator aggregator(60, 0, slices, std::chrono::milliseconds(1000), kUniqueCount + 10U);
        const auto aggregator_begin = Clock::now();
        for (const auto& sample : stream) (void)aggregator.onTrade(as_trade(sample));
        const auto aggregator_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - aggregator_begin).count();
        const auto aggregator_allocator_delta = allocator_live_bytes() - aggregator_alloc_before;
        csv << "whole_bar_aggregator_incl_bar_constituents,0," << slices << ',' << kUniqueCount << ',' << kDuplicateRate << ','
            << (latest - unique.front().time_ms) << ',' << aggregator_allocator_delta << ',' << aggregator_allocator_delta << ','
            << static_cast<double>(aggregator_allocator_delta) / static_cast<double>(aggregator.deduplication_cache_size())
            << ",0,0,0,0,0,0,0," << static_cast<double>(aggregator_ns) / static_cast<double>(stream.size()) << ','
            << kSeed << ',' << kBloomSeed << '\n';

        for (const auto bits : bits_values) {
            const auto bloom_alloc_before = allocator_live_bytes();
            arrakis::streaming::RotatingBloomHint hint({(kUniqueCount + slices - 1U) / slices,
                bits, slices - 1U, kSliceMs, kBloomSeed});
            std::size_t false_negatives = 0;
            const auto bloom_begin = Clock::now();
            for (const auto& sample : stream) {
                (void)hint.maybe_contains(sample.id, sample.time_ms);
                hint.insert(sample.id, sample.time_ms);
            }
            const auto bloom_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - bloom_begin).count();
            const auto current_epoch = latest / kSliceMs;
            const auto earliest_active_epoch = current_epoch >= slices - 1U ? current_epoch - (slices - 1U) : 0U;
            for (const auto& sample : unique) {
                if (sample.time_ms / kSliceMs >= earliest_active_epoch &&
                    !hint.maybe_contains(sample.id, latest)) ++false_negatives;
            }
            std::size_t false_positives = 0;
            constexpr std::size_t query_count = 10'000;
            for (std::size_t i = 0; i < query_count; ++i) {
                const auto id = "unseen:" + std::to_string(kSeed) + ":" + std::to_string(i);
                false_positives += static_cast<std::size_t>(hint.maybe_contains(id, latest));
            }
            const double fpr = static_cast<double>(false_positives) / static_cast<double>(query_count);
            std::size_t expired_negative = 0;
            const auto expired_at = latest + static_cast<std::uint64_t>(slices + 1U) * kSliceMs;
            for (const auto& sample : unique) expired_negative += static_cast<std::size_t>(!hint.maybe_contains(sample.id, expired_at));
            const auto bytes = hint.owned_bytes();
            const auto bloom_allocator_delta = allocator_live_bytes() - bloom_alloc_before;
            const auto retained_slices = slices;
            const auto bytes_per_id = static_cast<double>(bytes) / static_cast<double>(kUniqueCount);
            csv << "rotating_bloom_hint," << bits << ',' << retained_slices << ',' << kUniqueCount << ','
                << kDuplicateRate << ',' << (latest - unique.front().time_ms) << ',' << bytes << ',' << bloom_allocator_delta << ','
                << bytes_per_id << ',' << query_count << ',' << false_positives << ',' << fpr << ','
                << false_negatives << ',' << static_cast<double>(false_negatives) / static_cast<double>(kUniqueCount) << ','
                << expired_negative << ',' << static_cast<double>(expired_negative) / static_cast<double>(kUniqueCount) << ','
                << static_cast<double>(bloom_ns) / static_cast<double>(stream.size()) << ',' << kSeed << ',' << kBloomSeed << '\n';
            points.push_back({static_cast<double>(bytes), fpr, static_cast<double>(slice_index)});
        }
    }
    csv.close();
    svg(svg_path, points);
    std::cout << "wrote " << csv_path << " and " << svg_path << "\n";
    return 0;
}
