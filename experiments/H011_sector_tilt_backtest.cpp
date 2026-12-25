#define ARRAKIS_FORWARD_RANK_PORTFOLIO_NO_MAIN
#include "../backend/services/ml_model/src/backtest_forward_rank_portfolio.cpp"

// H011 development-only, shrunk long-only sector tilt. The score is the frozen
// H007 ranker's predicted cross-sectional score; this portfolio takes only 10%
// gross active risk around equal weights and leaves 90% in the equal-weight core.
int main(int argc, char** argv) {
    using namespace forward_rank_portfolio;
    try {
        if (argc != 4) {
            std::cerr << "Usage: H011_sector_tilt_backtest <oos.csv> <prices-dir> <out.csv>\n";
            return 2;
        }
        const auto rows = load_oos(argv[1]);
        const auto intervals = nonoverlap_intervals(rows, 5);
        const auto prices = load_prices(argv[2]);
        const auto full = add_buy_hold(intervals, prices);
        std::map<std::string, std::map<std::string, Row>> by_date;
        for (const auto& row : rows) by_date[row.date].emplace(row.etf_id, row);

        std::vector<std::map<std::string, double>> tilt_weights;
        for (const auto& interval : intervals) {
            const auto& cross = by_date.at(interval.start);
            if (cross.size() != kSymbols.size()) throw std::runtime_error{"incomplete ETF cross section"};
            double mean = 0.0;
            for (const auto& [_, row] : cross) mean += row.rank;
            mean /= static_cast<double>(cross.size());
            double l1 = 0.0;
            for (const auto& [_, row] : cross) l1 += std::abs(row.rank - mean);
            if (!(l1 > 0.0)) throw std::runtime_error{"degenerate score cross section"};
            std::map<std::string, double> weights;
            for (const auto& [symbol, row] : cross) {
                const double active = 0.10 * (row.rank - mean) / l1;
                weights.emplace(symbol, 1.0 / 11.0 + active);
            }
            for (const auto& [_, weight] : weights)
                if (weight < 0.0) throw std::runtime_error{"frozen tilt became short; refusing run"};
            tilt_weights.push_back(std::move(weights));
        }
        std::vector<Strategy> strategies{
            {"H011_10pct_shrunk_rank_tilt", tilt_weights},
            {"equal_weight_11", make_weights(rows, intervals, 3)},
            {"momentum_top3", make_weights(rows, intervals, 1)},
        };
        std::ofstream out{argv[3]};
        if (!out) throw std::runtime_error{"cannot write H011 report"};
        out << "strategy,horizon_sessions,intervals,fold_count,raw_return,net_return,total_cost,net_sharpe,net_sortino,cagr,max_drawdown,turnover,hit_rate,profit_factor,excess_vs_equal_weight_mean,excess_ci_low,excess_ci_high\n" << std::setprecision(12);
        auto returns_path = std::filesystem::path{argv[3]};
        returns_path += ".returns.csv";
        std::ofstream ret{returns_path};
        if (!ret) throw std::runtime_error{"cannot write H011 interval returns"};
        ret << "strategy,signal_date,interval_end,fold_month,raw_return,turnover,cost,net_return\n" << std::setprecision(12);
        const auto& equal_strategy = strategies.at(1);
        std::vector<double> equal_path;
        for (std::size_t i = 0; i < intervals.size(); ++i) {
            double raw = 0.0;
            for (const auto& [symbol, weight] : equal_strategy.weights[i]) raw += weight * full[i].returns.at(symbol);
            double cost = turnover(i == 0 ? std::map<std::string, double>{} : equal_strategy.weights[i - 1], equal_strategy.weights[i]) * 0.0005;
            if (i + 1 == intervals.size()) cost += turnover(equal_strategy.weights[i], {}) * 0.0005;
            equal_path.push_back(raw - cost);
        }
        for (const auto& strategy : strategies) {
            const auto metrics = evaluate(full, strategy, 5, 5.0); // 1 fee + 2 spread + 2 slippage bp
            std::vector<double> path;
            for (std::size_t i = 0; i < intervals.size(); ++i) {
                double raw = 0.0;
                for (const auto& [symbol, weight] : strategy.weights[i]) raw += weight * full[i].returns.at(symbol);
                double turn = turnover(i == 0 ? std::map<std::string, double>{} : strategy.weights[i - 1], strategy.weights[i]);
                double cost = turn * 0.0005;
                if (i + 1 == intervals.size()) { const double liquidation = turnover(strategy.weights[i], {}); turn += liquidation; cost += liquidation * 0.0005; }
                path.push_back(raw - cost);
                ret << strategy.name << ',' << intervals[i].start << ',' << intervals[i].end << ',' << intervals[i].fold
                    << ',' << raw << ',' << turn << ',' << cost << ',' << raw - cost << '\n';
            }
            std::vector<double> excess;
            if (strategy.name == "equal_weight_11") excess.assign(intervals.size(), 0.0);
            else for (std::size_t i = 0; i < intervals.size(); ++i) excess.push_back(path[i] - equal_path[i]);
            const auto ci = block_bootstrap_ci(excess, 20261224U);
            const double mean_excess = std::accumulate(excess.begin(), excess.end(), 0.0) / static_cast<double>(excess.size());
            out << strategy.name << ",5," << metrics.intervals << ',' << metrics.fold_count << ','
                << metrics.raw_return << ',' << metrics.net_return << ',' << metrics.total_cost << ','
                << metrics.sharpe << ',' << metrics.sortino << ',' << metrics.cagr << ','
                << metrics.max_drawdown << ',' << metrics.turnover << ',' << metrics.hit_rate << ','
                << metrics.profit_factor << ',' << mean_excess << ',' << ci[0] << ',' << ci[1] << '\n';
        }
        std::cout << "Wrote H011 development-only report through 2022-10-31: " << argv[3] << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "H011_sector_tilt_backtest: " << e.what() << '\n';
        return 1;
    }
}
