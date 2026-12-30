#include "event_index.hpp"

#include "market_calendar.hpp"

#include <algorithm>

namespace factor_events {

bool visible(const Event& e, Day as_of) {
    if (e.known_from > as_of) return false;
    if (e.valid_until && as_of >= *e.valid_until) return false;
    return true;
}

void sort_by_date(std::vector<Event>& events) {
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.date < b.date; });
}

std::optional<int> until_value(const std::vector<Event>& sorted_by_date, Day as_of) {
    auto it = std::upper_bound(sorted_by_date.begin(), sorted_by_date.end(), as_of,
                               [](Day value, const Event& e) { return value < e.date; });
    for (; it != sorted_by_date.end(); ++it) {
        if (visible(*it, as_of)) return sessions_between(as_of, it->date, as_of);
    }
    return std::nullopt;
}

const Event* latest_observed(const std::vector<Event>& sorted_by_date, Day as_of) {
    auto it = std::upper_bound(sorted_by_date.begin(), sorted_by_date.end(), as_of,
                               [](Day value, const Event& e) { return value < e.date; });
    while (it != sorted_by_date.begin()) {
        --it;
        if (it->actual && visible(*it, as_of)) return &*it;
    }
    return nullptr;
}

std::optional<int> since_value(const std::vector<Event>& sorted_by_date, Day as_of) {
    const Event* e = latest_observed(sorted_by_date, as_of);
    if (e == nullptr) return std::nullopt;
    return sessions_between(e->date, as_of, as_of);
}

}  // namespace factor_events
