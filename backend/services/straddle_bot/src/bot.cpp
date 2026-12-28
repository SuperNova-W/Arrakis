#include "arrakis/straddle/bot.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace arrakis::straddle {
namespace {
namespace json = boost::json;

void require_date(const std::string& value, const char* name) {
    const bool ok = value.size() == 10 && value[4] == '-' && value[7] == '-' &&
                    std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) || c == '-'; });
    if (!ok) throw std::invalid_argument(std::string("bad date in ") + name + ": '" + value + "'");
}

double number(const std::string& text, const std::string& column) {
    std::size_t used = 0;
    double value = 0.0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception&) {
        throw std::invalid_argument("bad number in " + column + ": '" + text + "'");
    }
    if (used != text.size() || !std::isfinite(value)) throw std::invalid_argument("bad number in " + column + ": '" + text + "'");
    return value;
}

std::vector<std::string> split(std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::vector<std::string> out;
    std::stringstream stream(line);
    std::string field;
    while (std::getline(stream, field, ',')) out.push_back(field);
    if (!line.empty() && line.back() == ',') out.emplace_back();
    return out;
}

std::vector<std::vector<std::string>> read_csv(const std::filesystem::path& path, const std::vector<std::string>& columns) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    std::string line;
    if (!std::getline(in, line) || split(line) != columns) throw std::runtime_error("unexpected header in " + path.string());
    std::vector<std::vector<std::string>> rows;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto row = split(line);
        if (row.size() != columns.size()) throw std::runtime_error("wrong field count in " + path.string());
        rows.push_back(std::move(row));
    }
    return rows;
}

json::object to_json(const Forecast& f) {
    return {{"symbol", f.symbol}, {"report_date", f.report_date}, {"as_of", f.as_of}, {"entry_date", f.entry_date},
            {"exit_date", f.exit_date}, {"expiry", f.expiry}, {"predicted_ratio", f.predicted_ratio}, {"model_id", f.model_id}};
}

std::string text(const json::object& o, const char* key) { return json::value_to<std::string>(o.at(key)); }
double real(const json::object& o, const char* key) { return o.at(key).to_number<double>(); }
}  // namespace

Decision decide(const Settings& settings, double cash, double predicted_ratio, const PairQuote& quote) {
    const double mid = quote.mid();
    const double spread = quote.ask() - quote.bid();
    const bool priced = quote.call_bid > 0 && quote.put_bid > 0 && quote.call_ask >= quote.call_bid && quote.put_ask >= quote.put_bid;
    if (!priced || !std::isfinite(mid)) return {0, "no usable quote"};
    if (!std::isfinite(predicted_ratio) || predicted_ratio <= 0) return {0, "no usable forecast"};
    if (spread / mid > settings.max_relative_spread) return {0, "too expensive to trade"};
    if (predicted_ratio * mid - spread / 2.0 <= quote.ask() * (1.0 + settings.margin)) return {0, "options already price in the move"};
    // Keep enough cash back for the closing fee, so an account can never go below zero.
    const double cost = quote.ask() * 100.0 + 4.0 * settings.fee_per_leg;
    if (cost > cash) return {0, "one contract costs more than the account holds"};
    return {std::max(1, static_cast<int>(std::floor(settings.position_fraction * cash / cost))), ""};
}

std::optional<PairQuote> at_the_money(const std::vector<PairQuote>& quotes, const std::string& date, const std::string& symbol,
                                      const std::string& expiry) {
    std::optional<PairQuote> best;
    for (const auto& q : quotes) {
        if (q.date != date || q.symbol != symbol || q.expiry != expiry) continue;
        if (q.call_delta < 0.35 || q.call_delta > 0.65 || q.call_bid <= 0 || q.put_bid <= 0) continue;
        const double d = std::abs(q.call_delta - 0.5);
        const double b = best ? std::abs(best->call_delta - 0.5) : 1.0;
        if (!best || d < b || (d == b && q.strike < best->strike)) best = q;
    }
    return best;
}

Book::Book(std::filesystem::path file, std::vector<std::string> symbols, Settings settings)
    : file_(std::move(file)), settings_(settings) {
    for (const auto& s : symbols) accounts_[s].cash = settings_.starting_cash;
    std::ifstream in(file_);
    std::string line;
    while (std::getline(in, line)) {
        if (in.eof()) throw std::runtime_error("ledger ends in a partial line: " + file_.string());
        apply(line);
    }
}

