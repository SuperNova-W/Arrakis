#include "arrakis/straddle/bot.hpp"

#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>

// straddle-bot --symbols FILE --ledger FILE --quotes CSV [--forecasts CSV] --as-of DATE --summary FILE
// Replays any missed days in order, then records tonight's forecasts. Safe to run again.
int main(int argc, char** argv) {
    using namespace arrakis::straddle;
    try {
        std::map<std::string, std::string> args;
        for (int i = 1; i + 1 < argc; i += 2) args[argv[i]] = argv[i + 1];
        for (const char* key : {"--symbols", "--ledger", "--quotes", "--as-of", "--summary"})
            if (!args.contains(key)) throw std::invalid_argument(std::string("missing ") + key);
        std::ifstream names(args["--symbols"]);
        if (!names) throw std::runtime_error("cannot open " + args["--symbols"]);
        std::vector<std::string> symbols;
        for (std::string s; names >> s;) symbols.push_back(s);
        if (symbols.empty()) throw std::runtime_error("no symbols");

        const std::string as_of = args["--as-of"];
        Book book(args["--ledger"], symbols, Settings{});
        const auto quotes = read_quotes(args["--quotes"]);
        std::set<std::string> dates;
        for (const auto& q : quotes)
            if (q.date <= as_of) dates.insert(q.date);
        for (const auto& date : dates) book.settle(date, quotes);
        int added = 0, late = 0;
        if (args.contains("--forecasts")) {
            for (const auto& f : read_forecasts(args["--forecasts"])) {
                if (f.as_of > as_of) throw std::invalid_argument("forecast is dated after --as-of");
                if (f.entry_date <= as_of) {
                    ++late;  // its entry has passed; recording it now would be hindsight
                    continue;
                }
                added += book.record_forecast(f) ? 1 : 0;
            }
        }
        std::ofstream out(args["--summary"], std::ios::trunc);
        out << book.summary_json(as_of) << '\n';
        if (!out.flush()) throw std::runtime_error("cannot write summary");
        std::cout << "as_of=" << as_of << " days=" << dates.size() << " new_forecasts=" << added << " late_forecasts=" << late << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "straddle-bot: " << error.what() << '\n';
        return 1;
    }
}
