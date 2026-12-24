#define ARRAKIS_VOLATILITY_REGRESSION_NO_MAIN
#include "../services/ml_model/src/train_volatility_regression.cpp"

#include <cassert>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace {

[[nodiscard]] std::string format_date(const std::chrono::sys_days day) {
    const std::chrono::year_month_day date{day};
    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << static_cast<int>(date.year()) << '-'
           << std::setw(2) << static_cast<unsigned int>(date.month()) << '-'
           << std::setw(2) << static_cast<unsigned int>(date.day());
    return output.str();
}

struct Fixture final {
    std::filesystem::path root{std::filesystem::temp_directory_path() /
        ("arrakis_volatility_cutoff_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()))};
    std::filesystem::path market{root / "xlk.csv"};
    std::filesystem::path spy{root / "spy.csv"};
    std::filesystem::path qqq{root / "qqq.csv"};
    std::filesystem::path vix{root / "vix.csv"};
    std::filesystem::path features{root / "features.csv"};
    std::vector<std::string> dates;
    std::string feature_end;
    std::string market_end;

    Fixture() {
        std::filesystem::create_directories(root);
        const auto first = std::chrono::sys_days{std::chrono::year{2022}/1/1};
        for (int index = 0; index < 380; ++index) {
            dates.push_back(format_date(first + std::chrono::days{index}));
        }
        feature_end = "2022-11-30";
        market_end = "2022-12-01";
        write_market(market);
        write_market(spy);
        write_market(qqq);
        write_vix();
        write_features();
    }

    ~Fixture() { std::filesystem::remove_all(root); }

    void write_market(const std::filesystem::path& path) const {
        std::ofstream output{path};
        output << "symbol,timestamp_utc,open,high,low,close,volume\n";
        for (std::size_t index = 0; index < dates.size(); ++index) {
            const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(
                (std::chrono::sys_days{std::chrono::year{2022}/1/1} +
                 std::chrono::days{static_cast<int>(index)}).time_since_epoch()).count();
            const auto price = 100.0 + static_cast<double>(index) * 0.01;
            output << "ETF," << timestamp << ',' << price << ',' << price + 1 << ','
                   << price - 1 << ',' << price + 0.25 << ",1000\n";
        }
    }

    void write_vix() const {
        std::ofstream output{vix};
        output << "date,value\n";
        for (const auto& date : dates) output << date << ",20\n";
    }

    void write_features() const {
        std::ofstream output{features};
        output << "date";
        for (const auto name : arrakis::news::kMarketFeatureNames) output << ',' << name;
        output << '\n';
        for (const auto& date : dates) {
            output << date;
            for (std::size_t index = 0; index < arrakis::news::kMarketFeatureNames.size(); ++index) {
                output << ",0";
            }
            output << '\n';
        }
    }
};

void inclusive_feature_cutoff_and_future_label_within_market_cutoff() {
    Fixture fixture;
    const auto market = load_market(fixture.market, fixture.market_end);
    const auto spy = load_market(fixture.spy, fixture.market_end);
    const auto qqq = load_market(fixture.qqq, fixture.market_end);
    const auto vix = load_vix(fixture.vix, fixture.market_end);
    const auto dataset = load_dataset(
        fixture.features, market, spy, qqq, vix, fixture.feature_end, fixture.market_end
    );
    assert(dataset.dates.back() == fixture.feature_end);
    assert(dataset.target_dates.back() == fixture.market_end);
    assert(dataset.target_dates.size() == dataset.row_count());
    for (const auto& date : dataset.target_dates) assert(date <= fixture.market_end);
    assert(market.dates.back() == fixture.market_end);
    assert(spy.dates.back() == fixture.market_end);
    assert(qqq.dates.back() == fixture.market_end);
    assert(vix.dates.back() == fixture.market_end);
    const auto last_row = row_slice(dataset, dataset.row_count() - 1, dataset.row_count());
    assert(last_row.dates.front() == fixture.feature_end);
    assert(last_row.target_dates.front() == fixture.market_end);
}

void excludes_later_feature_rows_including_2023() {
    Fixture fixture;
    const auto market = load_market(fixture.market, fixture.market_end);
    const auto spy = load_market(fixture.spy, fixture.market_end);
    const auto qqq = load_market(fixture.qqq, fixture.market_end);
    const auto vix = load_vix(fixture.vix, fixture.market_end);
    const auto dataset = load_dataset(
        fixture.features, market, spy, qqq, vix, fixture.feature_end, fixture.market_end
    );
    assert(!dataset.dates.empty());
    for (const auto& date : dataset.dates) {
        assert(date <= fixture.feature_end);
        assert(date < "2023-01-01");
    }
}

void rejects_malformed_or_reversed_cutoffs() {
    bool malformed_rejected = false;
    try {
        validate_date_cutoffs("2022-02-30", "2022-03-01");
    } catch (const std::invalid_argument&) {
        malformed_rejected = true;
    }
    assert(malformed_rejected);
    bool reversed_rejected = false;
    try {
        validate_date_cutoffs("2022-12-02", "2022-12-01");
    } catch (const std::invalid_argument&) {
        reversed_rejected = true;
    }
    assert(reversed_rejected);
    bool late_market_rejected = false;
    try {
        validate_date_cutoffs("2022-11-30", "2023-01-03");
    } catch (const std::invalid_argument&) {
        late_market_rejected = true;
    }
    assert(late_market_rejected);
}

void parses_cutoffs_and_caps_test_folds_at_november_2022() {
    std::array<char*, 15> arguments{
        const_cast<char*>("trainer"), const_cast<char*>("--input"), const_cast<char*>("features.csv"),
        const_cast<char*>("--market-data"), const_cast<char*>("xlk.csv"),
        const_cast<char*>("--benchmark-data"), const_cast<char*>("spy.csv"),
        const_cast<char*>("--qqq-data"), const_cast<char*>("qqq.csv"),
        const_cast<char*>("--vix-data"), const_cast<char*>("vix.csv"),
        const_cast<char*>("--feature-date-end"), const_cast<char*>("2022-11-30"),
        const_cast<char*>("--market-date-end"), const_cast<char*>("2022-12-01")};
    const auto options = parse_options(static_cast<int>(arguments.size()), arguments.data());
    assert(options.feature_date_end == "2022-11-30");
    assert(options.market_date_end == "2022-12-01");

    std::array<char*, 17> invalid_arguments{
        const_cast<char*>("trainer"), const_cast<char*>("--input"), const_cast<char*>("features.csv"),
        const_cast<char*>("--market-data"), const_cast<char*>("xlk.csv"),
        const_cast<char*>("--benchmark-data"), const_cast<char*>("spy.csv"),
        const_cast<char*>("--qqq-data"), const_cast<char*>("qqq.csv"),
        const_cast<char*>("--vix-data"), const_cast<char*>("vix.csv"),
        const_cast<char*>("--feature-date-end"), const_cast<char*>("2022-11-30"),
        const_cast<char*>("--market-date-end"), const_cast<char*>("2022-12-01"),
        const_cast<char*>("--test-month-end"), const_cast<char*>("2022-12")};
    bool late_fold_rejected = false;
    try {
        (void)parse_options(static_cast<int>(invalid_arguments.size()), invalid_arguments.data());
    } catch (const std::invalid_argument&) {
        late_fold_rejected = true;
    }
    assert(late_fold_rejected);
}

}  // namespace

int main() {
    inclusive_feature_cutoff_and_future_label_within_market_cutoff();
    excludes_later_feature_rows_including_2023();
    rejects_malformed_or_reversed_cutoffs();
    parses_cutoffs_and_caps_test_folds_at_november_2022();
}
