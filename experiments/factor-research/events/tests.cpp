// Unit tests for the calendar, visibility, release and text functions the builder uses.
#include "event_index.hpp"
#include "fed_calendar.hpp"
#include "fed_html.hpp"
#include "market_calendar.hpp"
#include "panel.hpp"
#include "release_schedule.hpp"

#include <cmath>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>

namespace fe = factor_events;
using fe::make_day;
using fe::parse_iso;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << '\n';
    }
}

fe::Event observed(const std::string& type, const std::string& date, const std::string& known, bool actual = true) {
    return fe::Event{type, parse_iso(date), parse_iso(known), std::nullopt, actual, "14:00", "test"};
}

void test_holidays_and_expiry() {
    check(fe::easter(2019) == make_day(2019, 4, 21), "Easter 2019 is 21 April");
    check(fe::is_rule_holiday(make_day(2019, 4, 19)), "Good Friday 2019 is an NYSE holiday");
    // The third Friday of April 2019 is Good Friday, so the expiry moves to the Thursday.
    check(fe::monthly_expiry(2019, 4) == make_day(2019, 4, 18), "expiry on Good Friday moves to Thursday 18 April 2019");
    check(fe::is_early_close(make_day(2015, 11, 27)), "day after Thanksgiving 2015 is a half day");
    check(fe::is_early_close(make_day(2019, 7, 3)), "3 July 2019 is a half day");
    check(!fe::is_session(make_day(2020, 7, 3), make_day(2020, 7, 3)), "Independence Day observed Friday 3 July 2020 is closed");
    check(fe::is_rule_holiday(make_day(2022, 6, 20)), "Juneteenth 2022 (Sunday) is observed on Monday 20 June");
    check(!fe::is_rule_holiday(make_day(2021, 6, 18)), "Juneteenth is not an NYSE holiday before 2022");
    check(!fe::is_rule_holiday(make_day(2022, 1, 1)) && fe::is_rule_session(make_day(2021, 12, 31)),
          "New Year on Saturday 2022 is not observed on Friday 31 December 2021");
    check(fe::is_session(make_day(2018, 12, 5), make_day(2018, 11, 27)), "special closure not yet announced on 27 Nov 2018");
    check(!fe::is_session(make_day(2018, 12, 5), make_day(2018, 11, 30)), "special closure known by 30 Nov 2018");
    check(!fe::is_session(make_day(2025, 1, 9), make_day(2025, 1, 9)), "Carter day of mourning 9 Jan 2025 closed");
}

void test_march_2020_visibility() {
    // Scheduled 17-18 March meeting (cancelled), its replacement on Sunday 15 March (visible Monday 16 March),
    // and the unscheduled 3 March decision. The next regular meeting is 29 April.
    std::vector<fe::Event> decisions{
        fe::Event{"fomc_decision", make_day(2020, 3, 18), make_day(2020, 1, 1), make_day(2020, 3, 16), false, "14:00", "test"},
        fe::Event{"fomc_decision", make_day(2020, 3, 3), make_day(2020, 3, 3), std::nullopt, true, "10:30", "test"},
        fe::Event{"fomc_decision", make_day(2020, 3, 15), make_day(2020, 3, 16), std::nullopt, true, "17:00", "test"},
        fe::Event{"fomc_decision", make_day(2020, 4, 29), make_day(2020, 1, 1), std::nullopt, true, "14:00", "test"},
    };
    fe::sort_by_date(decisions);
    const auto from_feb28 = fe::until_value(decisions, make_day(2020, 2, 28));
    check(from_feb28 && *from_feb28 == fe::sessions_between(make_day(2020, 2, 28), make_day(2020, 3, 18), make_day(2020, 2, 28)),
          "28 Feb: the unscheduled 3 March decision is not visible, so the next decision is the scheduled 18 March");
    check(from_feb28 && *from_feb28 == 13, "28 Feb: 13 sessions to the scheduled 18 March");
    check(fe::until_value(decisions, make_day(2020, 3, 3)) && *fe::until_value(decisions, make_day(2020, 3, 3)) == fe::sessions_between(make_day(2020, 3, 3), make_day(2020, 3, 18), make_day(2020, 3, 3)),
          "3 March: next decision is the scheduled 18 March");
    check(fe::since_value(decisions, make_day(2020, 3, 3)) && *fe::since_value(decisions, make_day(2020, 3, 3)) == 0,
          "3 March: the unscheduled decision is the latest, 0 sessions since");
    check(fe::since_value(decisions, make_day(2020, 3, 16)) && *fe::since_value(decisions, make_day(2020, 3, 16)) == 0,
          "16 March: the Sunday 15 March decision is first visible on Monday, 0 sessions since");
    check(!fe::since_value(decisions, make_day(2020, 3, 13)) || *fe::since_value(decisions, make_day(2020, 3, 13)) > 0,
          "13 March: the 15 March decision is not visible yet");
    const auto from_mar16 = fe::until_value(decisions, make_day(2020, 3, 16));
    check(from_mar16 && *from_mar16 == fe::sessions_between(make_day(2020, 3, 16), make_day(2020, 4, 29), make_day(2020, 3, 16)),
          "16 March: the cancelled 18 March meeting is no longer a future decision");
}

