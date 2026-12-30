#define ARRAKIS_FORWARD_RETURN_RANK_DATASET_NO_MAIN
#include "../services/ml_model/src/build_forward_return_rank_dataset.cpp"

#include <cassert>
#include <chrono>
#include <fstream>
#include <sstream>

namespace {

struct Fixture final {
    std::filesystem::path root{std::filesystem::temp_directory_path() /
        ("arrakis_forward_rank_fixture_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()))};
    std::filesystem::path history{root / "history"};
    std::filesystem::path features{root / "features.csv"};
    std::filesystem::path output{root / "rank.csv"};
    std::vector<std::string> dates;

    Fixture() {
        std::filesystem::create_directories(history);
        const auto first = std::chrono::sys_days{std::chrono::year{2020}/1/2};
        for (int i = 0; i < 8; ++i) {
            const auto day = first + std::chrono::days{i};
            const std::chrono::year_month_day ymd{day};
            std::ostringstream text;
            text << std::setfill('0') << std::setw(4) << static_cast<int>(ymd.year()) << '-'
                 << std::setw(2) << static_cast<unsigned>(ymd.month()) << '-'
                 << std::setw(2) << static_cast<unsigned>(ymd.day());
            dates.push_back(text.str());
        }
        for (const auto symbol : kSectors) {
            std::ofstream market{history / (std::string{symbol} + ".csv")};
            market << "symbol,timestamp_utc,open,high,low,close,volume\n";
            for (std::size_t i = 0; i < dates.size(); ++i) {
                const auto day = std::chrono::sys_days{std::chrono::year{2020}/1/2} + std::chrono::days{i};
                const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(day.time_since_epoch()).count();
                double close = 100.0;
                if (i == 5 && symbol == "XLE") close = 110.0;
                const double open = i == 1 && symbol == "XLE" ? 90.0 : 100.0;
                market << symbol << ',' << timestamp << ',' << open << ",111,99," << close << ",1000\n";
            }
        }
        write_features();
    }

    void write_features(bool omit_one = false) {
        std::ofstream file{features};
        file << "date,sector_id,signal,nan_signal,target_next_close_up,future_close,forward_return_5\n";
        for (std::size_t d = 0; d < dates.size(); ++d) {
            for (std::size_t s = 0; s < kSectors.size(); ++s) {
                if (omit_one && d == 0 && s == 0) continue;
                file << dates[d] << ',' << kSectors[s] << ',' << s << ",nan,1,999,0.2\n";
            }
        }
    }

    ~Fixture() { std::filesystem::remove_all(root); }
};

[[nodiscard]] std::vector<std::vector<std::string>> read_output(const std::filesystem::path& path) {
    std::ifstream in{path};
    std::vector<std::vector<std::string>> rows;
    for (;;) {
        auto row = csv_record(in);
        if (row.empty()) break;
        rows.push_back(std::move(row));
    }
    return rows;
}

void horizon_cutoff_ties_and_safe_columns() {
    Fixture fixture;
    build(fixture.features, fixture.history, fixture.output, 5, fixture.dates[1], fixture.dates.back());
    const auto rows = read_output(fixture.output);
    assert(rows.size() == 1 + 2 * 11);  // max-date inclusive; session 2 is beyond the cutoff.
    assert(rows.front()[0] == "date");
    assert(rows.front()[1] == "sector_id");
    assert(rows.front()[2] == "target_forward_return");
    assert(rows.front()[3] == "target_rank");
    assert(rows.front().size() == 6);  // date, ETF, target, rank, signal, nan_signal
    assert(rows.front()[4] == "signal" && rows.front()[5] == "nan_signal");
    assert(rows[1][0] == fixture.dates[0] + "|XLB");
    assert(rows[1][1] == "XLB");
    assert(rows[1][2] == "0");
    assert(rows[1][3] == "5.5");  // ten tied returns occupy ranks 1..10.
    assert(rows[3][0] == fixture.dates[0] + "|XLE");
    assert(rows[3][1] == "XLE");
    assert(std::abs(std::stod(rows[3][2]) - (110.0 / 90.0 - 1.0)) < 1e-12);
    assert(rows[3][3] == "11");  // larger return receives larger relevance.
    assert(rows[1][5] == "nan");  // feature missingness survives unchanged.
}

void skips_incomplete_session() {
    Fixture fixture;
    fixture.write_features(true);
    build(fixture.features, fixture.history, fixture.output, 5, fixture.dates[1], fixture.dates.back());
    const auto rows = read_output(fixture.output);
    assert(rows.size() == 1 + 11);
    assert(rows[1][0] == fixture.dates[1] + "|XLB");
}

void drops_sessions_without_horizon_prices() {
    Fixture fixture;
    build(fixture.features, fixture.history, fixture.output, 5, fixture.dates.back(), fixture.dates.back());
    const auto rows = read_output(fixture.output);
    assert(rows.size() == 1 + 3 * 11);  // only source sessions 0..2 have t+5 prices.
    assert(rows.back()[0] == fixture.dates[2] + "|XLY");
}

void never_uses_prices_after_the_explicit_cutoff() {
    Fixture fixture;
    build(fixture.features, fixture.history, fixture.output, 5, fixture.dates[1], fixture.dates[5]);
    const auto rows = read_output(fixture.output);
    assert(rows.size() == 1 + 11);
    assert(rows.back()[0] == fixture.dates[0] + "|XLY");
}

void rejects_malformed_prices() {
    Fixture fixture;
    const auto path = fixture.history / "XLB.csv";
    std::ifstream source{path};
    std::string contents{std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
    const auto start = contents.find("100,1000");
    assert(start != std::string::npos);
    contents.replace(start, std::string{"100,1000"}.size(), "nan,1000");
    std::ofstream{path} << contents;
    bool rejected = false;
    try { build(fixture.features, fixture.history, fixture.output, 5, fixture.dates[1], fixture.dates.back()); }
    catch (const std::runtime_error&) { rejected = true; }
    assert(rejected);
}

void volatility_scale_uses_only_prices_through_feature_date() {
    History history;
    for (std::size_t index = 0; index <= 20; ++index) {
        history.closes.push_back(100.0 + static_cast<double>(index) +
                                 0.2 * static_cast<double>(index % 3));
    }
    const auto before_future_row = trailing_volatility(history, 20);
    const auto scaled = ranking_target(0.04, history, 20, 5, true);
    assert(before_future_row > 0.0);
    history.closes.push_back(10000.0);
    assert(trailing_volatility(history, 20) == before_future_row);
    assert(ranking_target(0.04, history, 20, 5, true) == scaled);
    assert(std::abs(scaled - 0.04 / (before_future_row * std::sqrt(5.0))) < 1e-12);
}

}  // namespace

int main() {
    horizon_cutoff_ties_and_safe_columns();
    skips_incomplete_session();
    drops_sessions_without_horizon_prices();
    never_uses_prices_after_the_explicit_cutoff();
    rejects_malformed_prices();
    volatility_scale_uses_only_prices_through_feature_date();
}
