// Aligned daily return series for the 18 ETFs, spliced from long-history proxies (PROTOCOL.md, round 2).
#pragma once

#include <array>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "market_calendar.hpp"

namespace round2 {

namespace fs = std::filesystem;
using factor_events::Day;
using Series = std::vector<double>;  // one value per session; NaN = missing

inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
inline constexpr std::size_t kAssets = 18;
inline constexpr std::array<const char*, kAssets> kSymbols{
    "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU",
    "XLV", "XLY", "SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"};
enum Index : std::size_t { kSpy = 11, kQqq = 12, kIwm = 13, kTlt = 14, kHyg = 15, kGld = 16, kUso = 17 };

struct Market {
  std::vector<Day> dates;                 // sessions, ascending
  std::array<Series, kAssets> ret;        // simple close-to-close return into session k
  std::array<std::vector<bool>, kAssets> is_etf;  // return k comes from the ETF itself, not a proxy
  std::array<std::vector<bool>, kAssets> quoted;  // return k rests on real quotes for both sessions, so it may be a label
  Series bond10;                          // 10-year Treasury return into session k
  Series vix;                             // same-session close
  Series y10, y2, baa;                    // FRED value that was public by session k (lagged one session)
  std::map<std::string, std::map<Day, double>> dividends;  // SPDR funds: ex-date and dollars, from the issuer
  std::array<Series, kAssets> close;      // split-adjusted ETF close of session k
};

// Price return of a par bond bought at `yield_before` (percent) and repriced one session later, plus carry.
double par_bond_return(double yield_before, double yield_after, int years);

// Reads every input and drops anything after `last`. Nothing after `last` is returned or used.
Market load_market(const fs::path& raw, const fs::path& history, Day last);

// Copy with every session after `last` removed, for the lookahead test.
Market truncate(const Market& market, Day last);

}  // namespace round2