void Book::append(const std::string& line) {
    const int fd = ::open(file_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open ledger");
    const std::string data = line + "\n";
    const auto written = ::write(fd, data.data(), data.size());
    const bool ok = written == static_cast<ssize_t>(data.size()) && ::fsync(fd) == 0;
    const int error = errno;
    ::close(fd);
    if (!ok) throw std::system_error(error, std::generic_category(), "write ledger");
    apply(line);
}

void Book::apply(const std::string& line) {
    const json::object o = json::parse(line).as_object();
    const std::string event = text(o, "event");
    const std::string report = text(o, "report_date");
    auto& account = accounts_.at(text(o, "symbol"));
    if (event == "forecast") {
        Forecast f{text(o, "symbol"), report, text(o, "as_of"), text(o, "entry_date"), text(o, "exit_date"),
                   text(o, "expiry"), real(o, "predicted_ratio"), text(o, "model_id")};
        ++account.forecasts;
        account.pending.emplace(report, std::move(f));
    } else if (event == "skip") {
        ++account.skipped;
        account.pending.erase(report);
    } else if (event == "open") {
        Position p{account.pending.at(report), real(o, "strike"), static_cast<int>(real(o, "contracts")), real(o, "price")};
        account.cash += real(o, "cash_change");
        account.pending.erase(report);
        account.open.emplace(report, std::move(p));
    } else if (event == "close") {
        account.cash += real(o, "cash_change");
        const double profit = real(o, "profit");
        account.realized += profit;
        ++account.trades;
        if (o.at("estimated").as_bool()) ++account.estimated;
        if (profit > 0) ++account.wins;
        account.open.erase(report);
    } else {
        throw std::runtime_error("unknown ledger event " + event);
    }
}

bool Book::record_forecast(const Forecast& f) {
    require_date(f.report_date, "report_date");
    require_date(f.as_of, "as_of");
    require_date(f.entry_date, "entry_date");
    require_date(f.exit_date, "exit_date");
    require_date(f.expiry, "expiry");
    const auto account = accounts_.find(f.symbol);
    if (account == accounts_.end()) throw std::invalid_argument("no bot for " + f.symbol);
    if (f.as_of >= f.entry_date) throw std::invalid_argument("forecast for " + f.symbol + " was not made before entry");
    if (f.entry_date >= f.exit_date || f.exit_date >= f.expiry) throw std::invalid_argument("dates out of order for " + f.symbol);
    if (!std::isfinite(f.predicted_ratio)) throw std::invalid_argument("forecast is not a number for " + f.symbol);
    // The same report, or a second report entered on the same day, is recorded once.
    std::ifstream in(file_);
    std::string line;
    while (std::getline(in, line)) {
        const auto o = json::parse(line).as_object();
        if (text(o, "event") == "forecast" && text(o, "symbol") == f.symbol &&
            (text(o, "report_date") == f.report_date || text(o, "entry_date") == f.entry_date))
            return false;
    }
    auto o = to_json(f);
    o["event"] = "forecast";
    append(json::serialize(o));
    return true;
}

void Book::settle(const std::string& date, const std::vector<PairQuote>& quotes) {
    require_date(date, "settle");
    for (const auto& [symbol, account] : accounts_) {
        // Copies: append() changes the maps.
        const auto open = account.open;
        for (const auto& [report, p] : open) {
            if (p.forecast.exit_date > date) continue;
            const auto q = std::find_if(quotes.begin(), quotes.end(), [&](const PairQuote& x) {
                return x.date == date && x.symbol == symbol && x.expiry == p.forecast.expiry && x.strike == p.strike;
            });
            double price = 0.0, mid = 0.0;
            const bool estimated = q == quotes.end();
            if (estimated) {
                // The data source dropped this strike. A straddle is cheapest at the money, so the at-the-money bid for
                // the same expiry is a floor; so is the value if exercised. Use the larger of the two floors.
                const auto near = at_the_money(quotes, date, symbol, p.forecast.expiry);
                if (!near) continue;  // stays open and shown as overdue until some price arrives
                const double stock = near->strike + (near->call_bid + near->call_ask - near->put_bid - near->put_ask) / 2.0;
                price = mid = std::max(near->bid(), std::abs(stock - p.strike));
            } else {
                price = q->bid();
                mid = q->mid();
            }
            const double fee = 2.0 * settings_.fee_per_leg * p.contracts;
            const double proceeds = price * 100.0 * p.contracts - fee;
            append(json::serialize(json::object{{"event", "close"}, {"symbol", symbol}, {"report_date", report}, {"date", date},
                                                {"price", price}, {"mid", mid}, {"cash_change", proceeds}, {"estimated", estimated},
                                                {"late", date > p.forecast.exit_date},
                                                {"profit", proceeds - p.entry_ask * 100.0 * p.contracts - fee}}));
        }
        const auto pending = account.pending;
        for (const auto& [report, f] : pending) {
            if (f.entry_date > date) continue;
            const auto skip = [&](const std::string& reason) {
                append(json::serialize(json::object{{"event", "skip"}, {"symbol", symbol}, {"report_date", report}, {"date", date}, {"reason", reason}}));
            };
            if (f.entry_date < date) {
                skip("no prices arrived for the entry day");
                continue;
            }
            const auto q = at_the_money(quotes, date, symbol, f.expiry);
            if (!q) {
                skip("no usable quote");
                continue;
            }
            const auto d = decide(settings_, accounts_.at(symbol).cash, f.predicted_ratio, *q);
            if (d.contracts == 0) {
                skip(d.reason);
                continue;
            }
            const double cost = q->ask() * 100.0 * d.contracts + 2.0 * settings_.fee_per_leg * d.contracts;
            append(json::serialize(json::object{{"event", "open"}, {"symbol", symbol}, {"report_date", report}, {"date", date},
                                                {"strike", q->strike}, {"contracts", d.contracts}, {"price", q->ask()},
                                                {"mid", q->mid()}, {"cash_change", -cost}}));
        }
    }
}

std::string Book::summary_json(const std::string& as_of) const {
    json::array bots;
    double cash = 0.0, invested = 0.0, realized = 0.0;
    int trades = 0, wins = 0;
    for (const auto& [symbol, a] : accounts_) {
        json::array open, pending;
        double held = 0.0;
        for (const auto& [report, p] : a.open) {
            held += p.entry_ask * 100.0 * p.contracts;
            open.push_back(json::object{{"report_date", report}, {"strike", p.strike}, {"expiry", p.forecast.expiry},
                                        {"contracts", p.contracts}, {"cost", p.entry_ask * 100.0 * p.contracts},
                                        {"overdue", p.forecast.exit_date < as_of}});
        }
        for (const auto& [report, f] : a.pending)
            pending.push_back(json::object{{"report_date", report}, {"entry_date", f.entry_date}, {"predicted_ratio", f.predicted_ratio}, {"model_id", f.model_id}});
        bots.push_back(json::object{{"symbol", symbol}, {"cash", a.cash}, {"open_at_cost", held}, {"realized_profit", a.realized},
                                    {"forecasts", a.forecasts}, {"skipped", a.skipped}, {"trades", a.trades}, {"wins", a.wins}, {"estimated_exits", a.estimated},
                                    {"open", open}, {"pending", pending}});
        cash += a.cash;
        invested += held;
        realized += a.realized;
        trades += a.trades;
        wins += a.wins;
    }
    return json::serialize(json::object{{"as_of", as_of}, {"pretend_money", true}, {"model_validated", false},
                                        {"prediction_status", "experimental"}, {"cash", cash}, {"open_at_cost", invested},
                                        {"realized_profit", realized}, {"trades", trades}, {"wins", wins}, {"bots", bots}});
}

std::vector<Forecast> read_forecasts(const std::filesystem::path& csv) {
    std::vector<Forecast> out;
    for (const auto& r : read_csv(csv, {"symbol", "report_date", "as_of", "entry_date", "exit_date", "expiry", "predicted_ratio", "model_id"}))
        out.push_back({r[0], r[1], r[2], r[3], r[4], r[5], number(r[6], "predicted_ratio"), r[7]});
    return out;
}

std::vector<PairQuote> read_quotes(const std::filesystem::path& csv) {
    std::vector<PairQuote> out;
    for (const auto& r : read_csv(csv, {"date", "symbol", "expiry", "strike", "call_delta", "call_bid", "call_ask", "put_bid", "put_ask"}))
        out.push_back({r[0], r[1], r[2], number(r[3], "strike"), number(r[4], "call_delta"), number(r[5], "call_bid"),
                       number(r[6], "call_ask"), number(r[7], "put_bid"), number(r[8], "put_ask")});
    return out;
}

}  // namespace arrakis::straddle
