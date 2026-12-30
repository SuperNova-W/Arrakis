#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace arrakis::streaming {

// Opt-in deterministic watermark candidate. It consumes recorded event-time
// and monotonic receive time; it never consults wall clock or another symbol's
// event-time progress. Feed-idleness uses the shared receive clock only to
// detect inactivity, then advances an idle symbol to its own event-time max.
class WatermarkCandidate final {
public:
    enum class Policy { fixed_event_time_lag, feed_idleness };

    struct Config final {
        Policy policy{Policy::fixed_event_time_lag};
        std::uint64_t allowed_lateness_ms{};
        std::uint64_t idle_timeout_ns{};
        std::string source_clock_domain;
    };
    struct SymbolState final {
        std::string symbol;
        std::uint64_t maximum_event_time_ms{};
        std::uint64_t watermark_ms{};
        std::uint64_t last_receive_monotonic_ns{};
        bool has_receive_time{};
    };
    struct Advance final {
        enum class Reason { event_time_lag, feed_idleness };
        std::string symbol;
        std::uint64_t watermark_ms{};
        Reason reason{Reason::event_time_lag};
    };
    struct Checkpoint final {
        std::uint32_t version{1};
        Policy policy{Policy::fixed_event_time_lag};
        std::uint64_t allowed_lateness_ms{};
        std::uint64_t idle_timeout_ns{};
        std::string source_clock_domain;
        std::uint64_t last_receive_monotonic_ns{};
        std::vector<SymbolState> symbols;
    };

    explicit WatermarkCandidate(Config config) : config_(config) {
        if (config_.policy == Policy::feed_idleness && config_.idle_timeout_ns == 0U) {
            throw std::invalid_argument("feed-idleness policy requires a positive timeout");
        }
    }

    [[nodiscard]] std::vector<Advance> on_trade(std::string_view symbol,
                                                std::uint64_t event_time_ms,
                                                std::uint64_t receive_monotonic_ns,
                                                std::string_view source_clock_domain,
                                                bool has_source_receive_time = true) {
        if (symbol.empty() || event_time_ms == 0U) throw std::invalid_argument("watermark trade identity/time is invalid");
        if (has_source_receive_time && config_.source_clock_domain.empty()) {
            if (source_clock_domain.empty()) throw std::invalid_argument("present source receive time needs a clock domain");
            config_.source_clock_domain = std::string(source_clock_domain);
        }
        if (has_source_receive_time && source_clock_domain != config_.source_clock_domain) {
            throw std::invalid_argument("source receive clock domain changed; refuse non-deterministic watermark progress");
        }
        if (has_source_receive_time && have_receive_time_ && receive_monotonic_ns < last_receive_monotonic_ns_) {
            throw std::invalid_argument("shared monotonic receive clock regressed");
        }
        if (has_source_receive_time) {
            last_receive_monotonic_ns_ = receive_monotonic_ns;
            have_receive_time_ = true;
        }
        std::vector<Advance> advances;
        if (has_source_receive_time && config_.policy == Policy::feed_idleness) {
            for (auto& [known_symbol, state] : symbols_) {
                if (!state.has_receive_time) continue;
                const auto gap = receive_monotonic_ns - state.last_receive_monotonic_ns;
                if (gap >= config_.idle_timeout_ns && state.maximum_event_time_ms > state.watermark_ms) {
                    state.watermark_ms = state.maximum_event_time_ms;
                    advances.push_back({known_symbol, state.watermark_ms, Advance::Reason::feed_idleness});
                }
            }
        }
        auto& state = symbols_[std::string(symbol)];
        state.maximum_event_time_ms = std::max(state.maximum_event_time_ms, event_time_ms);
        if (!has_source_receive_time) {
            // A newer unclocked observation supersedes the last known receive
            // time. Keeping the old timestamp would let another symbol's
            // later clock observation falsely idle-promote this symbol.
            state.last_receive_monotonic_ns = 0U;
            state.has_receive_time = false;
        }
        const auto candidate = state.maximum_event_time_ms > config_.allowed_lateness_ms
            ? state.maximum_event_time_ms - config_.allowed_lateness_ms : 0U;
        if (candidate > state.watermark_ms) {
            state.watermark_ms = candidate;
            advances.push_back({std::string(symbol), state.watermark_ms, Advance::Reason::event_time_lag});
        }
        if (has_source_receive_time) {
            state.last_receive_monotonic_ns = receive_monotonic_ns;
            state.has_receive_time = true;
        }
        return advances;
    }