void test_shutdown_delay() {
    // Retail sales for December 2018 was due about 14 January 2019 and came out 14 February 2019 (shutdown).
    const std::vector<fe::Day> actual{make_day(2018, 12, 14), make_day(2019, 2, 14)};
    auto events = fe::release_events("retail_sales", actual, 15, "08:30", "test");
    fe::sort_by_date(events);
    bool placeholder_seen = false, actual_before_switch = false;
    for (const auto& e : events) {
        if (!e.actual && e.date == make_day(2019, 1, 15)) placeholder_seen = true;
        if (e.actual && e.date == make_day(2019, 2, 14) && e.known_from <= make_day(2019, 2, 11)) actual_before_switch = true;
    }
    check(placeholder_seen, "shutdown: expected-date placeholder for 15 January 2019 (usual retail day)");
    check(!actual_before_switch, "shutdown: the delayed 14 February date is hidden until two sessions ahead");
    check(!fe::until_value(events, make_day(2019, 1, 15)), "15 Jan 2019: no future release is shown (placeholder passed, delayed date hidden)");
    check(!fe::until_value(events, make_day(2019, 2, 1)), "1 Feb 2019: delayed date still hidden");
    check(!fe::until_value(events, make_day(2019, 2, 8)), "8 Feb 2019: delayed date still hidden (placeholder passed)");
    const auto near = fe::until_value(events, make_day(2019, 2, 12));
    check(near && *near == fe::sessions_between(make_day(2019, 2, 12), make_day(2019, 2, 14), make_day(2019, 2, 12)),
          "12 Feb 2019: the delayed date is shown and counted in sessions");
}

void test_minutes_visibility() {
    std::vector<fe::Event> minutes{observed("fomc_minutes", "2016-02-17", "2016-02-17")};
    check(!fe::since_value(minutes, make_day(2016, 2, 16)), "minutes invisible on the day before release");
    const auto same_day = fe::since_value(minutes, make_day(2016, 2, 17));
    check(same_day && *same_day == 0, "minutes visible on the release day with 0 sessions since");
}

void test_time_conversion() {
    check(fe::ny_local_to_utc(make_day(2020, 7, 1), 17, 0) == fe::sys_seconds{make_day(2020, 7, 1)} + fe::hours{21}, "summer 17:00 NY is 21:00 UTC");
    check(fe::ny_local_to_utc(make_day(2020, 1, 15), 17, 0) == fe::sys_seconds{make_day(2020, 1, 15)} + fe::hours{22}, "winter 17:00 NY is 22:00 UTC");
    check(fe::ny_local_to_utc(make_day(2020, 3, 8), 17, 0) == fe::sys_seconds{make_day(2020, 3, 8)} + fe::hours{21}, "2020-03-08 is daylight time");
    check(fe::ny_local_to_utc(make_day(2020, 3, 7), 17, 0) == fe::sys_seconds{make_day(2020, 3, 7)} + fe::hours{22}, "2020-03-07 is standard time");
    check(fe::ny_local_to_utc(make_day(2020, 10, 31), 17, 0) == fe::sys_seconds{make_day(2020, 10, 31)} + fe::hours{21}, "2020-10-31 is daylight time");
    check(fe::ny_local_to_utc(make_day(2020, 11, 1), 17, 0) == fe::sys_seconds{make_day(2020, 11, 1)} + fe::hours{22}, "2020-11-01 is standard time");
}

