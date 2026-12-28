// Builds the events factor panels from saved inputs only. Reads raw/ (Fed pages, ALFRED lists, fed_text.csv)
// and the SPY session list. Never runs FinBERT; score_text.sh writes fed_text.csv.
// Usage: events_factor <repo_root> <data_dir>
#include "event_index.hpp"
#include "fed_calendar.hpp"
#include "market_calendar.hpp"
#include "panel.hpp"
#include "release_schedule.hpp"
#include "text_scores.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

namespace fe = factor_events;

namespace {

struct ReleaseSeries {
    std::string type;
    std::string file;
    int nominal_day;
    std::string time_ny;
    std::string alfred_rid;
};

std::vector<fe::Day> read_spy_sessions(const std::filesystem::path& csv) {
    std::ifstream in(csv);
    if (!in) throw std::runtime_error("cannot read " + csv.string());
    std::string line;
    std::getline(in, line);
    std::vector<fe::Day> sessions;
    while (std::getline(in, line)) {
        std::stringstream row(line);
        std::string symbol, timestamp;
        std::getline(row, symbol, ',');
        std::getline(row, timestamp, ',');
        const long long seconds_utc = std::stoll(timestamp);
        sessions.push_back(fe::Day{fe::days{seconds_utc / 86400}});
    }
    if (sessions.empty()) throw std::runtime_error("no sessions in " + csv.string());
    for (std::size_t i = 1; i < sessions.size(); ++i) {
        if (sessions[i] <= sessions[i - 1]) throw std::runtime_error("SPY sessions are not strictly increasing");
    }
    return sessions;
}

void check_sessions_match_rules(const std::vector<fe::Day>& spy) {
    // Every SPY row must be a session under the rules, and every session in its span must be in SPY.
    const std::set<fe::Day> present(spy.begin(), spy.end());
    for (const auto d : spy) {
        if (!fe::is_session(d, d)) throw std::runtime_error("SPY row on a non-session day " + fe::iso(d));
    }
    for (fe::Day d = spy.front(); d <= spy.back(); d += fe::days{1}) {
        const bool rule = fe::is_session(d, d);
        if (rule != (present.count(d) == 1)) throw std::runtime_error("session calendar disagrees with SPY on " + fe::iso(d));
    }
}

void check_text_rows(const std::vector<fe::TextScore>& rows, const fe::FedCalendar& calendar) {
    std::set<fe::Day> statement_days, minutes_days;
    for (const auto& meeting : calendar.meetings) {
        if (meeting.statement) statement_days.insert(*meeting.statement);
        if (meeting.minutes_release) minutes_days.insert(*meeting.minutes_release);
    }
    for (const auto& row : rows) {
        const bool known = row.type == "statement" ? statement_days.count(row.release) == 1
                           : row.type == "minutes" ? minutes_days.count(row.release) == 1
                                                   : false;
        if (!known) throw std::runtime_error("fed_text.csv row not in the Fed calendar: " + fe::iso(row.release) + " " + row.type);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: events_factor <repo_root> <data_dir>\n";
        return 64;
    }
    const std::filesystem::path root = argv[1];
    const std::filesystem::path data = argv[2];
    const std::filesystem::path raw = data / "raw";
    std::filesystem::create_directories(data);

    const auto spy = read_spy_sessions(root / "backend/data/history/SPY.csv");
    check_sessions_match_rules(spy);

    const auto calendar = fe::load_fed_calendar(raw);
    fe::check_calendar(calendar, 2015, 2026);
    const auto text = fe::read_text_scores(raw / "fed_text.csv");
    check_text_rows(text, calendar);

    fe::EventStore store;
    std::vector<fe::Event> all;
    auto add = [&](std::vector<fe::Event> events) {
        for (auto& e : events) {
            store.by_type[e.type].push_back(e);
            all.push_back(e);
        }
    };
    add(fe::fomc_events(calendar));

    const std::vector<ReleaseSeries> series{
        {"cpi", "cpi_dates.txt", 13, "08:30", "10"},
        {"payrolls", "payrolls_dates.txt", 0, "08:30", "50"},
        {"retail_sales", "retail_sales_dates.txt", 15, "08:30", "9"},
        {"industrial_production", "industrial_production_dates.txt", 16, "09:15", "13"},
        {"ppi", "ppi_dates.txt", 13, "08:30", "46"},
    };
    std::cout << "release counts (one per calendar month; revision-only dates dropped):\n";
    for (const auto& s : series) {
        const auto candidates = fe::read_alfred_dates(raw / s.file);
        const auto actual = fe::monthly_releases(candidates, s.nominal_day == 0 ? 5 : s.nominal_day, 2015, 2026);
        std::map<int, int> per_year;
        for (const auto d : actual) ++per_year[int(fe::year_month_day{d}.year())];
        std::cout << "  " << s.type << " (ALFRED rid " << s.alfred_rid << ", " << candidates.size() << " candidates):";
        for (const auto& [year_value, count] : per_year) std::cout << ' ' << year_value << '=' << count;
        std::cout << '\n';
        const std::string source = "https://alfred.stlouisfed.org/release/downloaddates?rid=" + s.alfred_rid + "&ff=txt";
        add(fe::release_events(s.type, actual, s.nominal_day, s.time_ny, source));
    }

    const std::string cboe = "https://www.cboe.com/tradable_products/equity_indices/weekly_options/specifications/";
    const fe::Day rule_known = fe::make_day(2015, 1, 1);
    for (int y = 2015; y <= 2027; ++y) {
        for (unsigned m = 1; m <= 12; ++m) {
            const fe::Day expiry = fe::monthly_expiry(y, m);
            add({fe::Event{"opex_monthly", expiry, rule_known, std::nullopt, false, "16:00", cboe}});
            if (m % 3 == 0) add({fe::Event{"opex_quarterly", expiry, rule_known, std::nullopt, false, "16:00", cboe}});
        }
        add({fe::Event{"tax_deadline", fe::tax_deadline(y), rule_known, std::nullopt, false, "all day",
                       "https://www.irs.gov/filing/individuals/when-to-file"}});
    }
    for (int y = 2015; y <= 2026; ++y) {
        for (unsigned m = 1; m <= 12; ++m) {
            add({fe::Event{"vix_expiry", fe::vix_expiry(y, m), rule_known, std::nullopt, false, "16:15",
                           "https://www.cboe.com/tradable_products/vix/vix_options/specifications/"}});
        }
    }
    for (auto& entry : store.by_type) fe::sort_by_date(entry.second);

    // Text: statements and minutes in release order.
    std::vector<fe::TextScore> statements, minutes;
    for (const auto& row : text) (row.type == "statement" ? statements : minutes).push_back(row);
    auto by_release = [](const fe::TextScore& a, const fe::TextScore& b) { return a.release < b.release; };
    std::sort(statements.begin(), statements.end(), by_release);
    std::sort(minutes.begin(), minutes.end(), by_release);

    // Event counts by type and year.
    std::map<std::pair<std::string, int>, int> counts;
    for (const auto& e : all) ++counts[{e.type, int(fe::year_month_day{e.date}.year())}];
    {
        std::ofstream out(data / "event_counts.tsv");
        out << "event_type\tyear\tcount\n";
        for (const auto& [key, count] : counts) out << key.first << '\t' << key.second << '\t' << count << '\n';
    }
    std::cout << "events by type and year written to event_counts.tsv\n";

    {
        std::sort(all.begin(), all.end(), [](const fe::Event& a, const fe::Event& b) { return std::tie(a.date, a.type) < std::tie(b.date, b.type); });
        std::ofstream out(data / "events.tsv");
        out << "event_type\tscheduled_date\ttime_ny\tknown_from\tvalid_until\tactual\tsource\n";
        for (const auto& e : all) {
            out << e.type << '\t' << fe::iso(e.date) << '\t' << e.time_ny << '\t' << fe::iso(e.known_from) << '\t'
                << (e.valid_until ? fe::iso(*e.valid_until) : std::string{}) << '\t' << (e.actual ? 1 : 0) << '\t' << e.source << '\n';
        }
    }

    const auto& specs = fe::feature_specs();
    auto write_panel = [&](const std::filesystem::path& path, fe::Day lo, fe::Day hi, std::vector<bool>& nonempty, std::vector<fe::Day>& first_seen) {
        std::ofstream out(path);
        out << "session_date,symbol";
        for (const auto& s : specs) out << ',' << s.name;
        out << '\n';
        std::size_t rows = 0;
        for (const auto session : spy) {
            if (session < lo || session > hi) continue;
            const auto values = fe::feature_row(session, store, statements, minutes);
            out << fe::iso(session) << ",*";
            for (std::size_t i = 0; i < values.size(); ++i) {
                out << ',';
                if (values[i]) {
                    out << std::setprecision(12) << *values[i];
                    if (!nonempty[i]) {
                        nonempty[i] = true;
                        first_seen[i] = session;
                    }
                }
            }
            out << '\n';
            ++rows;
        }
        return rows;
    };
    std::vector<bool> nonempty(specs.size(), false);
    std::vector<fe::Day> first_seen(specs.size());
    const auto dev_rows = write_panel(data / "panel_dev.csv", fe::make_day(1900, 1, 1), fe::make_day(2022, 12, 30), nonempty, first_seen);
    std::vector<bool> later_nonempty(specs.size(), false);
    std::vector<fe::Day> later_first(specs.size());
    const auto later_rows = write_panel(data / "panel_later.csv", fe::make_day(2022, 12, 31), fe::make_day(2099, 12, 31), later_nonempty, later_first);
    std::cout << "panel_dev rows=" << dev_rows << " panel_later rows=" << later_rows << " features=" << specs.size() << '\n';

    {
        std::ofstream out(data / "dictionary.tsv");
        out << "feature\tfamily\tdefinition\tsource\tpublication_rule\tvintage_status\tfirst_date\tprior_direction\trationale\n";
        for (std::size_t i = 0; i < specs.size(); ++i) {
            const auto& s = specs[i];
            const std::string first = nonempty[i] ? fe::iso(first_seen[i]) : std::string("none");
            // Calendar dates and Fed texts are not revised after publication, so every feature is real time.
            out << s.name << "\tevents\t" << s.definition << '\t' << s.source << '\t' << s.publication_rule << "\treal_time\t" << first
                << "\tnone\tPrespecified event-timing or text descriptor; no return scoring\n";
        }
    }
    return 0;
}