    [[nodiscard]] Checkpoint snapshot() const {
        Checkpoint result;
        result.policy = config_.policy;
        result.allowed_lateness_ms = config_.allowed_lateness_ms;
        result.idle_timeout_ns = config_.idle_timeout_ns;
        result.source_clock_domain = config_.source_clock_domain;
        result.last_receive_monotonic_ns = last_receive_monotonic_ns_;
        result.symbols.reserve(symbols_.size());
        for (const auto& [symbol, state] : symbols_) result.symbols.push_back({symbol, state.maximum_event_time_ms,
            state.watermark_ms, state.last_receive_monotonic_ns, state.has_receive_time});
        return result;
    }

    // Call only as part of an atomic adapter checkpoint when the persisted
    // source clock domain changes (for example after a recorder process restart).
    // Exact occurrence deduplication must run first. Per-symbol watermarks and
    // event-time maxima survive; old numeric receive times are discarded so a
    // new process uptime cannot make every old symbol appear idle immediately.
    void rebase_source_clock_domain(std::string new_domain) {
        if (new_domain.empty() || new_domain == config_.source_clock_domain) {
            throw std::invalid_argument("explicit watermark clock rebase requires a distinct nonempty domain");
        }
        config_.source_clock_domain = std::move(new_domain);
        last_receive_monotonic_ns_ = 0U;
        have_receive_time_ = false;
        for (auto& [symbol, state] : symbols_) {
            static_cast<void>(symbol);
            state.last_receive_monotonic_ns = 0U;
            state.has_receive_time = false;
        }
    }

    void restore(const Checkpoint& snapshot) {
        if (snapshot.version != 1U || snapshot.policy != config_.policy ||
            snapshot.allowed_lateness_ms != config_.allowed_lateness_ms ||
            snapshot.idle_timeout_ns != config_.idle_timeout_ns ||
            (!config_.source_clock_domain.empty() && snapshot.source_clock_domain != config_.source_clock_domain)) {
            throw std::invalid_argument("watermark checkpoint version/config/source clock domain mismatch");
        }
        std::map<std::string, InternalState, std::less<>> restored;
        std::uint64_t maximum_symbol_receive = 0;
        bool have_symbol_receive = false;
        for (const auto& state : snapshot.symbols) {
            if (state.symbol.empty() || state.watermark_ms > state.maximum_event_time_ms ||
                (!state.has_receive_time && state.last_receive_monotonic_ns != 0U) ||
                !restored.emplace(state.symbol, InternalState{state.maximum_event_time_ms,
                    state.watermark_ms, state.last_receive_monotonic_ns, state.has_receive_time}).second) {
                throw std::invalid_argument("invalid or duplicate watermark checkpoint state");
            }
            if (state.has_receive_time) {
                maximum_symbol_receive = std::max(maximum_symbol_receive, state.last_receive_monotonic_ns);
                have_symbol_receive = true;
            }
        }
        if (snapshot.last_receive_monotonic_ns < maximum_symbol_receive ||
            (!have_symbol_receive && snapshot.last_receive_monotonic_ns != 0U)) {
            throw std::invalid_argument("watermark checkpoint receive clock high watermark is inconsistent");
        }
        symbols_ = std::move(restored);
        config_.source_clock_domain = snapshot.source_clock_domain;
        last_receive_monotonic_ns_ = snapshot.last_receive_monotonic_ns;
        have_receive_time_ = have_symbol_receive;
    }

    [[nodiscard]] std::uint64_t watermark_for(std::string_view symbol) const noexcept {
        const auto found = symbols_.find(symbol);
        return found == symbols_.end() ? 0U : found->second.watermark_ms;
    }

private:
    struct InternalState final {
        std::uint64_t maximum_event_time_ms{};
        std::uint64_t watermark_ms{};
        std::uint64_t last_receive_monotonic_ns{};
        bool has_receive_time{};
    };

    Config config_;
    std::map<std::string, InternalState, std::less<>> symbols_;
    std::uint64_t last_receive_monotonic_ns_{};
    bool have_receive_time_{};
};

}  // namespace arrakis::streaming
