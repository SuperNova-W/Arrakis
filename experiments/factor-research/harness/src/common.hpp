#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace factor {
namespace fs = std::filesystem;

// Last development session. Anything later is sealed or already inspected (PROTOCOL.md).
inline constexpr std::string_view cutoff = "2022-12-30";
inline constexpr std::array<std::string_view, 18> symbols{
    "XLC", "XLY", "XLP", "XLE", "XLF", "XLV", "XLI", "XLB", "XLRE",
    "XLK", "XLU", "SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
inline constexpr std::array<std::string_view, 6> targets{
    "next_close_up", "fwd5_up", "next_session_up", "fwd20_up", "excess5_up", "next_var"};

// Parsing and hashing helpers.
std::vector<std::string> csv(std::string_view line);
std::vector<std::string> tsv(std::string_view line);
void require(bool ok, const std::string& message);
std::string sha256(const fs::path& path);
std::string date_of(std::int64_t seconds);
double mean(const std::vector<double>& x, std::size_t first, std::size_t last);
double sd(const std::vector<double>& x, std::size_t first, std::size_t last);

// Throws when an ISO date (YYYY-MM-DD) is after the development cutoff.
void require_not_late(std::string_view date, std::string_view what);
}  // namespace factor
