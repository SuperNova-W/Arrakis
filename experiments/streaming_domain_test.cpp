#include "arrakis/streaming/dedup_filter.hpp"
#include "arrakis/streaming/watermark.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <iostream>
#include <limits>
#include <vector>

int main() {
    using arrakis::streaming::RotatingBloomHint;
    using arrakis::streaming::WatermarkCandidate;

    RotatingBloomHint bloom({100U, 10U, 2U, 1000U, 0xabcddcbaU});
    assert(!bloom.maybe_contains("capture-A", 100U));
    bloom.insert("capture-A", 100U);
    assert(bloom.maybe_contains("capture-A", 100U));
    assert(bloom.owned_bytes() > 0U);
    assert(bloom.bucket_count() == 3U);
    assert(bloom.maximum_expiration_slack_ms() == 1000U);
    // A clock regression cannot restore expired buckets or move the horizon back.
    assert(!bloom.maybe_contains("capture-A", 3100U));
    assert(bloom.high_watermark_ms() == 3100U);
    bool oversized_filter_rejected = false;
    try {
        RotatingBloomHint oversized({std::numeric_limits<std::size_t>::max(), 1024U, 256U, 1U, 1U});
        static_cast<void>(oversized);
    } catch (const std::invalid_argument&) {
        oversized_filter_rejected = true;
    }
    assert(oversized_filter_rejected);
    bloom.insert("late-observation", 0U);
    assert(bloom.maybe_contains("late-observation", 200U));
    assert(bloom.high_watermark_ms() == 3100U);

    RotatingBloomHint seeded({1000U, 12U, 4U, 100U, 0x31415926U});
    std::mt19937_64 rng(0x5eed1234ULL);
    std::vector<std::string> inserted;
    inserted.reserve(50000U);
    std::size_t false_positives = 0;
    for (std::uint64_t i = 0; i < 50000U; ++i) {
        const auto event_ms = i * 2U;
        const auto key = "random-occurrence-" + std::to_string(i);
        assert(!seeded.maybe_contains(key, event_ms));
        seeded.insert(key, event_ms);
        assert(seeded.maybe_contains(key, event_ms));
        inserted.push_back(key);
        for (int sample = 0; sample < 2; ++sample) {
            const auto prior = static_cast<std::size_t>(rng() % inserted.size());
            const auto sampled_key = inserted[prior];
            const auto prior_index = static_cast<std::uint64_t>(prior);
            if (i - prior_index <= 200U) assert(seeded.maybe_contains(sampled_key, event_ms));
        }
        if (seeded.maybe_contains("never-inserted-" + std::to_string(i), event_ms)) ++false_positives;
    }
    if (false_positives > 50000U) throw std::runtime_error("Bloom hint false-positive count exceeds query count");

    WatermarkCandidate candidate({WatermarkCandidate::Policy::feed_idleness, 30000U, 5000000U, "capture-session:1"});
    static_cast<void>(candidate.on_trade("A", 120000U, 1000000000U, "capture-session:1"));
    const auto promotion = candidate.on_trade("B", 180000U, 1005000000U, "capture-session:1");
    assert(promotion.size() == 2U);
    assert(promotion.front().symbol == "A");
    assert(promotion.front().watermark_ms == 120000U);
    const auto resume = candidate.on_trade("A", 60000U, 1010000000U, "capture-session:1");
    assert(candidate.watermark_for("A") == 120000U);
    assert(resume.size() == 1U);
    assert(resume.front().symbol == "B" && resume.front().watermark_ms == 180000U);

    WatermarkCandidate self_resume({WatermarkCandidate::Policy::feed_idleness, 30000U, 5000000U, "self:1"});
    static_cast<void>(self_resume.on_trade("A", 120000U, 1000000000U, "self:1"));
    const auto self_promotion = self_resume.on_trade("A", 60000U, 1005000000U, "self:1");
    assert(self_resume.watermark_for("A") == 120000U);
    assert(self_promotion.size() == 1U && self_promotion.front().watermark_ms == 120000U);

    WatermarkCandidate recovered({WatermarkCandidate::Policy::feed_idleness, 30000U, 5000000U, "capture-session:1"});
    recovered.restore(candidate.snapshot());
    assert(recovered.watermark_for("A") == 120000U);
    bool regressed_clock_rejected = false;
    try {
        static_cast<void>(recovered.on_trade("A", 121000U, 1000000000U, "capture-session:1"));
    } catch (const std::invalid_argument&) {
        regressed_clock_rejected = true;
    }
    assert(regressed_clock_rejected);
    bool clock_domain_change_rejected = false;
    try {
        static_cast<void>(recovered.on_trade("A", 121000U, 1011000000U, "other-capture-session"));
    } catch (const std::invalid_argument&) {
        clock_domain_change_rejected = true;
    }
    assert(clock_domain_change_rejected);
    candidate.rebase_source_clock_domain("capture-session:2");
    assert(candidate.watermark_for("A") == 120000U);
    const auto rebased = candidate.on_trade("C", 240000U, 10U, "capture-session:2");
    assert(candidate.watermark_for("A") == 120000U);
    assert(candidate.watermark_for("C") == 210000U);
    assert(rebased.size() == 1U && rebased.front().symbol == "C");
    WatermarkCandidate recovered_rebased({WatermarkCandidate::Policy::feed_idleness, 30000U, 5000000U, "capture-session:2"});
    recovered_rebased.restore(candidate.snapshot());
    assert(recovered_rebased.watermark_for("A") == 120000U);

    WatermarkCandidate continuous({WatermarkCandidate::Policy::feed_idleness, 5000U, 5000000U, "continuous:1"});
    static_cast<void>(continuous.on_trade("XLK", 10000U, 10U, "continuous:1"));
    const auto advancing = continuous.on_trade("XLK", 20000U, 20U, "continuous:1");
    assert(!advancing.empty() && advancing.back().watermark_ms == 15000U);
    assert(continuous.watermark_for("XLK") == 15000U);

    WatermarkCandidate missing_clock({WatermarkCandidate::Policy::feed_idleness, 40000U, 5U, "source:clock"});
    static_cast<void>(missing_clock.on_trade("A", 100000U, 10U, "source:clock"));
    const auto unclocked_a = missing_clock.on_trade("A", 200000U, 0U, "", false);
    assert(!unclocked_a.empty() && missing_clock.watermark_for("A") == 160000U);
    const auto known_b = missing_clock.on_trade("B", 300000U, 20U, "source:clock");
    assert(std::none_of(known_b.begin(), known_b.end(), [](const auto& advance) {
        return advance.symbol == "A" && advance.reason == WatermarkCandidate::Advance::Reason::feed_idleness;
    }));
    const auto missing_snapshot = missing_clock.snapshot();
    const auto a_state = std::find_if(missing_snapshot.symbols.begin(), missing_snapshot.symbols.end(),
        [](const auto& state) { return state.symbol == "A"; });
    assert(a_state != missing_snapshot.symbols.end() && !a_state->has_receive_time && a_state->last_receive_monotonic_ns == 0U);
    WatermarkCandidate missing_clock_restored({WatermarkCandidate::Policy::feed_idleness, 40000U, 5U, "source:clock"});
    missing_clock_restored.restore(missing_snapshot);
    const auto known_c = missing_clock_restored.on_trade("C", 350000U, 30U, "source:clock");
    assert(std::none_of(known_c.begin(), known_c.end(), [](const auto& advance) {
        return advance.symbol == "A" && advance.reason == WatermarkCandidate::Advance::Reason::feed_idleness;
    }));

    WatermarkCandidate changed_config({WatermarkCandidate::Policy::fixed_event_time_lag, 30000U, 5000000U, "capture-session:1"});
    bool checkpoint_config_change_rejected = false;
    try {
        changed_config.restore(candidate.snapshot());
    } catch (const std::invalid_argument&) {
        checkpoint_config_change_rejected = true;
    }
    assert(checkpoint_config_change_rejected);

    WatermarkCandidate fixed({WatermarkCandidate::Policy::fixed_event_time_lag, 5000U, 0U, "source:7"});
    static_cast<void>(fixed.on_trade("XLK", 10000U, 1U, "source:7"));
    static_cast<void>(fixed.on_trade("XLK", 8000U, 2U, "source:7"));
    assert(fixed.watermark_for("XLK") == 5000U);
    std::cout << "domain_property_seed=0x5eed1234 bloom_insertions=50000 seeded_unseen_queries=50000 false_positive_count="
              << false_positives << "\n";
}
