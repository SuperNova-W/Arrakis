#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace arrakis::straddle {

// Pretend-money earnings straddle bots, one account per stock. Nothing here can reach a broker.

struct Settings {
    double starting_cash = 10'000.0;
    double max_relative_spread = 0.10;  // combined spread over combined mid
    double margin = 0.02;               // required gain over the ask
    double position_fraction = 0.10;    // target share of cash per trade; one contract is allowed if affordable
    double fee_per_leg = 0.65;          // assumed, per contract, each way
};

// Written after the close of `as_of`, before the entry session. Dates are ISO yyyy-mm-dd.
struct Forecast {
    std::string symbol;
    std::string report_date;
    std::string as_of;
    std::string entry_date;
    std::string exit_date;
    std::string expiry;
    double predicted_ratio = 0.0;  // exit value over entry mid; 1 means fairly priced
    std::string model_id;
};

// Closing quotes for a same-strike call and put.
struct PairQuote {
    std::string date;
    std::string symbol;
    std::string expiry;
    double strike = 0.0;
    double call_delta = 0.0;
    double call_bid = 0.0, call_ask = 0.0, put_bid = 0.0, put_ask = 0.0;

    [[nodiscard]] double bid() const { return call_bid + put_bid; }
    [[nodiscard]] double ask() const { return call_ask + put_ask; }
    [[nodiscard]] double mid() const { return (bid() + ask()) / 2.0; }
};

struct Position {
    Forecast forecast;
    double strike = 0.0;
    int contracts = 0;
    double entry_ask = 0.0;
};

struct Account {
    double cash = 0.0;
    int forecasts = 0, skipped = 0, trades = 0, wins = 0, estimated = 0;
    double realized = 0.0;
    std::map<std::string, Forecast> pending;  // by report date
    std::map<std::string, Position> open;     // by report date
};

struct Decision {
    int contracts = 0;
    std::string reason;  // set when contracts is zero
};

[[nodiscard]] Decision decide(const Settings& settings, double cash, double predicted_ratio, const PairQuote& quote);

// The pair whose call delta is nearest 0.50, for the expiry chosen the evening before.
[[nodiscard]] std::optional<PairQuote> at_the_money(const std::vector<PairQuote>& quotes, const std::string& date,
                                                    const std::string& symbol, const std::string& expiry);

// Append-only JSON-lines record. Every event is flushed to disk before the in-memory state changes, and
// the state is rebuilt from the file, so rerunning a day cannot trade twice.
class Book {
public:
    Book(std::filesystem::path file, std::vector<std::string> symbols, Settings settings);

    // Returns false when it is already recorded. Throws if it was not made before the entry session.
    bool record_forecast(const Forecast& forecast);
    // Enters and exits everything due on or before `date`, using that date's quotes.
    void settle(const std::string& date, const std::vector<PairQuote>& quotes);

    [[nodiscard]] const std::map<std::string, Account>& accounts() const { return accounts_; }
    [[nodiscard]] std::string summary_json(const std::string& as_of) const;

private:
    void append(const std::string& line);
    void apply(const std::string& line);

    std::filesystem::path file_;
    Settings settings_;
    std::map<std::string, Account> accounts_;
};

[[nodiscard]] std::vector<Forecast> read_forecasts(const std::filesystem::path& csv);
[[nodiscard]] std::vector<PairQuote> read_quotes(const std::filesystem::path& csv);

}  // namespace arrakis::straddle
