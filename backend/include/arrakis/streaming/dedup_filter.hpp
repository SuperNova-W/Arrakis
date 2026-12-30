#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace arrakis::streaming {

// Memory-bounded prefilter hint for an exact, durable identity ledger.
// A false result only means "not observed by this cache"; callers MUST still
// execute their durable exact insert/conflict transaction for every identity.
// A true result only warrants an exact ledger lookup and never suppresses input.
class RotatingBloomHint final {
public:
    struct Config final {
        std::size_t expected_unique_ids_per_slice{};
        std::size_t bits_per_expected_id{};
        std::size_t active_slices{};
        std::uint64_t slice_duration_ms{};
        std::uint64_t hash_seed{};
    };

    explicit RotatingBloomHint(const Config config) : config_(config) {
        if (config_.expected_unique_ids_per_slice == 0 || config_.bits_per_expected_id < 1 ||
            config_.active_slices == 0 || config_.slice_duration_ms == 0 ||
            config_.active_slices == std::numeric_limits<std::size_t>::max() ||
            config_.expected_unique_ids_per_slice >
                std::numeric_limits<std::size_t>::max() / config_.bits_per_expected_id) {
            throw std::invalid_argument("invalid rotating Bloom hint configuration");
        }
        const auto target = config_.expected_unique_ids_per_slice * config_.bits_per_expected_id;
        const auto words = target / 64U + static_cast<std::size_t>(target % 64U != 0U);
        const auto bucket_count = config_.active_slices + 1U;
        constexpr auto maximum_owned_bytes = 256U * 1024U * 1024U;
        if (words == 0 || words > std::numeric_limits<std::size_t>::max() / 64U ||
            bucket_count > std::numeric_limits<std::size_t>::max() / words ||
            bucket_count > std::numeric_limits<std::size_t>::max() / sizeof(Bucket) ||
            bucket_count * words > maximum_owned_bytes / sizeof(std::uint64_t) ||
            bucket_count * sizeof(Bucket) > maximum_owned_bytes - bucket_count * words * sizeof(std::uint64_t)) {
            throw std::invalid_argument("rotating Bloom hint allocation overflows size_t");
        }
        bits_per_slice_ = words * 64U;
        buckets_.resize(config_.active_slices + 1U);
        for (auto& bucket : buckets_) bucket.words.assign(words, 0U);
    }

    // Advances the per-instance event-time high watermark monotonically.
    [[nodiscard]] bool maybe_contains(std::string_view identity, std::uint64_t event_time_ms) {
        if (identity.empty()) throw std::invalid_argument("Bloom identity cannot be empty");
        advance(event_time_ms);
        for (const auto& bucket : buckets_) {
            if (!bucket.initialized || !is_active(bucket.epoch)) continue;
            if (bucket_maybe_contains(bucket, identity)) return true;
        }
        return false;
    }

    // Insert into the event-time bucket. Values older than the active horizon
    // are conservatively inserted into the current bucket (extra false
    // positives only); event-time regressions never rotate the clock backward.
    void insert(std::string_view identity, std::uint64_t event_time_ms) {
        if (identity.empty()) throw std::invalid_argument("Bloom identity cannot be empty");
        advance(event_time_ms);
        auto epoch = event_time_ms / config_.slice_duration_ms;
        if (!is_active(epoch)) epoch = current_epoch_;
        auto& bucket = bucket_for(epoch);
        bucket.epoch = epoch;
        bucket.initialized = true;
        const auto [first, step] = hashes(identity);
        for (std::size_t i = 0; i < hash_count(); ++i) {
            const auto index = static_cast<std::size_t>((first + static_cast<std::uint64_t>(i) * step) % bits_per_slice_);
            bucket.words[index / 64U] |= std::uint64_t{1} << (index % 64U);
        }
    }

    [[nodiscard]] std::size_t owned_bytes() const noexcept {
        std::size_t words = 0;
        for (const auto& bucket : buckets_) words += bucket.words.capacity();
        return words * sizeof(std::uint64_t) + buckets_.capacity() * sizeof(Bucket);
    }
    [[nodiscard]] std::size_t bucket_count() const noexcept { return buckets_.size(); }
    [[nodiscard]] std::size_t bits_per_slice() const noexcept { return bits_per_slice_; }
    [[nodiscard]] std::uint64_t high_watermark_ms() const noexcept { return high_watermark_ms_; }
    [[nodiscard]] std::uint64_t maximum_expiration_slack_ms() const noexcept {
        return config_.slice_duration_ms;
    }

private:
    struct Bucket final {
        std::uint64_t epoch{};
        bool initialized{};
        std::vector<std::uint64_t> words;
    };

    [[nodiscard]] static std::uint64_t mix(std::uint64_t value) noexcept {
        value ^= value >> 30U;
        value *= 0xbf58476d1ce4e5b9ULL;
        value ^= value >> 27U;
        value *= 0x94d049bb133111ebULL;
        return value ^ (value >> 31U);
    }
    [[nodiscard]] std::pair<std::uint64_t, std::uint64_t> hashes(std::string_view value) const noexcept {
        std::uint64_t first = 14695981039346656037ULL ^ config_.hash_seed;
        for (const char raw_byte : value) {
            const auto byte = static_cast<unsigned char>(raw_byte);
            first ^= byte;
            first *= 1099511628211ULL;
        }
        first = mix(first);
        auto second = mix(first ^ config_.hash_seed ^ 0x9e3779b97f4a7c15ULL) | 1ULL;
        return {first, second};
    }
    [[nodiscard]] std::size_t hash_count() const noexcept {
        const auto count = config_.bits_per_expected_id >= 24U
            ? 16U : (config_.bits_per_expected_id * 693147U) / 1000000U;
        return std::clamp<std::size_t>(count, 1U, 16U);
    }
    void advance(std::uint64_t event_time_ms) {
        high_watermark_ms_ = std::max(high_watermark_ms_, event_time_ms);
        current_epoch_ = high_watermark_ms_ / config_.slice_duration_ms;
        for (auto& bucket : buckets_) {
            if (bucket.initialized && !is_active(bucket.epoch)) {
                std::fill(bucket.words.begin(), bucket.words.end(), 0U);
                bucket.initialized = false;
            }
        }
    }
    [[nodiscard]] bool is_active(std::uint64_t epoch) const noexcept {
        const auto earliest = current_epoch_ > config_.active_slices
            ? current_epoch_ - static_cast<std::uint64_t>(config_.active_slices) : 0U;
        return epoch >= earliest && epoch <= current_epoch_;
    }
    Bucket& bucket_for(std::uint64_t epoch) noexcept { return buckets_[epoch % buckets_.size()]; }
    [[nodiscard]] bool bucket_maybe_contains(const Bucket& bucket, std::string_view identity) const noexcept {
        const auto [first, step] = hashes(identity);
        for (std::size_t i = 0; i < hash_count(); ++i) {
            const auto index = static_cast<std::size_t>((first + static_cast<std::uint64_t>(i) * step) % bits_per_slice_);
            if ((bucket.words[index / 64U] & (std::uint64_t{1} << (index % 64U))) == 0U) return false;
        }
        return true;
    }

    Config config_;
    std::size_t bits_per_slice_{};
    std::vector<Bucket> buckets_;
    std::uint64_t high_watermark_ms_{};
    std::uint64_t current_epoch_{};
};

}  // namespace arrakis::streaming
