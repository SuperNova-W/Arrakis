#include "arrakis/market/finnhub_message.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/market/trade_silence.hpp"
#include "arrakis/runtime/metrics.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void parses_batched_trade_messages() {
    constexpr auto payload = R"json({
        "type":"trade",
        "data":[
            {"s":"IWM","p":126.55,"t":1721577104208,"v":3,"c":["@","I"]},
            {"s":"IWM","p":126.56,"t":1721577104209,"v":1.5}
        ]
    })json";

    const auto frame = arrakis::market::parse_finnhub_frame(payload);
    assert(frame.controls.empty());
    assert(frame.trades.size() == 2);

    const auto& trade = frame.trades.front();
    assert(trade.symbol == "IWM");
    assert(trade.price == 126.55);
    assert(trade.size == 3.0);
    assert(trade.timestamp_ms == 1721577104208);
    assert(trade.conditions.size() == 2);

    const auto normalized = arrakis::market::trade_event_to_json(trade);
    assert(normalized.find("\"event_type\":\"trade\"") != std::string::npos);
    assert(normalized.find("\"source\":\"finnhub\"") != std::string::npos);
    assert(normalized.find("\"symbol\":\"IWM\"") != std::string::npos);
}

void parses_error_messages() {
    constexpr auto payload = R"json({"type":"error","msg":"invalid token"})json";
    const auto frame = arrakis::market::parse_finnhub_frame(payload);
    assert(frame.controls.size() == 1);
    assert(frame.controls.front().kind == arrakis::market::ControlKind::error);
    assert(frame.controls.front().message == "invalid token");
}

