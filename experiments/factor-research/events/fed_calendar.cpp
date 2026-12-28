#include "fed_calendar.hpp"

#include "fed_html.hpp"
#include "market_calendar.hpp"

#include <algorithm>
#include <map>
#include <regex>
#include <stdexcept>
#include <tuple>

namespace factor_events {
namespace {

std::optional<unsigned> month_from_name(const std::string& name) {
    static const char* names[] = {"January", "February", "March", "April", "May", "June", "July",
                                  "August", "September", "October", "November", "December"};
    static const char* short_names[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    for (unsigned m = 0; m < 12; ++m) {
        if (name == names[m] || name == short_names[m]) return m + 1;
    }
    return std::nullopt;
}

std::optional<Day> first_match_day(const std::string& text, const std::regex& pattern) {
    std::smatch match;
    if (!std::regex_search(text, match, pattern)) return std::nullopt;
    return parse_iso(std::string(match[1].first, match[1].second).substr(0, 4) + "-" +
                     std::string(match[1].first, match[1].second).substr(4, 2) + "-" +
                     std::string(match[1].first, match[1].second).substr(6, 2));
}

}  // namespace

std::vector<FedMeeting> parse_calendar_page(const std::string& html, const std::string& page_name) {
    // Block starts: a year heading (2021+ layout), a meeting row (2021+) or a panel heading (2015-2020).
    const std::regex marker{
        R"(<h4><a id="[0-9]+">([0-9]{4}) FOMC Meetings|class="(?:fomc-meeting--shaded )?row fomc-meeting"|<h5 class="panel-heading[^"]*">([^<]*)</h5>)"};
    struct Start { std::size_t pos; std::size_t len; std::string year; std::string heading; bool is_year; };
    std::vector<Start> starts;
    for (std::sregex_iterator it(html.begin(), html.end(), marker), end; it != end; ++it) {
        const auto& m = *it;
        Start s{static_cast<std::size_t>(m.position()), static_cast<std::size_t>(m.length()), "", "", false};
        if (m[1].matched) {
            s.is_year = true;
            s.year = m[1].str();
        } else if (m[2].matched) {
            s.heading = m[2].str();
        }
        starts.push_back(s);
    }
    std::vector<FedMeeting> out;
    std::string current_year;
    const std::regex statement_link{R"(pressreleases/monetary([0-9]{8})a\.htm")"};
    const std::regex press_link{R"(fomcpresconf([0-9]{8})\.htm")"};
    const std::regex minutes_link{R"(fomcminutes([0-9]{8})\.htm")"};
    const std::regex released{R"(Released ([A-Za-z]+ [0-9]{1,2}, [0-9]{4}))"};
    const std::regex panel_days{R"(^([A-Za-z]+) ([0-9]{1,2})(?:-([A-Za-z]+ )?([0-9]{1,2}))?.*Meeting - ([0-9]{4}))"};
    const std::regex row_month{R"(fomc-meeting__month[^>]*><strong>([A-Za-z]+)</strong>)"};
    const std::regex row_days{R"(fomc-meeting__date[^>]*>\s*([0-9]{1,2})(?:-([0-9]{1,2}))?\s*<)"};
    for (std::size_t i = 0; i < starts.size(); ++i) {
        if (starts[i].is_year) {
            current_year = starts[i].year;
            continue;
        }
        const std::size_t begin = starts[i].pos;
        const std::size_t finish = i + 1 < starts.size() ? starts[i + 1].pos : html.size();
        const std::string block = html.substr(begin, finish - begin);
        // Notation votes (for example "March 23 (notation vote)") are not meetings; their statements are not scored.
        if (block.find("notation vote") != std::string::npos) continue;
        FedMeeting meeting;
        meeting.page = page_name;
        std::optional<Day> hint;
        std::string heading = starts[i].heading;
        if (!heading.empty()) {
            std::smatch m;
            if (std::regex_search(heading, m, panel_days)) {
                const auto month_value = month_from_name(m[1].str());
                const std::string end_month_name = m[3].matched ? m[3].str() : std::string{};
                std::string end_day = m[4].matched ? m[4].str() : m[2].str();
                unsigned end_month = month_value.value_or(0);
                if (!end_month_name.empty()) end_month = month_from_name(end_month_name.substr(0, end_month_name.size() - 1)).value_or(end_month);
                if (month_value && end_month) hint = make_day(std::stoi(m[5].str()), end_month, unsigned(std::stoul(end_day)));
            }
            if (heading.find("(unscheduled)") != std::string::npos) meeting.kind = MeetingKind::unscheduled;
            else if (heading.find("(cancelled)") != std::string::npos) meeting.kind = MeetingKind::cancelled;
        } else {
            std::smatch month_match, day_match;
            if (std::regex_search(block, month_match, row_month) && std::regex_search(block, day_match, row_days) &&
                !current_year.empty()) {
                const auto month_value = month_from_name(month_match[1].str());
                const std::string last_day = day_match[2].matched ? day_match[2].str() : day_match[1].str();
                if (month_value) hint = make_day(std::stoi(current_year), *month_value, unsigned(std::stoul(last_day)));
            }
        }
        meeting.statement = first_match_day(block, statement_link);
        meeting.press_conference = first_match_day(block, press_link);
        meeting.minutes_meeting = first_match_day(block, minutes_link);
        std::smatch released_match;
        if (std::regex_search(block, released_match, released)) meeting.minutes_release = parse_english_date(released_match[1].str());
        if (meeting.minutes_meeting && !meeting.minutes_release) {
            throw std::runtime_error("minutes link without a release date on " + page_name + " " + iso(*meeting.minutes_meeting));
        }
        if (meeting.kind == MeetingKind::unscheduled) {
            if (!meeting.statement) throw std::runtime_error("unscheduled meeting without a statement on " + page_name);
            meeting.date = *meeting.statement;
        } else if (meeting.kind == MeetingKind::cancelled) {
            if (!hint) throw std::runtime_error("cancelled meeting without a date on " + page_name);
            meeting.date = *hint;
        } else {
            if (meeting.minutes_meeting) meeting.date = *meeting.minutes_meeting;
            else if (meeting.statement) meeting.date = *meeting.statement;
            else if (hint) meeting.date = *hint;
            else continue;  // a block with no date at all (blank template)
            if (meeting.statement && meeting.minutes_meeting && *meeting.statement != *meeting.minutes_meeting) {
                throw std::runtime_error("statement and minutes dates differ on " + page_name);
            }
        }
        out.push_back(meeting);
    }
    return out;
}

FedCalendar load_fed_calendar(const std::filesystem::path& raw) {
    std::vector<std::filesystem::path> pages;
    for (const auto& entry : std::filesystem::directory_iterator(raw)) {
        const auto name = entry.path().filename().string();
        if (name == "fomccalendars.htm" || (name.rfind("fomchistorical", 0) == 0 && name.ends_with(".htm"))) pages.push_back(entry.path());
    }
    std::sort(pages.begin(), pages.end());
    if (pages.empty()) throw std::runtime_error("no saved Fed calendar pages in " + raw.string());
    std::map<std::pair<Day, MeetingKind>, FedMeeting> merged;
    for (const auto& page : pages) {
        for (const auto& meeting : parse_calendar_page(read_file(page), page.filename().string())) {
            const auto key = std::make_pair(meeting.date, meeting.kind);
            const auto found = merged.find(key);
            if (found == merged.end()) {
                merged.emplace(key, meeting);
                continue;
            }
            FedMeeting& target = found->second;
            auto merge = [&](auto& dst, const auto& src, const char* field) {
                if (src && dst && *dst != *src) throw std::runtime_error(std::string("conflicting ") + field + " on " + iso(meeting.date));
                if (src && !dst) dst = src;
            };
            merge(target.statement, meeting.statement, "statement");
            merge(target.press_conference, meeting.press_conference, "press conference");
            merge(target.minutes_meeting, meeting.minutes_meeting, "minutes meeting");
            merge(target.minutes_release, meeting.minutes_release, "minutes release");
        }
    }
    FedCalendar calendar;
    for (auto& entry : merged) calendar.meetings.push_back(entry.second);
    std::sort(calendar.meetings.begin(), calendar.meetings.end(), [](const FedMeeting& a, const FedMeeting& b) {
        return std::tie(a.date, a.kind) < std::tie(b.date, b.kind);
    });
    for (const auto& meeting : calendar.meetings) {
        if (meeting.minutes_release && (*meeting.minutes_release < meeting.date || *meeting.minutes_release > meeting.date + days{60})) {
            throw std::runtime_error("minutes release outside 60 days of the meeting: " + iso(meeting.date));
        }
        if (meeting.minutes_meeting && meeting.kind == MeetingKind::scheduled && !meeting.statement) {
            throw std::runtime_error("minutes without a statement: " + iso(meeting.date));
        }
    }
    return calendar;
}

void check_calendar(const FedCalendar& calendar, int first_year, int last_year) {
    for (int y = first_year; y <= last_year; ++y) {
        int count = 0;
        for (const auto& meeting : calendar.meetings) {
            if (int(year_month_day{meeting.date}.year()) == y && meeting.kind != MeetingKind::unscheduled) ++count;
        }
        if (count != 8) throw std::runtime_error("calendar has " + std::to_string(count) + " scheduled meetings in " + std::to_string(y));
    }
}

std::vector<Event> fomc_events(const FedCalendar& calendar) {
    std::vector<Event> out;
    const std::string calendar_url = "https://www.federalreserve.gov/monetarypolicy/fomccalendars.htm";
    for (const auto& meeting : calendar.meetings) {
        const int y = int(year_month_day{meeting.date}.year());
        const Day scheduled_known = make_day(y, 1, 1);  // yearly calendars are known from 1 January at the latest
        if (meeting.kind == MeetingKind::unscheduled) {
            out.push_back(Event{"fomc_decision", meeting.date, next_session(meeting.date, meeting.date), std::nullopt, true,
                                "14:00", calendar_url});
        } else if (meeting.kind == MeetingKind::cancelled) {
            // Known in advance, then replaced: the replacement is the unscheduled decision that was first visible
            // on or after the day it was announced (within a week before the cancelled date).
            Day replaced_from = Day{};
            bool replaced = false;
            for (const auto& other : calendar.meetings) {
                if (other.kind == MeetingKind::unscheduled && other.date <= meeting.date && other.date + days{7} >= meeting.date) {
                    replaced_from = next_session(other.date, other.date);
                    replaced = true;
                }
            }
            if (!replaced) throw std::runtime_error("cancelled meeting has no replacement: " + iso(meeting.date));
            out.push_back(Event{"fomc_decision", meeting.date, scheduled_known, replaced_from, false, "14:00",
                                calendar_url + " (cancelled " + iso(meeting.date) + ")"});
            // From 2019 every scheduled meeting had a press conference, so that one was expected as well.
            if (y >= 2019) {
                out.push_back(Event{"fomc_press", meeting.date, scheduled_known, replaced_from, false, "14:30",
                                    calendar_url + " (cancelled " + iso(meeting.date) + ")"});
            }
        } else {
            out.push_back(Event{"fomc_decision", meeting.date, scheduled_known, std::nullopt, true, "14:00", calendar_url});
        }
        if (meeting.kind != MeetingKind::cancelled && meeting.press_conference) {
            const Day known = meeting.kind == MeetingKind::unscheduled ? next_session(meeting.date, meeting.date) : scheduled_known;
            out.push_back(Event{"fomc_press", *meeting.press_conference, known, std::nullopt, true, "14:30", calendar_url});
        }
        if (meeting.minutes_release) {
            out.push_back(Event{"fomc_minutes", *meeting.minutes_release, next_session(*meeting.minutes_release, *meeting.minutes_release),
                                std::nullopt, true, "14:00", calendar_url});
        }
    }
    return out;
}

}  // namespace factor_events
