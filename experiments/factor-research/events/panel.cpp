#include "panel.hpp"

#include "market_calendar.hpp"

#include <algorithm>
#include <stdexcept>

namespace factor_events {

const std::vector<Event>& EventStore::of(const std::string& type) const {
    static const std::vector<Event> empty;
    const auto found = by_type.find(type);
    return found == by_type.end() ? empty : found->second;
}

namespace {
const std::string kFed = "https://www.federalreserve.gov/monetarypolicy/fomccalendars.htm";
const std::string kAlfred = "https://alfred.stlouisfed.org/release/downloaddates";
const std::string kAlfredCpi = kAlfred + "?rid=10&ff=txt";
const std::string kAlfredPayrolls = kAlfred + "?rid=50&ff=txt";
const std::string kAlfredRetail = kAlfred + "?rid=9&ff=txt";
const std::string kAlfredIp = kAlfred + "?rid=13&ff=txt";
const std::string kAlfredPpi = kAlfred + "?rid=46&ff=txt";
const std::string kCboe = "https://www.cboe.com/tradable_products/equity_indices/weekly_options/specifications/";
const std::string kNyse = "https://www.nyse.com/markets/hours-calendars";
}  // namespace

const std::vector<FeatureSpec>& feature_specs() {
    static const std::vector<FeatureSpec> specs{
        {"sessions_until_fomc", "NYSE sessions until the next FOMC decision that is visible on the row date (scheduled, or unscheduled once announced)", kFed,
         "Scheduled decisions visible from 1 January of their year; cancelled decisions removed when the replacement is visible; unscheduled decisions visible from their session", "fomc"},
        {"sessions_since_fomc", "NYSE sessions since the latest FOMC decision (0 on the decision day)", kFed,
         "Observed decision; the decision is public by the row date", "fomc"},
        {"fomc_next1", "1 when the next FOMC decision is the next session", kFed, "As sessions_until_fomc", "fomc"},
        {"fomc_next5", "1 when the next FOMC decision is within five sessions", kFed, "As sessions_until_fomc", "fomc"},
        {"sessions_until_fomc_press", "NYSE sessions until the next FOMC press conference that is visible", kFed,
         "Press conferences only at meetings the saved calendar marks (before 2019) and at every meeting from 2019", "fomc"},
        {"sessions_since_fomc_press", "NYSE sessions since the latest FOMC press conference", kFed,
         "Counted from the press conference day (14:30 New York, before the 17:00 decision time)", "fomc"},
        {"sessions_since_minutes", "NYSE sessions since the latest FOMC minutes release", kFed,
         "Minutes invisible until their release date printed on the calendar", "fomc"},
        {"fed_statement_tone", "FinBERT positive minus negative mean over the latest FOMC statement", kFed,
         "Visible from the statement release date", "text"},
        {"fed_statement_tone_change", "Change in statement tone from the previous FOMC statement", kFed,
         "Visible from the statement release date", "text"},
        {"fed_statement_tone_minus_trailing8", "Latest statement tone minus the mean of the latest eight statements including itself", kFed,
         "Visible from the statement release date", "text"},
        {"fed_statement_changed_word_share", "Share of the combined statement vocabulary present in only one of the two latest statements", kFed,
         "Visible from the statement release date", "text"},
        {"fed_minutes_tone", "FinBERT positive minus negative mean over the Participants' Views of the latest minutes", kFed,
         "Visible from the minutes release date", "text"},
        {"sessions_until_cpi", "NYSE sessions until the next CPI release visible on the row date", kAlfredCpi,
         "Placeholder from the previous release plus one month, replaced five sessions before the actual release", "release"},
        {"sessions_since_cpi", "NYSE sessions since the latest CPI release", kAlfredCpi, "Observed release date on or before the row date", "release"},
        {"cpi_next1", "1 when CPI is the next session", kAlfredCpi, "As sessions_until_cpi", "release"},
        {"sessions_until_payrolls", "NYSE sessions until the next Employment Situation release", kAlfredPayrolls,
         "As sessions_until_cpi", "release"},
        {"sessions_since_payrolls", "NYSE sessions since the latest Employment Situation release", kAlfredPayrolls,
         "Observed release date on or before the row date", "release"},
        {"payrolls_next1", "1 when the Employment Situation is the next session", kAlfredPayrolls, "As sessions_until_payrolls", "release"},
        {"sessions_until_retail_sales", "NYSE sessions until the next retail sales release", kAlfredRetail, "As sessions_until_cpi", "release"},
        {"retail_sales_next1", "1 when retail sales is the next session", kAlfredRetail, "As sessions_until_retail_sales", "release"},
        {"sessions_since_retail_sales", "NYSE sessions since the latest retail sales release", kAlfredRetail,
         "Observed release date on or before the row date", "release"},
        {"sessions_until_industrial_production", "NYSE sessions until the next G.17 industrial production release", kAlfredIp,
         "As sessions_until_cpi", "release"},
        {"industrial_production_next1", "1 when industrial production is the next session", kAlfredIp,
         "As sessions_until_industrial_production", "release"},
        {"sessions_since_industrial_production", "NYSE sessions since the latest G.17 industrial production release", kAlfredIp,
         "Observed release date on or before the row date", "release"},
        {"sessions_until_ppi", "NYSE sessions until the next producer price index release", kAlfredPpi, "As sessions_until_cpi", "release"},
        {"ppi_next1", "1 when PPI is the next session", kAlfredPpi, "As sessions_until_ppi", "release"},
        {"sessions_since_ppi", "NYSE sessions since the latest producer price index release", kAlfredPpi,
         "Observed release date on or before the row date", "release"},
        {"sessions_until_opex_monthly", "NYSE sessions until the next monthly equity option expiry", kCboe,
         "Third Friday, or the Thursday before when it is an NYSE holiday; rule known from 1 January 2015", "calendar"},
        {"sessions_until_opex_quarterly", "NYSE sessions until the next quarterly expiry (March, June, September, December)", kCboe,
         "As sessions_until_opex_monthly", "calendar"},
        {"sessions_until_vix_expiry", "NYSE sessions until the next VIX expiry", "https://www.cboe.com/tradable_products/vix/vix_options/specifications/",
         "30 days before the next month's third Friday, moved back to a session; rule", "calendar"},
        {"sessions_until_tax_deadline", "NYSE sessions until the US individual tax deadline", "https://www.irs.gov/filing/individuals/when-to-file",
         "April 15, or the next weekday; rule", "calendar"},
        {"month_start_window", "1 on the first two NYSE sessions of a calendar month", kNyse, "Calendar rule", "calendar"},
        {"month_end_window", "1 on the last three NYSE sessions of a calendar month", kNyse, "Calendar rule", "calendar"},
        {"quarter_end_window", "1 on the last three NYSE sessions of a calendar quarter", kNyse, "Calendar rule", "calendar"},
        {"long_weekend_next", "1 when the next session is at least four calendar days later", kNyse, "NYSE holiday rules", "calendar"},
        {"half_day_next", "1 when the next session is a 13:00 early close", kNyse, "NYSE early-close rules", "calendar"},
    };
    return specs;
}

namespace {

std::optional<double> as_double(std::optional<int> v) {
    if (!v) return std::nullopt;
    return static_cast<double>(*v);
}

std::optional<double> window(std::optional<int> v, int low, int high) {
    if (!v) return std::nullopt;
    return (*v >= low && *v <= high) ? 1.0 : 0.0;
}

// Latest text score on or before the row date, with its index in the release-sorted vector.
std::optional<std::size_t> latest_text(const std::vector<TextScore>& rows, Day as_of) {
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < rows.size() && rows[i].release <= as_of; ++i) found = i;
    return found;
}

}  // namespace