void test_statement_change_share() {
    // Previous: the committee decided to raise the target range. Words: {the committee decided to raise target range} = 7.
    // Current: the committee decided to hold the target range steady. Words: {the committee decided to hold target range steady} = 8.
    // Union = 9 words; present in only one text: raise, hold, steady = 3. Share = 3/9.
    const double share = fe::changed_word_share("The committee decided to raise the target range.",
                                                "The committee decided to hold the target range steady.");
    check(std::fabs(share - 1.0 / 3.0) < 1e-12, "hand-checked statement change share is 3/9");
}

void test_payroll_shutdown() {
    // The September 2025 report was due 3 October 2025 (third Friday after the week containing 12 September) and came out 20 November.
    const std::vector<fe::Day> actual{make_day(2025, 9, 5), make_day(2025, 11, 20)};
    const auto events = fe::release_events("payrolls", actual, 0, "08:30", "test");
    bool expected_seen = false;
    for (const auto& e : events) {
        if (!e.actual && e.date == make_day(2025, 10, 3)) expected_seen = true;
    }
    check(expected_seen, "payrolls: shutdown-delayed report shows the 3 October 2025 expected date");
    check(!fe::until_value(events, make_day(2025, 11, 10)), "payrolls: 10 Nov 2025 shows no date for the delayed report");
    const auto ahead = fe::until_value(events, make_day(2025, 11, 19));
    check(ahead && *ahead == 1, "payrolls: the actual 20 November is visible two sessions ahead (19 Nov is one session before the 20th)");
}

void test_release_selection() {
    const std::vector<fe::Day> cpi_2015{make_day(2015, 2, 20), make_day(2015, 2, 26)};
    const auto picked = fe::monthly_releases(cpi_2015, 13, 2015, 2015);
    check(picked.size() == 1 && picked[0] == make_day(2015, 2, 20), "CPI February 2015 keeps 20 February, not the revision on 26 February");
    const std::vector<fe::Day> oct_2025{make_day(2025, 10, 24)};
    const auto gap = fe::monthly_releases(oct_2025, 13, 2025, 2025);
    check(gap.size() == 1 && gap[0] == make_day(2025, 10, 24), "a shutdown-delayed release is kept in the month it lands");
}

void test_calendar_parser() {
    const std::string historical =
        "<h5 class=\"panel-heading panel-heading--shaded\">January 26-27 Meeting - 2016</h5>\n"
        "<a href=\"/newsevents/pressreleases/monetary20160127a.htm\">Statement</a>\n"
        "<a href=\"/monetarypolicy/fomcpresconf20160127.htm\">Press</a>\n"
        "Minutes (Released February 17, 2016):<br>\n"
        "<a href=\"/monetarypolicy/fomcminutes20160127.htm\">HTML</a>\n";
    const auto parsed = fe::parse_calendar_page(historical, "test");
    check(parsed.size() == 1, "historical block parses one meeting");
    if (parsed.size() == 1) {
        check(parsed[0].date == make_day(2016, 1, 27), "meeting day from the minutes file name");
        check(parsed[0].minutes_release && *parsed[0].minutes_release == make_day(2016, 2, 17), "minutes release read beside the link");
        check(parsed[0].press_conference && *parsed[0].press_conference == make_day(2016, 1, 27), "press conference link read");
    }
    const std::string recent =
        "<h4><a id=\"42828\">2026 FOMC Meetings</a></h4>\n"
        "<div class=\"row fomc-meeting\" \">\n"
        "<div class=\"fomc-meeting__month col-xs-5\"><strong>December</strong></div>\n"
        "<div class=\"fomc-meeting__date col-xs-4\">8-9</div>\n"
        "</div>\n";
    const auto future = fe::parse_calendar_page(recent, "test");
    check(future.size() == 1 && future[0].date == make_day(2026, 12, 9), "a future meeting row takes its date from the calendar day range");
}

