#include "release_schedule.hpp"

#include "market_calendar.hpp"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <fstream>
#include <map>
#include <regex>

namespace factor_events {

std::vector<Day> read_alfred_dates(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) throw std::runtime_error("cannot read " + file.string());
    std::vector<Day> out;
    const std::regex whole_date{R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}$)"};
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (std::regex_match(line, whole_date)) out.push_back(parse_iso(line));
    }
    if (out.empty()) throw std::runtime_error("no release dates in " + file.string());
    return out;
}

std::vector<Day> monthly_releases(const std::vector<Day>& candidates, int nominal_day, int first_year, int last_year) {
    std::map<int, Day> chosen;  // key: year * 12 + month - 1
    std::map<int, int> distance;
    for (const Day d : candidates) {
        const year_month_day ymd{d};
        const int y = int(ymd.year());
        if (y < first_year || y > last_year) continue;
        // Plausible day of month for a monthly release: the 1st to the 28th. Later dates in the lists are revisions.
        if (unsigned(ymd.day()) > 28) continue;
        const int key = y * 12 + int(unsigned(ymd.month())) - 1;
        const int dist = std::abs(int(unsigned(ymd.day())) - nominal_day);
        const auto found = distance.find(key);
        if (found == distance.end() || dist < found->second || (dist == found->second && d < chosen[key])) {
            distance[key] = dist;
            chosen[key] = d;
        }
    }
    std::vector<Day> out;
    for (const auto& entry : chosen) out.push_back(entry.second);
    std::sort(out.begin(), out.end());
    return out;
}

Day expected_release(Day previous_release, int nominal_day) {
    if (nominal_day > 28) throw std::runtime_error("nominal day must be 0 (first Friday) or at most 28");
    const year_month_day previous{previous_release};
    const year_month next_month = previous.year() / previous.month() + months{1};
    Day d;
    if (nominal_day == 0) {
        // Employment Situation rule: the third Friday after the Saturday that ends the week containing the 12th of
        // the reference month (the month before the release month).
        const year_month reference = next_month - months{1};
        const Day twelfth = make_day(int(reference.year()), unsigned(reference.month()), 12);
        const long long to_saturday = 6 - static_cast<long long>(weekday{twelfth}.c_encoding());
        d = twelfth + days{to_saturday + 20};
    } else {
        d = make_day(int(next_month.year()), unsigned(next_month.month()), unsigned(nominal_day));
    }
    while (!is_rule_session(d)) d += days{1};
    return d;
}

std::vector<Event> release_events(const std::string& type, const std::vector<Day>& actual_sorted, int nominal_day,
                                  const std::string& time_ny, const std::string& source) {
    std::vector<Event> out;
    std::optional<Day> previous;
    for (const Day actual : actual_sorted) {
        // Two sessions before the release the actual date replaces the placeholder (a documented lag).
        const Day switch_day = previous_session(actual, 2);
        if (previous) {
            const Day expected = expected_release(*previous, nominal_day);
            // Visible from the previous release, which is when the rule's inputs become known.
            if (*previous < switch_day) {
                out.push_back(Event{type, expected, *previous, switch_day, false, time_ny,
                                    source + "; expected date from the previous release (nominal day of the next month)"});
            }
        }
        out.push_back(Event{type, actual, switch_day, std::nullopt, true, time_ny, source});
        previous = actual;
    }
    return out;
}

}  // namespace factor_events
