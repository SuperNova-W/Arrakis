#pragma once

#include <chrono>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace arrakis::news {

struct MarketWindow final {
    std::int64_t cutoff_unix_ms{};
    std::string trading_date;
    std::string cutoff_iso;
    bool session_closed{};
};
[[nodiscard]] inline std::int64_t eastern_midnight_unix_ms(std::string_view date_text);

// Fixed-window replay fixtures may supply an explicit lower bound. Live
// windows derive the bound from their own trading date so a service crossing
// midnight cannot keep filtering against its startup date.
[[nodiscard]] inline std::int64_t market_window_start_unix_ms(
    const MarketWindow& window, const std::int64_t configured_override = 0) {
    if (configured_override > 0) return configured_override;
    return eastern_midnight_unix_ms(window.trading_date);
}

[[nodiscard]] inline std::chrono::sys_days market_nth_sunday(
    const int year_value, const unsigned month_value, const unsigned occurrence) {
    using namespace std::chrono;
    const sys_days first{year{year_value} / month{month_value} / day{1}};
    const auto weekday_index = weekday{first}.c_encoding();
    const auto days_to_sunday = (7U - weekday_index) % 7U + 7U * (occurrence - 1U);
    return first + days{static_cast<days::rep>(days_to_sunday)};
}

[[nodiscard]] inline std::chrono::hours eastern_utc_offset(
    const std::chrono::sys_time<std::chrono::milliseconds> now) {
    using namespace std::chrono;
    const auto utc_date = year_month_day{floor<days>(now)};
    const auto year_value = static_cast<int>(utc_date.year());
    const auto daylight_start = time_point_cast<milliseconds>(market_nth_sunday(year_value, 3U, 2U) + hours{7});
    const auto daylight_end = time_point_cast<milliseconds>(market_nth_sunday(year_value, 11U, 1U) + hours{6});
    return now >= daylight_start && now < daylight_end ? hours{4} : hours{5};
}

[[nodiscard]] inline std::string market_date_string(const std::chrono::year_month_day date) {
    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << static_cast<int>(date.year()) << '-'
           << std::setw(2) << static_cast<unsigned>(date.month()) << '-'
           << std::setw(2) << static_cast<unsigned>(date.day());
    return output.str();
}

[[nodiscard]] inline std::int64_t eastern_midnight_unix_ms(const std::string_view date_text) {
    using namespace std::chrono;
    if (date_text.size() != 10U || date_text[4] != '-' || date_text[7] != '-') {
        throw std::invalid_argument("trading date must be YYYY-MM-DD");
    }
    const year_month_day date{
        year{std::stoi(std::string{date_text.substr(0, 4)})},
        month{static_cast<unsigned>(std::stoul(std::string{date_text.substr(5, 2)}))},
        day{static_cast<unsigned>(std::stoul(std::string{date_text.substr(8, 2)}))}};
    if (!date.ok()) throw std::invalid_argument("trading date is invalid");
    const sys_days local_midnight{date};
    const auto daylight_start = market_nth_sunday(static_cast<int>(date.year()), 3U, 2U);
    const auto daylight_end = market_nth_sunday(static_cast<int>(date.year()), 11U, 1U);
    const auto offset = local_midnight > daylight_start && local_midnight <= daylight_end
        ? hours{4} : hours{5};
    return duration_cast<milliseconds>((local_midnight + offset).time_since_epoch()).count();
}

[[nodiscard]] inline std::string utc_iso_from_unix_ms(const std::int64_t timestamp_ms) {
    const auto time = std::chrono::time_point_cast<std::chrono::seconds>(
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{timestamp_ms}});
    const std::time_t raw_time = std::chrono::system_clock::to_time_t(time);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &raw_time);
#else
    gmtime_r(&raw_time, &utc);
#endif
    std::ostringstream output;
    output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