void test_text_helpers() {
    const auto body = fe::article_text("<div id=\"article\" class=\"x\"><p>The Committee&#39;s view &amp; outlook.</p></div>");
    check(body == "The Committee's view & outlook.", "article text decodes entities and drops tags");
    const auto views = fe::participants_views("Staff review. Participants' Views on Current Conditions. Most agreed. Committee Policy Actions. Votes.");
    check(views && views->find("Most agreed") != std::string::npos && views->find("Votes") == std::string::npos,
          "participants section ends before Committee Policy Actions");
    // Heading variants found in the saved minutes: singular "Action", singular "View" (2018-11-08) and the joint meeting
    // of 2026-10-28, which starts at its policymakers' heading and ignores the financial stability part before it.
    const auto singular = fe::participants_views("Staff. Participants' View on Current Conditions and the Economic Outlook. Most agreed. Committee Policy Action. Votes.");
    check(singular && singular->find("Most agreed") != std::string::npos && singular->find("Votes") == std::string::npos,
          "participants section with singular View and Action headings");
    const auto joint = fe::participants_views("Staff Review and Policymakers' Discussion of Financial Stability. Banks sound. Policymakers' Discussion of Current Conditions, the Economic Outlook, and Monetary Policy Considerations. Most agreed. Committee Policy Actions. Votes.");
    check(joint && joint->find("Most agreed") != std::string::npos && joint->find("Banks sound") == std::string::npos,
          "joint meeting: the section starts at the policymakers' current-conditions heading");
    check(!fe::participants_views("Staff review only. Committee Policy Actions."), "minutes without a participants heading have no section");
}

// Builds the store the way main.cpp does, from calendar meetings.
fe::EventStore store_from_calendar(const fe::FedCalendar& calendar) {
    fe::EventStore store;
    for (const auto& e : fe::fomc_events(calendar)) store.by_type[e.type].push_back(e);
    for (auto& entry : store.by_type) fe::sort_by_date(entry.second);
    return store;
}

std::optional<double> feature_on(fe::Day session, const fe::EventStore& store, const std::string& name) {
    const auto& specs = fe::feature_specs();
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (specs[i].name == name) return fe::feature_row(session, store, {}, {})[i];
    }
    throw std::runtime_error("unknown feature " + name);
}

