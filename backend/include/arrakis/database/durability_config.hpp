#pragma once

#include <charconv>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace arrakis::database {

struct DurabilitySessionOptions final {
    std::string_view synchronous_commit{"on"};
    std::optional<int> commit_delay_us;
    std::optional<int> commit_siblings;
};

inline int parse_bounded_pg_integer(std::string_view value, int maximum,
                                    std::string_view name) {
    int parsed{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (value.empty() || error != std::errc{} || end != value.data() + value.size() ||
        parsed < 0 || parsed > maximum) {
        throw std::invalid_argument(std::string(name) + " must be an integer in [0," +
                                    std::to_string(maximum) + "]");
    }
    return parsed;
}

inline DurabilitySessionOptions parse_durability_session_options(
    std::string_view synchronous_commit, std::optional<std::string_view> commit_delay,
    std::optional<std::string_view> commit_siblings) {
    if (synchronous_commit != "on" && synchronous_commit != "off" &&
        synchronous_commit != "local") {
        throw std::invalid_argument(
            "ARRAKIS_PG_SYNCHRONOUS_COMMIT must be on, off, or local");
    }
    DurabilitySessionOptions result{synchronous_commit, std::nullopt, std::nullopt};
    if (commit_delay) result.commit_delay_us = parse_bounded_pg_integer(*commit_delay, 100000,
                                                                       "ARRAKIS_PG_COMMIT_DELAY_US");
    if (commit_siblings) result.commit_siblings = parse_bounded_pg_integer(*commit_siblings, 1000,
                                                                          "ARRAKIS_PG_COMMIT_SIBLINGS");
    return result;
}

}  // namespace arrakis::database
