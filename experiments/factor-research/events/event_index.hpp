#pragma once

#include "common.hpp"

#include <optional>
#include <string>
#include <vector>

namespace factor_events {

// One scheduled or observed event. It is visible on as_of when known_from <= as_of and, if valid_until is
// set, as_of < valid_until. A placeholder (actual = false) is a forecast of a date, never an observation.
struct Event {
    std::string type;
    Day date;
    Day known_from;
    std::optional<Day> valid_until;
    bool actual = true;
    std::string time_ny;
    std::string source;
};

bool visible(const Event& e, Day as_of);

// Events sorted by date. Returns the sessions from as_of up to the nearest visible event dated after as_of.
std::optional<int> until_value(const std::vector<Event>& sorted_by_date, Day as_of);
// Returns the sessions from the latest observed event dated on or before as_of.
std::optional<int> since_value(const std::vector<Event>& sorted_by_date, Day as_of);
// Returns the most recent visible observed event dated on or before as_of.
const Event* latest_observed(const std::vector<Event>& sorted_by_date, Day as_of);

void sort_by_date(std::vector<Event>& events);

}  // namespace factor_events