void rejects_non_array_frames() {
    bool threw = false;
    try {
        static_cast<void>(arrakis::market::parse_finnhub_frame(R"json([{"type":"ping"}])json"));
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void normalizes_frames_with_stable_occurrence_and_legacy_hash_separately() {
    constexpr auto payload = R"json({"type":"trade","data":[{"s":"XLK","p":100.0,"t":1721577104208,"v":3},{"s":"XLK","p":100.0,"t":1721577104208,"v":3}]})json";
    const auto first = arrakis::market::normalize_finnhub_frame(payload, "finnhub", "session-a", 4, 9, 1'721'577'104'209ULL);
    const auto repeated = arrakis::market::normalize_finnhub_frame(payload, "finnhub", "session-a", 5, 10, 1'721'577'104'210ULL);
    assert(first.size() == 2);
    assert(first[0].legacy_content_event_id == repeated[0].legacy_content_event_id);
    assert(first[0].event_id != repeated[0].event_id);
    assert(first[0].source_occurrence_id == "session-a:4:9:0");
    assert(first[0].event_id == first[0].source_occurrence_id);
    assert(first[1].source_occurrence_id == "session-a:4:9:1");
    assert(first[0].source_occurrence_id != repeated[0].source_occurrence_id);
    assert(first[0].received_timestamp_unix_ms == 1'721'577'104'209ULL);
}

void semantic_digest_ignores_transport_metadata_but_detects_value_conflicts() {
    constexpr auto payload = R"json({"type":"trade","data":[{"s":"XLK","p":100.0,"t":1721577104208,"v":0}]})json";
    auto first = arrakis::market::normalize_finnhub_frame(payload, "finnhub", "session-a", 4, 9, 1000).front();
    auto same_trade = first;
    same_trade.received_timestamp_unix_ms = 9000;
    same_trade.load_source = "real_captured_replay";
    same_trade.replay_factor = 7.0;
    assert(arrakis::market::semantic_trade_sha256(first) == arrakis::market::semantic_trade_sha256(same_trade));
    same_trade.price += 1.0;
    assert(arrakis::market::semantic_trade_sha256(first) != arrakis::market::semantic_trade_sha256(same_trade));
}

std::string metrics_render_fixed_histograms_and_counter_families() {
    arrakis::runtime::Metrics metrics;
    metrics.increment("arrakis_late_events_total");
    metrics.increment("arrakis_dedup_exact_duplicates_total{mode=\"exact_ram\"}", 2);
    metrics.set_seconds("arrakis_watermark_lag_seconds{symbol=\"XLK\"}", 0.012);
    metrics.observe_seconds("arrakis_stage_duration_seconds{stage=\"consume_to_watermark\"}", 0.0001);
    metrics.observe_seconds("arrakis_stage_duration_seconds{stage=\"consume_to_watermark\"}", 30.0);
    metrics.observe_seconds("arrakis_event_time_lag_seconds", 0.2);
    metrics.increment("arrakis_late_events_total");
    metrics.increment("arrakis_market_events_processed_total");
    metrics.increment("arrakis_dedup_total{mode=\"per_record\"}");
    metrics.increment("arrakis_dedup_exact_duplicates_total{mode=\"per_record\"}");
    metrics.observe_seconds("arrakis_checkpoint_duration_seconds{store=\"postgres\",mode=\"per_record\"}", 0.01);
    metrics.set("kafka_consumer_partition_lag_messages{partition=\"0\"}", 3);
    const auto text = metrics.render();
    assert(text.find("# TYPE arrakis_late_events_total counter\n") != std::string::npos);
    assert(text.find("# TYPE arrakis_watermark_lag_seconds gauge\n") != std::string::npos);
    assert(text.find("# TYPE arrakis_stage_duration_seconds histogram\n") != std::string::npos);
    assert(text.find("arrakis_dedup_exact_duplicates_total{mode=\"exact_ram\"} 2\n") != std::string::npos);
    assert(text.find("arrakis_watermark_lag_seconds{symbol=\"XLK\"} 0.012\n") != std::string::npos);
    assert(text.find("arrakis_stage_duration_seconds_bucket{le=\"0.0001\",stage=\"consume_to_watermark\"} 1\n") != std::string::npos);
    assert(text.find("arrakis_stage_duration_seconds_bucket{le=\"30.0000\",stage=\"consume_to_watermark\"} 2\n") != std::string::npos);
    assert(text.find("arrakis_stage_duration_seconds_bucket{le=\"+Inf\",stage=\"consume_to_watermark\"} 2\n") != std::string::npos);
    assert(text.find("arrakis_stage_duration_seconds_count{stage=\"consume_to_watermark\"} 2\n") != std::string::npos);
    assert(text.find("arrakis_event_time_lag_seconds_count 1\n") != std::string::npos);
    assert(text.find("arrakis_checkpoint_duration_seconds_count{store=\"postgres\",mode=\"per_record\"} 1\n") != std::string::npos);
    assert(text.find("kafka_consumer_partition_lag_messages{partition=\"0\"} 3\n") != std::string::npos);
    return text;
}

void trade_silence_counts_only_an_open_market() {
    using namespace std::chrono_literals;
    const auto start = arrakis::market::TradeSilence::Clock::time_point{} + 1h;
    arrakis::market::TradeSilence silence(start);
    silence.subscribed(start);
    // Overnight, only pings arrive.
    assert(silence.observe(start + 2h, false) == 0s);
    assert(!silence.connection_is_stale(start + 2h, 180s));

    // The market opens and the connection stays silent, as on 2026-12-28.
    assert(silence.observe(start + 2h + 179s, true) == 179s);
    assert(!silence.connection_is_stale(start + 2h + 179s, 180s));
    assert(silence.observe(start + 2h + 180s, true) == 180s);
    assert(silence.connection_is_stale(start + 2h + 180s, 180s));

    // A new connection gets its own full wait, while the reported silence keeps growing.
    silence.subscribed(start + 2h + 185s);
    assert(!silence.connection_is_stale(start + 2h + 300s, 180s));
    assert(silence.observe(start + 2h + 300s, true) == 300s);

    silence.trade_received(start + 2h + 301s);
    assert(silence.observe(start + 2h + 302s, true) == 1s);
    assert(!silence.connection_is_stale(start + 2h + 400s, 180s));
}

}  // namespace

int main(int argc, char** argv) {
    parses_batched_trade_messages();
    parses_error_messages();
    rejects_non_array_frames();
    normalizes_frames_with_stable_occurrence_and_legacy_hash_separately();
    semantic_digest_ignores_transport_metadata_but_detects_value_conflicts();
    trade_silence_counts_only_an_open_market();
    const auto metrics_text = metrics_render_fixed_histograms_and_counter_families();
    if (argc == 2 && std::string(argv[1]) == "--metrics-exposition") {
        std::cout << metrics_text;
        return 0;
    }
    std::cout << "All market-core tests passed\n";
}
