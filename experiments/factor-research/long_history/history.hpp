// Shared library for the long-history factor study. Pure functions: no file access here.
// Every series is aligned to one NYSE session calendar. A missing value is NaN and stays NaN.
#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace lh {

inline constexpr int kCutoff = 20221230;        // last session any row may use or label
inline constexpr int kSampleStart = 19630701;   // first session of the study sample
inline constexpr std::size_t kFeatureCount = 20;
inline constexpr std::size_t kIndustryCount = 49;
inline constexpr std::array<int, 3> kHorizons{1, 5, 20};

using Vec = std::vector<double>;                 // one value per calendar session; NaN = missing
using Features = std::array<double, kFeatureCount>;

// ---- parsing -------------------------------------------------------------------------------
// "19630701" or "1963-07-01" -> 19630701. Returns -1 when the text is not a valid date.
int parse_date(std::string_view text);
// Strict decimal number. Empty text, "." (FRED missing), or trailing junk gives false.
bool parse_number(std::string_view text, double& value);
// French percent return. The exact missing codes -99.99 and -999 give false, as does any value <= -100.
bool parse_french_percent(std::string_view text, double& percent);
// Splits a CSV line on commas and strips spaces and double quotes from each field.
std::vector<std::string> split_fields(std::string_view line);

// ---- windows -------------------------------------------------------------------------------
// Prefix sums with a missing-value count, so any window sum is O(1).
struct Prefix {
  std::vector<double> sum;     // sum[i] = sum of finite values before index i
  std::vector<int> missing;    // missing[i] = count of NaN values before index i
};
Prefix make_prefix(const Vec& values);
// Sum of values[end-length+1 .. end]. NaN when any value in the window is missing or the window is out of range.
double window_sum(const Prefix& p, long end, long length);

// ---- inputs and features -------------------------------------------------------------------
struct Inputs {
  std::vector<int> calendar;                 // NYSE sessions, sorted, all <= cutoff
  Vec market;                                // log return of the market (Mkt-RF + RF), total return
  Vec vix;                                   // VIXCLS level aligned to calendar
  Vec y10;                                   // DGS10 level (percent)
  Vec y3;                                    // DGS3MO level (percent)
  std::vector<std::string> industry_names;   // 49 names from the value-weighted section
  std::vector<Vec> industry;                 // 49 log returns (NaN for the -99.99 / -999 codes)
};

// One tradable or describable series. members lists the mapped industries; empty means unmapped.
struct Entity {
  std::string name;
  std::string group;                         // market, nasdaq, industries, sector, etf
  Vec ret;                                   // own log return per session, NaN = missing
  std::vector<std::size_t> members;
};

// Cross-industry quantities shared by all entities.
struct Derived {
  std::vector<Vec> industry_mom21;           // per industry, 21-session log return ending at t
  std::vector<Vec> industry_sum20;           // per industry, 20-session log return ending at t
  Vec dispersion;                            // population sd of the 49 same-session returns
  Vec breadth;                               // fraction of industries with a positive 20-session return
};

Derived derive(const Inputs& in);
// Predictors in the order of hypotheses.tsv, one row per calendar session. NaN where unavailable.
std::vector<Features> build_features(const Inputs& in, const Derived& d, const Entity& e);
// Index of the predictor that is a 0/1 flag (effect reported as on minus off).
bool is_flag(std::size_t predictor);

// Forward log return from close(k+delay) to close(k+delay+horizon), for every session k.
Vec forward_return(const Vec& ret, long horizon, long delay);
// Expanding standardisation: uses only values strictly before k. NaN before min_count prior values.
Vec trailing_standardize(const Vec& x, std::size_t min_count);

// ---- statistics ----------------------------------------------------------------------------
struct Fit {
  double slope{};
  double se{};
  double t{};
  double p{};
  std::size_t obs{};
  std::size_t dates{};
};
// Pooled OLS of y on x over the calendar range [lo, hi). Rows come from every series in x and y.
// Standard errors cluster by session and apply Newey-West (Bartlett) over sessions with the given lag.
Fit pooled_fit(const std::vector<const Vec*>& x, const std::vector<const Vec*>& y,
               std::size_t lo, std::size_t hi, long lag);
// Newey-West meat over a dense session sequence: sum s^2 + 2 * sum_l w_l sum s_k s_{k-l}, w_l = 1 - l/(lag+1).
double newey_west_meat(const std::vector<double>& scores, long lag);
// Benjamini-Hochberg q-values. NaN p-values stay NaN and do not count toward the family size.
std::vector<double> benjamini_hochberg(const std::vector<double>& p);
double two_sided_p(double t);

// A training row is dropped when its label window ends on or after the test start.
bool label_purged(int label_end_date, int test_start_date);

// ---- model input table (written by study) --------------------------------------------------
struct InputRow {
  std::string series;
  std::string group;                        // market, nasdaq, industries, sector, etf
  int date{};
  std::array<int, 3> end{};                 // label end session per horizon (0 when missing)
  std::array<double, 3> y{};                // forward log return per horizon (NaN when missing)
  Features x{};
};
// Reads a TSV written by study: a header line, then series, group, date, (end, y) x3, x0..x19.
std::vector<InputRow> read_input_table(const std::string& path);

}  // namespace lh
