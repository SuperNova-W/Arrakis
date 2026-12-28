#include "market_calendar.hpp"

#include <algorithm>

namespace factor_events {

const std::vector<SpecialClosure>& special_closures() {
    // Funeral closures. The NYSE announced each only days before it happened, so they are treated as
    // known seven calendar days before the closure (a documented conservative lag).
    static const std::vector<SpecialClosure> closures{
        {make_day(2018, 12, 5), make_day(2018, 11, 28), "https://www.nyse.com/markets/hours-calendars"},
        {make_day(2025, 1, 9), make_day(2025, 1, 2), "https://www.nyse.com/markets/hours-calendars"},
    };
    return closures;
}

Day easter(int year_value) {
    const int a = year_value % 19, b = year_value / 100, c = year_value % 100;
    const int d = b / 4, e = b % 4, f = (b + 8) / 25, g = (b - f + 1) / 3;
    const int h = (19 * a + b - d - g + 15) % 30, i = c / 4, k = c % 4;
    const int l = (32 + 2 * e + 2 * i - h - k) % 7, m = (a + 11 * h + 22 * l) / 451;
    const int month_value = (h + l - 7 * m + 114) / 31, day_value = (h + l - 7 * m + 114) % 31 + 1;
    return make_day(year_value, unsigned(month_value), unsigned(day_value));
}

Day nth_weekday(int year_value, unsigned month_value, weekday wd, int n) {
    const Day first = make_day(year_value, month_value, 1);
    const long long offset = (wd - weekday{first}).count();
    return first + days{offset + 7LL * (n - 1)};
}

Day last_weekday(int year_value, unsigned month_value, weekday wd) {
    const Day month_end = Day{year_month_day{year{year_value} / month{month_value} / last}};
    const long long back = (weekday{month_end} - wd).count();
    return month_end - days{back};
}

namespace {
// Holidays on a fixed date move to the Friday before when they fall on Saturday and the Monday after on Sunday.
std::optional<Day> observed(int year_value, unsigned month_value, unsigned day_value) {
    const Day d = make_day(year_value, month_value, day_value);
    switch (weekday{d}.c_encoding()) {
        case 6: return d - days{1};  // Saturday
        case 0: return d + days{1};  // Sunday
        default: return d;
    }
}
}  // namespace

std::vector<Day> rule_holidays(int year_value) {
    std::vector<Day> out;
    // New Year's Day is not moved to the Friday before (NYSE stays open on 31 December).
    const Day new_year = make_day(year_value, 1, 1);
    if (weekday{new_year} == Sunday) out.push_back(make_day(year_value, 1, 2));
    else if (weekday{new_year} != Saturday) out.push_back(new_year);
    out.push_back(nth_weekday(year_value, 1, Monday, 3));                 // Martin Luther King Jr. Day
    out.push_back(nth_weekday(year_value, 2, Monday, 3));                 // Washington's Birthday
    out.push_back(easter(year_value) - days{2});                          // Good Friday
    out.push_back(last_weekday(year_value, 5, Monday));                   // Memorial Day
    if (year_value >= 2022) out.push_back(*observed(year_value, 6, 19));  // Juneteenth
    out.push_back(*observed(year_value, 7, 4));                           // Independence Day
    out.push_back(nth_weekday(year_value, 9, Monday, 1));                 // Labor Day
    out.push_back(nth_weekday(year_value, 11, Thursday, 4));              // Thanksgiving
    out.push_back(*observed(year_value, 12, 25));                         // Christmas
    return out;
}

bool is_rule_holiday(Day d) {
    const int y = int(year_month_day{d}.year());
    const auto holidays = rule_holidays(y);
    return std::find(holidays.begin(), holidays.end(), d) != holidays.end();
}

bool is_rule_session(Day d) { return !is_weekend(d) && !is_rule_holiday(d); }

bool is_session(Day d, Day as_of) {
    if (!is_rule_session(d)) return false;
    for (const auto& closure : special_closures()) {
        if (closure.date == d && closure.known_from <= as_of) return false;
    }
    return true;
}

bool is_early_close(Day d) {
    if (!is_rule_session(d)) return false;
    const year_month_day ymd{d};
    const int y = int(ymd.year());
    if (d == nth_weekday(y, 11, Thursday, 4) + days{1}) return true;
    if (ymd.month() == December && ymd.day() == day{24}) return true;
    if (ymd.month() == July && ymd.day() == day{3}) return true;
    return false;
}

Day next_session(Day d, Day as_of) {
    while (!is_session(d, as_of)) d += days{1};
    return d;
}

Day previous_session(Day d, int count) {
    int found = 0;
    Day cursor = d;
    while (found < count) {
        cursor -= days{1};
        if (is_rule_session(cursor)) ++found;
    }
    return cursor;
}

int sessions_between(Day from, Day to, Day as_of) {
    if (to <= from) return 0;
    if ((to - from).count() > 800) throw std::runtime_error("session count over an unexpectedly long span");
    int count = 0;
    for (Day d = from; d < to; d += days{1}) {
        if (is_session(d, as_of)) ++count;
    }
    return count;
}

Day monthly_expiry(int year_value, unsigned month_value) {
    Day friday = nth_weekday(year_value, month_value, Friday, 3);
    if (is_rule_holiday(friday)) friday -= days{1};
    return friday;
}

Day vix_expiry(int year_value, unsigned month_value) {
    const unsigned next_month = month_value == 12 ? 1U : month_value + 1U;
    const int next_year = month_value == 12 ? year_value + 1 : year_value;
    const Day target = nth_weekday(next_year, next_month, Friday, 3) - days{30};
    Day d = target;
    while (!is_rule_session(d)) d -= days{1};
    return d;
}

Day tax_deadline(int year_value) {
    Day d = make_day(year_value, 4, 15);
    while (is_weekend(d)) d += days{1};
    return d;
}

int ny_utc_offset_hours(Day d) {
    const int y = int(year_month_day{d}.year());
    const Day daylight_start = nth_weekday(y, 3, Sunday, 2);
    const Day standard_start = nth_weekday(y, 11, Sunday, 1);
    return (d >= daylight_start && d < standard_start) ? -4 : -5;
}

sys_seconds ny_local_to_utc(Day d, int hour, int minute) {
    const int offset = ny_utc_offset_hours(d);
    return sys_seconds{d} + hours{hour - offset} + minutes{minute};
}

}  // namespace factor_events
