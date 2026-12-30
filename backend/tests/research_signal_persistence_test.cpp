#include "arrakis/database/postgres.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

int main() {
    try {
        arrakis::database::PostgresPool database(arrakis::database::database_config_from_environment());
        database.persist_research_signal(
            "fixture-event-1", "XLK", "2026-09-08", "post_close", "2026-09-08T20:00:00Z",
            "2026-09-08T04:00:00Z", "complete", 2, false, "xlk-combined-features-v2",
            R"({"symbol":"XLK","date":"2026-09-08","revision":1})");
        database.persist_research_signal(
            "fixture-event-1", "XLK", "2026-09-08", "post_close", "2026-09-08T20:00:00Z",
            "2026-09-08T04:00:00Z", "complete", 2, false, "xlk-combined-features-v2",
            R"({"symbol":"XLK","date":"2026-09-08","revision":2})");
        std::cout << "PASS: repeated research-signal persistence completed without duplicate-key failure\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "research-signal-persistence-test: " << error.what() << '\n';
        return 1;
    }
}