[[nodiscard]] inline MarketWindow market_window_at(
    const std::chrono::sys_time<std::chrono::milliseconds> now) {
    using namespace std::chrono;
    auto trading_day = floor<days>(now - eastern_utc_offset(now));
    const auto weekday_index = weekday{trading_day}.c_encoding();
    const bool weekend = weekday_index == 0U || weekday_index == 6U;
    if (weekday_index == 0U) trading_day -= days{2};
    else if (weekday_index == 6U) trading_day -= days{1};
    const auto trading_date = year_month_day{trading_day};
    const auto date = market_date_string(trading_date);
    const auto close_ms = eastern_midnight_unix_ms(date) + duration_cast<milliseconds>(hours{16}).count();
    const auto now_ms = now.time_since_epoch().count();
    const bool session_closed = weekend || now_ms >= close_ms;
    const auto cutoff_ms = session_closed ? close_ms : now_ms;
    return {cutoff_ms, date, utc_iso_from_unix_ms(cutoff_ms), session_closed};
}

// Scheduled full-day NYSE holidays. Unscheduled closings are not known here.
[[nodiscard]] inline bool us_market_holiday(const std::chrono::sys_days date) {
    using namespace std::chrono;
    const auto year_value = year_month_day{date}.year();
    // A Saturday holiday moves to Friday and a Sunday one to Monday. New Year's Day on a
    // Saturday moves into the previous year, where the exchange stays open.
    const auto observed = [](const sys_days day_value) {
        const weekday name{day_value};
        return name == Saturday ? day_value - days{1} : name == Sunday ? day_value + days{1} : day_value;
    };
    const int y = static_cast<int>(year_value);
    const int a = y % 19, b = y / 100, c = y % 100;
    const int h = (19 * a + b - b / 4 - (b - (b + 8) / 25 + 1) / 3 + 15) % 30;
    const int l = (32 + 2 * (b % 4) + 2 * (c / 4) - h - c % 4) % 7;
    const int m = (a + 11 * h + 22 * l) / 451;
    const int easter_index = h + l - 7 * m + 114;
    const sys_days easter{year_value / month{static_cast<unsigned>(easter_index / 31)} /
                          day{static_cast<unsigned>(easter_index % 31 + 1)}};
    return date == observed(sys_days{year_value / January / 1}) ||
        date == sys_days{year_value / January / Monday[3]} ||
        date == sys_days{year_value / February / Monday[3]} ||
        date == easter - days{2} ||
        date == sys_days{year_value / May / Monday[last]} ||
        date == observed(sys_days{year_value / June / 19}) ||
        date == observed(sys_days{year_value / July / 4}) ||
        date == sys_days{year_value / September / Monday[1]} ||
        date == sys_days{year_value / November / Thursday[4]} ||
        date == observed(sys_days{year_value / December / 25});
}

// Scheduled 13:00 closes: before Independence Day, after Thanksgiving, and Christmas Eve.
[[nodiscard]] inline bool us_market_early_close(const std::chrono::sys_days date) {
    using namespace std::chrono;
    const year_month_day parts{date};
    const weekday name{date};
    return name != Saturday && name != Sunday && !us_market_holiday(date) &&
        ((parts.month() == July && parts.day() == day{3}) ||
         (parts.month() == December && parts.day() == day{24}) ||
         date == sys_days{parts.year() / November / Thursday[4]} + days{1});
}

// True during the regular New York session: from 09:30 to 16:00, or to 13:00 on early-close days.
[[nodiscard]] inline bool regular_session_open(const MarketWindow& window) {
    using namespace std::chrono;
    const auto midnight_ms = eastern_midnight_unix_ms(window.trading_date);
    const auto date = floor<days>(sys_time<milliseconds>{milliseconds{midnight_ms}});
    if (window.session_closed || us_market_holiday(date)) return false;
    const auto since_midnight = milliseconds{window.cutoff_unix_ms - midnight_ms};
    return since_midnight >= hours{9} + minutes{30} &&
        since_midnight < (us_market_early_close(date) ? hours{13} : hours{16});
}

}  // namespace arrakis::news