std::vector<std::optional<double>> feature_row(Day session, const EventStore& events, const std::vector<TextScore>& statements,
                                               const std::vector<TextScore>& minutes) {
    std::vector<std::optional<double>> v;
    const auto fomc_until = until_value(events.of("fomc_decision"), session);
    v.push_back(as_double(fomc_until));
    v.push_back(as_double(since_value(events.of("fomc_decision"), session)));
    v.push_back(window(fomc_until, 1, 1));
    v.push_back(window(fomc_until, 1, 5));
    v.push_back(as_double(until_value(events.of("fomc_press"), session)));
    v.push_back(as_double(since_value(events.of("fomc_press"), session)));
    v.push_back(as_double(since_value(events.of("fomc_minutes"), session)));

    const auto statement = latest_text(statements, session);
    if (statement) {
        const double tone = statements[*statement].tone;
        v.push_back(tone);
        v.push_back(*statement > 0 ? std::optional<double>{tone - statements[*statement - 1].tone} : std::nullopt);
        double trailing = 0.0;
        std::size_t count = 0;
        for (std::size_t i = *statement + 1; i-- > 0 && count < 8;) {
            trailing += statements[i].tone;
            ++count;
        }
        v.push_back(tone - trailing / static_cast<double>(count));
        v.push_back(statements[*statement].changed_share);
    } else {
        for (int i = 0; i < 4; ++i) v.push_back(std::nullopt);
    }
    const auto minute = latest_text(minutes, session);
    v.push_back(minute ? std::optional<double>{minutes[*minute].tone} : std::nullopt);

    for (const char* type : {"cpi", "payrolls"}) {
        const auto until = until_value(events.of(type), session);
        v.push_back(as_double(until));
        v.push_back(as_double(since_value(events.of(type), session)));
        v.push_back(window(until, 1, 1));
    }
    for (const char* type : {"retail_sales", "industrial_production", "ppi"}) {
        const auto until = until_value(events.of(type), session);
        v.push_back(as_double(until));
        v.push_back(window(until, 1, 1));
        v.push_back(as_double(since_value(events.of(type), session)));
    }

    v.push_back(as_double(until_value(events.of("opex_monthly"), session)));
    v.push_back(as_double(until_value(events.of("opex_quarterly"), session)));
    v.push_back(as_double(until_value(events.of("vix_expiry"), session)));
    v.push_back(as_double(until_value(events.of("tax_deadline"), session)));

    const year_month_day ymd{session};
    const Day month_start = make_day(int(ymd.year()), unsigned(ymd.month()), 1);
    const Day next_month = add_months(month_start, 1);
    const int from_start = sessions_between(month_start, session + days{1}, session);
    const int to_end = sessions_between(session, next_month, session);
    v.push_back(from_start <= 2 ? 1.0 : 0.0);
    v.push_back(to_end <= 3 ? 1.0 : 0.0);
    const unsigned m = unsigned(ymd.month());
    v.push_back((to_end <= 3 && (m == 3 || m == 6 || m == 9 || m == 12)) ? 1.0 : 0.0);
    const Day next = next_session(session + days{1}, session);
    v.push_back((next - session).count() >= 4 ? 1.0 : 0.0);
    v.push_back(is_early_close(next) ? 1.0 : 0.0);
    return v;
}

}  // namespace factor_events
