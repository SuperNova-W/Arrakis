#pragma once

#include <chrono>
#include <cstdio>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

namespace factor_events {

using namespace std::chrono;
using Day = sys_days;

inline Day make_day(int year_value, unsigned month_value, unsigned day_value) {
    const year_month_day ymd{year{year_value}, month{month_value}, day{day_value}};
    if (!ymd.ok()) throw std::runtime_error("invalid calendar date");
    return Day{ymd};
}

inline bool is_weekend(Day d) {
    const auto w = weekday{d};
    return w == Saturday || w == Sunday;
}

inline std::string iso(Day d) {
    const year_month_day ymd{d};
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%04d-%02u-%02u", int(ymd.year()), unsigned(ymd.month()), unsigned(ymd.day()));
    return buffer;
}

inline Day parse_iso(const std::string& text) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') throw std::runtime_error("bad ISO date: " + text);
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (text[i] < '0' || text[i] > '9') throw std::runtime_error("bad ISO date: " + text);
    }
    return make_day(std::stoi(text.substr(0, 4)), unsigned(std::stoul(text.substr(5, 2))), unsigned(std::stoul(text.substr(8, 2))));
}

// Adds whole months and keeps the day of month, clamped to the end of the target month.
inline Day add_months(Day d, int count) {
    const year_month_day ymd{d};
    const year_month target = ymd.year() / ymd.month() + months{count};
    const year_month_day exact = target / ymd.day();
    if (exact.ok()) return Day{exact};
    return Day{target / last};
}

// Parses "February 17, 2016" as printed on the Federal Reserve calendar pages.
inline Day parse_english_date(const std::string& text) {
    static const char* names[] = {"January", "February", "March", "April", "May", "June", "July",
                                  "August", "September", "October", "November", "December"};
    std::istringstream input{text};
    std::string month_name;
    unsigned day_number = 0;
    std::string comma;
    int year_number = 0;
    input >> month_name >> day_number >> comma >> year_number;
    if (comma != "," || !input) throw std::runtime_error("bad date text: " + text);
    for (unsigned m = 0; m < 12; ++m) {
        if (month_name == names[m]) return make_day(year_number, m + 1, day_number);
    }
    throw std::runtime_error("bad month in date text: " + text);
}

}  // namespace factor_events
