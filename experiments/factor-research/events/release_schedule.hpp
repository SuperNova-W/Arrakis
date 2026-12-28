#pragma once

#include "event_index.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace factor_events {

// Every whole-line YYYY-MM-DD in an ALFRED release-date list. The list holds the dates on which any series of
// the release was revised, so it is only a candidate set.
std::vector<Day> read_alfred_dates(const std::filesystem::path& file);

// One candidate per calendar month: the one nearest the release's usual day of month. Revision-only dates
// are usually far from it. Months with no candidate are kept as gaps (shutdown cancellations).
std::vector<Day> monthly_releases(const std::vector<Day>& candidates, int nominal_day, int first_year, int last_year);

// Events for one monthly series. Each release is an observed event. Before it, the expected date comes from the
// previous release (the usual day of the next month; payrolls use the BLS week rule). The expected date is visible
// from the previous release, and the actual date replaces it two sessions before the release.
Day expected_release(Day previous_release, int nominal_day);

std::vector<Event> release_events(const std::string& type, const std::vector<Day>& actual_sorted, int nominal_day,
                                  const std::string& time_ny, const std::string& source);

}  // namespace factor_events