void test_builder_fomc_march_2020() {
    fe::FedCalendar calendar;
    auto meeting = [](fe::Day d, fe::MeetingKind kind, std::optional<fe::Day> statement) {
        fe::FedMeeting m;
        m.date = d;
        m.kind = kind;
        m.statement = statement;
        return m;
    };
    calendar.meetings.push_back(meeting(make_day(2020, 1, 29), fe::MeetingKind::scheduled, make_day(2020, 1, 29)));
    calendar.meetings.push_back(meeting(make_day(2020, 3, 3), fe::MeetingKind::unscheduled, make_day(2020, 3, 3)));
    calendar.meetings.push_back(meeting(make_day(2020, 3, 15), fe::MeetingKind::unscheduled, make_day(2020, 3, 15)));
    calendar.meetings.push_back(meeting(make_day(2020, 3, 18), fe::MeetingKind::cancelled, std::nullopt));
    calendar.meetings.push_back(meeting(make_day(2020, 4, 29), fe::MeetingKind::scheduled, make_day(2020, 4, 29)));
    const auto store = store_from_calendar(calendar);

    // 28 Feb: the 3 March action is unknown, so the next decision is the scheduled 18 March: 13 sessions away.
    check(feature_on(make_day(2020, 2, 28), store, "sessions_until_fomc") == 13.0, "builder: 28 Feb has 13 sessions to 18 March");
    check(feature_on(make_day(2020, 2, 28), store, "fomc_next5") == 0.0, "builder: 28 Feb is not within five sessions");
    // 3 March: the action is visible on its own session (a Tuesday), so it is the latest decision.
    check(feature_on(make_day(2020, 3, 3), store, "sessions_since_fomc") == 0.0, "builder: 3 March decision visible that day");
    check(feature_on(make_day(2020, 3, 3), store, "sessions_until_fomc") == 11.0, "builder: 3 March has 11 sessions to 18 March");
    // 13 March: the Sunday 15 March action is not visible, so the next known meeting is 18 March, three sessions away.
    check(feature_on(make_day(2020, 3, 13), store, "sessions_until_fomc") == 3.0, "builder: 13 March next decision is 18 March");
    check(feature_on(make_day(2020, 2, 28), store, "sessions_until_fomc_press") == 13.0, "builder: 28 Feb expects the 18 March press conference");
    check(feature_on(make_day(2020, 3, 13), store, "sessions_until_fomc_press") == 3.0, "builder: 13 March expects the 18 March press conference");
    check(feature_on(make_day(2020, 3, 13), store, "fomc_next5") == 1.0, "builder: 13 March 18 March is within five sessions");
    check(feature_on(make_day(2020, 3, 13), store, "sessions_since_fomc") == 8.0, "builder: 13 March is 8 sessions after 3 March");
    // 16 March: the 15 March action first appears; the cancelled 18 March meeting is gone.
    check(feature_on(make_day(2020, 3, 16), store, "sessions_since_fomc") == 0.0, "builder: 15 March action first visible 16 March");
    check(feature_on(make_day(2020, 3, 16), store, "sessions_until_fomc") ==
              fe::sessions_between(make_day(2020, 3, 16), make_day(2020, 4, 29), make_day(2020, 3, 16)),
          "builder: 16 March next decision is 29 April");
}

void test_builder_minutes_and_half_day() {
    fe::FedCalendar calendar;
    fe::FedMeeting m;
    m.date = make_day(2016, 1, 27);
    m.statement = make_day(2016, 1, 27);
    m.minutes_meeting = make_day(2016, 1, 27);
    m.minutes_release = make_day(2016, 2, 17);
    calendar.meetings.push_back(m);
    const auto store = store_from_calendar(calendar);
    // Minutes are invisible before their release day and visible on it (both sessions).
    check(!feature_on(make_day(2016, 2, 16), store, "sessions_since_minutes"), "builder: minutes invisible on 16 Feb 2016");
    check(feature_on(make_day(2016, 2, 17), store, "sessions_since_minutes") == 0.0, "builder: minutes visible on 17 Feb 2016");
    // Half day: Thanksgiving 2019 was 28 November, so 29 November (13:00 close) is the next session after 27 November.
    // (Calendar-only features: the empty store avoids counting sessions across the 2016 decision.)
    check(feature_on(make_day(2019, 11, 27), fe::EventStore{}, "half_day_next") == 1.0, "builder: 27 Nov 2019 is followed by the 29 Nov half day");
    check(feature_on(make_day(2019, 11, 26), fe::EventStore{}, "half_day_next") == 0.0, "builder: 26 Nov 2019 is followed by a full session");
    check(feature_on(make_day(2019, 7, 2), fe::EventStore{}, "half_day_next") == 1.0, "builder: 2 July 2019 has a half-day 3 July next");
    // Good Friday 2019 is closed, so the session count skips it.
    check(!fe::is_session(make_day(2019, 4, 19), make_day(2019, 4, 19)), "builder: Good Friday 2019 is not a session");
    check(feature_on(make_day(2019, 4, 18), fe::EventStore{}, "half_day_next") == 0.0, "builder: 18 Apr 2019 is not followed by a half day");
}

}  // namespace

int main() {
    test_holidays_and_expiry();
    test_march_2020_visibility();
    test_builder_fomc_march_2020();
    test_builder_minutes_and_half_day();
    test_shutdown_delay();
    test_minutes_visibility();
    test_time_conversion();
    test_statement_change_share();
    test_release_selection();
    test_payroll_shutdown();
    test_calendar_parser();
    test_text_helpers();
    if (failures == 0) std::cout << "events factor tests passed\n";
    return failures == 0 ? 0 : 1;
}
