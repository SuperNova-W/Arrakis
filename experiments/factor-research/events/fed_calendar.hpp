#pragma once

#include "event_index.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace factor_events {

enum class MeetingKind { scheduled, unscheduled, cancelled };

struct FedMeeting {
    Day date{};                          // day of the decision (last day of the meeting)
    MeetingKind kind = MeetingKind::scheduled;
    std::optional<Day> statement;        // statement release day (same day as the decision)
    std::optional<Day> press_conference;
    std::optional<Day> minutes_meeting;  // date in the minutes file name
    std::optional<Day> minutes_release;  // "(Released ...)" printed beside the minutes link
    std::string page;
};

struct FedCalendar {
    std::vector<FedMeeting> meetings;  // sorted by date, one per date and kind
};

// Parses one saved calendar page. Handles both layouts: the 2015-2020 panels and the 2021+ meeting rows.
std::vector<FedMeeting> parse_calendar_page(const std::string& html, const std::string& page_name);
// Loads every saved calendar page under raw/ and merges them. Fails when a date is absent or inconsistent.
FedCalendar load_fed_calendar(const std::filesystem::path& raw);
// The number of meetings a year (scheduled plus cancelled) must equal 8.
void check_calendar(const FedCalendar& calendar, int first_year, int last_year);
// Event rows built from the calendar: decisions, press conferences and minutes releases.
std::vector<Event> fomc_events(const FedCalendar& calendar);

}  // namespace factor_events
