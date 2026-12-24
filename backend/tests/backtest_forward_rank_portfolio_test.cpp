#define ARRAKIS_FORWARD_RANK_PORTFOLIO_NO_MAIN
#include "../services/ml_model/src/backtest_forward_rank_portfolio.cpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace {
using namespace forward_rank_portfolio;

std::vector<Row> fixture_rows(std::size_t count) {
    std::vector<Row> rows;
    for (std::size_t d=0; d<count; ++d) {
        const auto point=std::chrono::sys_days{std::chrono::year{2022}/std::chrono::January/1}+std::chrono::days{static_cast<int>(d)};
        const std::chrono::year_month_day ymd{point};char date[11]{};
        std::snprintf(date,sizeof(date),"%04d-%02u-%02u",int(ymd.year()),unsigned(ymd.month()),unsigned(ymd.day()));
        for (std::size_t i=0;i<kSymbols.size();++i) {
            rows.push_back({date,std::string{kSymbols[i]},"2022-01",0.01*double(i+1),double(i),double(i),double(i)});
        }
    }
    return rows;
}

TEST(ForwardRankPortfolioTest, TurnoverChargesInitialEntryTransitionsAndFinalLiquidation) {
    const auto rows=fixture_rows(6); const auto intervals=nonoverlap_intervals(rows,5);
    Strategy s{"one",std::vector<std::map<std::string,double>>(1)};s.weights[0]["XLK"]=1.0;
    EXPECT_DOUBLE_EQ(turnover({},s.weights[0]),1.0);
    EXPECT_DOUBLE_EQ(turnover(s.weights[0],{}),1.0);
    const auto m=evaluate(intervals,s,5);
    EXPECT_NEAR(m.total_cost,0.001,1e-12);
    EXPECT_NEAR(m.net_return,m.raw_return-0.001,1e-12);
    EXPECT_DOUBLE_EQ(m.turnover,2.0);
}

TEST(ForwardRankPortfolioTest, RankerSelectsTopThreeWithDeterministicTieBreak) {
    auto rows=fixture_rows(5);std::map<std::string,Row> day;
    for(const auto&r:rows)if(r.date=="2022-01-01")day.emplace(r.etf_id,r);
    const auto selected=choose(day,0);
    ASSERT_EQ(selected.size(),3U);EXPECT_TRUE(selected.contains("XLU"));EXPECT_TRUE(selected.contains("XLV"));EXPECT_TRUE(selected.contains("XLY"));
    EXPECT_NEAR(selected.at("XLY"),1.0/3.0,1e-12);
}

TEST(ForwardRankPortfolioTest, FiveAndTwentySessionIntervalsDoNotOverlap) {
    const auto rows=fixture_rows(41);
    const auto five=nonoverlap_intervals(rows,5);const auto twenty=nonoverlap_intervals(rows,20);
    ASSERT_EQ(five.size(),8U);ASSERT_EQ(twenty.size(),2U);
    EXPECT_EQ(five[0].start,"2022-01-01");EXPECT_EQ(five[1].start,"2022-01-06");
    EXPECT_EQ(five[0].end,"2022-01-06");EXPECT_EQ(five[1].start,"2022-01-06");
    EXPECT_EQ(twenty[0].end,"2022-01-21");EXPECT_EQ(twenty[1].start,"2022-01-21");
}

TEST(ForwardRankPortfolioTest, CompoundsRawReturnsAndReportsDrawdownAndSharpe) {
    std::vector<Interval> intervals{{"a","a","f",{{"XLK",0.05}},{}},{"b","b","f",{{"XLK",-0.1}}, {}}};
    Strategy s{"one",{{{"XLK",1.0}},{{"XLK",1.0}}}};
    const auto m=evaluate(intervals,s,5,0.0);
    EXPECT_NEAR(m.raw_return,-0.055,1e-12);
    EXPECT_NEAR(m.net_return,-0.055,1e-12);
    EXPECT_NEAR(m.max_drawdown,0.1,1e-12);
    EXPECT_LT(m.sharpe,0.0);
}

TEST(ForwardRankPortfolioTest, RejectsAnyFutureOosDate) {
    const auto path=std::filesystem::temp_directory_path()/"arrakis_forward_rank_future_test.csv";
    {std::ofstream out{path};out<<"date,etf_id,actual_forward_return,predicted_rank_score,momentum_21,ma20_minus_ma50,fold_month\n"
        <<"2023-01-03|XLK,XLK,0.01,1,1,1,2023-01\n";}
    EXPECT_THROW(static_cast<void>(load_oos(path)),std::runtime_error);
    std::filesystem::remove(path);
}

TEST(ForwardRankPortfolioTest, BuyAndHoldUsesSameNextOpenToHorizonCloseWindow) {
    Interval interval{"2022-01-01", "2022-01-03", "2022-01", {}, {}};
    std::map<std::string, std::vector<DailyBar>> prices;
    for (const auto symbol : kSymbols) {
        prices[std::string{symbol}] = {
            {"2022-01-01", 90.0, 95.0},
            {"2022-01-02", 100.0, 110.0},
            {"2022-01-03", 115.0, 120.0}};
    }
    const auto with_benchmark = add_buy_hold({interval}, prices);
    ASSERT_EQ(with_benchmark.size(), 1U);
    EXPECT_NEAR(with_benchmark.front().benchmark_returns.at("XLK"), 0.2, 1e-12);
}

} // namespace
