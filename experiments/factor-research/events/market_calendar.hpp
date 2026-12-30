#pragma once

#include "common.hpp"

#include <vector>

namespace factor_events {

// A one-off NYSE closure. It is known to the market only from known_from, shortly before the day.
struct SpecialClosure {
    Day date;
    Day known_from;
    const char* source;
};

const std::vector<SpecialClosure>& special_closures();

Day easter(int year_value);
Day nth_weekday(int year_value, unsigned month_value, weekday wd, int n);
Day last_weekday(int year_value, unsigned month_value, weekday wd);

// Regular NYSE holidays from the published rules (weekend observance as NYSE applies it).
std::vector<Day> rule_holidays(int year_value);
bool is_rule_holiday(Day d);
bool is_rule_session(Day d);
// Session as known on as_of: rule sessions minus special closures already announced by as_of.
bool is_session(Day d, Day as_of);
// 13:00 close: the Friday after Thanksgiving, 24 December and 3 July when they are sessions.
bool is_early_close(Day d);
Day next_session(Day d, Day as_of);
// The count-th rule session before d (count = 1 is the previous session).
Day previous_session(Day d, int count);
// Number of sessions s with from <= s < to, as known on as_of.
int sessions_between(Day from, Day to, Day as_of);

// Third Friday of the month; the Thursday before when that Friday is an NYSE holiday.
Day monthly_expiry(int year_value, unsigned month_value);
// VIX expiry for the SPX expiry in month_value: 30 days before the next month's third Friday, moved back to a session.
Day vix_expiry(int year_value, unsigned month_value);
// US individual income tax deadline: April 15, or the next weekday when it falls on a weekend.
Day tax_deadline(int year_value);

// New York UTC offset in hours on the given calendar day (-4 during daylight time, -5 otherwise).
int ny_utc_offset_hours(Day d);
// UTC instant of a local New York wall-clock time on day d.
sys_seconds ny_local_to_utc(Day d, int hour, int minute);

}  // namespace factor_events
