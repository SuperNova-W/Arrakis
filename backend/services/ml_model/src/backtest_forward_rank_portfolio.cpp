#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace forward_rank_portfolio {

constexpr std::string_view kCutoff{"2022-10-31"};
constexpr std::array<std::string_view, 11> kSymbols{
    "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};

struct Row {
    std::string date, etf_id, fold_month;
    double actual{}, rank{}, momentum{}, trend{};
};
struct DailyBar { std::string date; double open{}, close{}; };
struct Interval { std::string start, end, fold; std::map<std::string, double> returns; std::map<std::string,double> benchmark_returns; };
struct Metrics {
    double raw_return{}, net_return{}, sharpe{}, sortino{}, cagr{}, max_drawdown{};
    double turnover{}, hit_rate{}, profit_factor{}, total_cost{};
    std::size_t intervals{}, fold_count{};
};
struct CI { double low{}, high{}; };
struct Strategy { std::string name; std::vector<std::map<std::string,double>> weights; };

[[nodiscard]] std::vector<std::string> split_csv(std::string_view line) {
    std::vector<std::string> out; std::string field; bool quoted=false;
    for (std::size_t i=0;i<line.size();++i) {
        const char c=line[i];
        if(c=='"') { if(quoted && i+1<line.size() && line[i+1]=='"'){field.push_back('"');++i;} else quoted=!quoted; }
        else if(c==','&&!quoted){out.push_back(std::move(field));field.clear();} else field.push_back(c);
    }
    if(quoted) throw std::runtime_error{"unterminated CSV quote"}; out.push_back(std::move(field)); return out;
}
[[nodiscard]] std::map<std::string,std::size_t> columns(const std::vector<std::string>& fields) {
    std::map<std::string,std::size_t> out; for(std::size_t i=0;i<fields.size();++i) out.emplace(fields[i],i); return out;
}
[[nodiscard]] std::size_t col(const std::map<std::string,std::size_t>& h,std::string_view name) {
    const auto it=h.find(std::string{name}); if(it==h.end()) throw std::runtime_error{"CSV missing column: "+std::string{name}}; return it->second;
}
[[nodiscard]] std::string date_from_epoch(std::int64_t ts) {
    const auto point=std::chrono::sys_seconds{std::chrono::seconds{ts}};
    const std::chrono::year_month_day d{std::chrono::floor<std::chrono::days>(point)};
    std::ostringstream s; s<<std::setfill('0')<<std::setw(4)<<int(d.year())<<'-'<<std::setw(2)<<unsigned(d.month())<<'-'<<std::setw(2)<<unsigned(d.day()); return s.str();
}
[[nodiscard]] std::vector<Row> load_oos(const std::filesystem::path& path) {
    std::ifstream in{path}; if(!in) throw std::runtime_error{"cannot open OOS ranker CSV: "+path.string()};
    std::string line; if(!std::getline(in,line)) throw std::runtime_error{"OOS ranker CSV is empty"}; const auto h=columns(split_csv(line));
    const auto dc=col(h,"date"), ec=col(h,"etf_id"), rc=col(h,"actual_forward_return"), sc=col(h,"predicted_rank_score"), mc=col(h,"momentum_21"), tc=col(h,"ma20_minus_ma50"), fc=col(h,"fold_month");
    std::vector<Row> rows; std::string prev;
    while(std::getline(in,line)){if(line.empty())continue;const auto f=split_csv(line); if(f.size()!=h.size()) throw std::runtime_error{"malformed OOS CSV row"};
        const std::string date=f.at(dc).substr(0,10); if(date.size()!=10 || f.at(dc).size()<11 || f.at(dc)[10]!='|' || date[4]!='-' || date[7]!='-') throw std::runtime_error{"date must be YYYY-MM-DD|ETF"};
        const std::chrono::year_month_day calendar{std::chrono::year{std::stoi(date.substr(0,4))}/std::chrono::month{static_cast<unsigned>(std::stoi(date.substr(5,2)))}/std::chrono::day{static_cast<unsigned>(std::stoi(date.substr(8,2)))}};
        if(!calendar.ok())throw std::runtime_error{"invalid calendar date in OOS CSV: "+date};
        if(date>kCutoff) continue;
        if(!prev.empty() && f.at(dc)<prev) throw std::runtime_error{"OOS CSV must be chronological"}; prev=f.at(dc);
        Row r{date,f.at(ec),f.at(fc),std::stod(f.at(rc)),std::stod(f.at(sc)),std::stod(f.at(mc)),std::stod(f.at(tc))};
        if(f.at(dc).substr(11)!=r.etf_id) throw std::runtime_error{"date ETF suffix disagrees with etf_id"};
        if(std::ranges::find(kSymbols,r.etf_id)==kSymbols.end())throw std::runtime_error{"OOS row contains ETF outside the configured 11-sector universe: "+r.etf_id};
        if(!std::isfinite(r.actual)||!std::isfinite(r.rank)||!std::isfinite(r.momentum)||!std::isfinite(r.trend)) throw std::runtime_error{"OOS return and ranking signals must be finite"};
        rows.push_back(std::move(r));
    }
    if(rows.empty()) throw std::runtime_error{"no OOS rows"}; return rows;
}
[[nodiscard]] std::map<std::string,std::vector<DailyBar>> load_prices(const std::filesystem::path& dir) {
    std::map<std::string,std::vector<DailyBar>> all;
    for(const auto sym:kSymbols){const auto path=dir/(std::string{sym}+".csv");std::ifstream in{path};if(!in)throw std::runtime_error{"buy-and-hold refused: missing price history "+path.string()};
        std::string line;if(!std::getline(in,line))throw std::runtime_error{"buy-and-hold refused: empty price history "+path.string()};const auto h=columns(split_csv(line));
        const auto sc=col(h,"symbol"),tc=col(h,"timestamp_utc"),oc=col(h,"open"),cc=col(h,"close");auto& bars=all[std::string{sym}];
        while(std::getline(in,line)){if(line.empty())continue;auto f=split_csv(line);if(f.size()!=h.size())throw std::runtime_error{"malformed price CSV: "+path.string()};if(f.at(sc)!=sym)continue;const auto date=date_from_epoch(std::stoll(f.at(tc)));if(date>kCutoff)continue;const double o=std::stod(f.at(oc)),c=std::stod(f.at(cc));if(!(o>0&&c>0&&std::isfinite(o)&&std::isfinite(c)))throw std::runtime_error{"buy-and-hold refused: invalid price in "+path.string()};bars.push_back({date,o,c});}
        std::ranges::sort(bars,{},&DailyBar::date);if(bars.empty())throw std::runtime_error{"buy-and-hold refused: no prices through 2022-10-31 for "+std::string{sym}};
        for(std::size_t i=1;i<bars.size();++i)if(bars[i-1].date==bars[i].date)throw std::runtime_error{"buy-and-hold refused: duplicate daily price date for "+std::string{sym}};
    } return all;
}
[[nodiscard]] std::vector<std::string> sessions(const std::vector<Row>& rows) {
    std::vector<std::string> s;for(const auto&r:rows)if(s.empty()||s.back()!=r.date)s.push_back(r.date);return s;
}
[[nodiscard]] std::vector<Interval> nonoverlap_intervals(const std::vector<Row>& rows, std::size_t horizon) {
    const auto dates=sessions(rows);std::map<std::string,std::map<std::string,Row>> by_date;
    for(const auto&r:rows)if(!by_date[r.date].emplace(r.etf_id,r).second)throw std::runtime_error{"duplicate ETF row for OOS session"};
    if(horizon!=5&&horizon!=20)throw std::invalid_argument{"horizon/rebalance interval must be 5 or 20 sessions"};
    std::vector<Interval> out;for(std::size_t i=0;i+horizon<dates.size();i+=horizon){const auto& d=dates[i];if(d>kCutoff)throw std::runtime_error{"selected signal date exceeds 2022-10-31 development cutoff"};const auto& next=dates[i+horizon];if(next>kCutoff)continue;Interval x{d,next,by_date.at(d).begin()->second.fold_month,{},{}};
        if(by_date.at(d).size()!=kSymbols.size())throw std::runtime_error{"portfolio requires all 11 ETF rows per selected date"};
        for(const auto& [sym,r]:by_date.at(d))x.returns.emplace(sym,r.actual);out.push_back(std::move(x));}
    if(out.empty())throw std::runtime_error{"not enough OOS sessions to form a non-overlapping interval"};return out;
}
[[nodiscard]] std::map<std::string,double> choose(const std::map<std::string,Row>& rows,int mode) {
    std::vector<const Row*> sorted;for(const auto&[_,r]:rows)sorted.push_back(&r);
    const auto score=[mode](const Row* r){return mode==0?r->rank:(mode==1?r->momentum:r->trend);};
    std::ranges::sort(sorted,[&](const Row*a,const Row*b){if(score(a)!=score(b))return score(a)>score(b);return a->etf_id<b->etf_id;});
    std::map<std::string,double>w;for(std::size_t i=0;i<std::min<std::size_t>(3,sorted.size());++i)w[sorted[i]->etf_id]=1.0/3.0;return w;
}
[[nodiscard]] double turnover(const std::map<std::string,double>& a,const std::map<std::string,double>& b) {
    std::set<std::string> syms;for(const auto&[s,_]:a)syms.insert(s);for(const auto&[s,_]:b)syms.insert(s);double t=0;for(const auto&s:syms){const auto ai=a.contains(s)?a.at(s):0.0,bi=b.contains(s)?b.at(s):0.0;t+=std::abs(bi-ai);}return t;
}
[[nodiscard]] double sharpe(const std::vector<double>& r,std::size_t horizon=5);
[[nodiscard]] std::vector<double> block_bootstrap_ci(const std::vector<double>& values,std::uint32_t seed) {
    if(values.empty()) return {NAN,NAN};std::mt19937 rng{seed};std::uniform_int_distribution<std::size_t> pick{0,values.size()-1};std::vector<double> samples;samples.reserve(2000);
    constexpr std::size_t block=3;for(int b=0;b<2000;++b){std::vector<double>x;x.reserve(values.size());while(x.size()<values.size()){auto start=pick(rng);for(std::size_t j=0;j<block&&x.size()<values.size();++j)x.push_back(values[(start+j)%values.size()]);}samples.push_back(std::accumulate(x.begin(),x.end(),0.0)/double(x.size()));}
    std::ranges::sort(samples);return {samples[49],samples[1949]};
}
[[nodiscard]] std::vector<double> block_bootstrap_sharpe_ci(const std::vector<double>& values,std::uint32_t seed,std::size_t horizon) {
    if(values.empty())return {NAN,NAN};std::mt19937 rng{seed};std::uniform_int_distribution<std::size_t> pick{0,values.size()-1};std::vector<double> samples;samples.reserve(2000);
    constexpr std::size_t block=3;for(int b=0;b<2000;++b){std::vector<double>x;x.reserve(values.size());while(x.size()<values.size()){auto start=pick(rng);for(std::size_t j=0;j<block&&x.size()<values.size();++j)x.push_back(values[(start+j)%values.size()]);}samples.push_back(sharpe(x,horizon));}
    std::ranges::sort(samples);return {samples[49],samples[1949]};
}
[[nodiscard]] double sharpe(const std::vector<double>& r,std::size_t horizon) {if(r.size()<2)return NAN;const double m=std::accumulate(r.begin(),r.end(),0.0)/double(r.size());double v=0;for(double x:r)v+=(x-m)*(x-m);v/=double(r.size()-1);return v<=0?NAN:m/std::sqrt(v)*std::sqrt(252.0/double(horizon));}
[[nodiscard]] Metrics evaluate(const std::vector<Interval>& intervals,const Strategy& strategy,std::size_t horizon,double cost_bps=5.0) {
    Metrics m;m.intervals=intervals.size();std::set<std::string> folds;std::map<std::string,double> prev;double equity=1,peak=1,down=0,pos=0,gain=0,loss=0;std::vector<double> net;std::vector<double> raw_returns,costs;
    for(std::size_t i=0;i<intervals.size();++i){const auto&w=strategy.weights[i];const double t=turnover(prev,w);
        double rr=0;const auto& returns=strategy.name=="buy_and_hold_11"?intervals[i].benchmark_returns:intervals[i].returns;for(const auto&[s,weight]:w){const auto it=returns.find(s);if(it==returns.end())throw std::runtime_error{"portfolio return missing selected ETF"};rr+=weight*it->second;}
        raw_returns.push_back(rr);costs.push_back(t*cost_bps/10000.0);m.turnover+=t;folds.insert(intervals[i].fold);prev=w;
    }
    const double liquidation=turnover(prev,{})*cost_bps/10000.0;m.turnover+=turnover(prev,{});costs.back()+=liquidation;
    double raw_equity=1;for(std::size_t i=0;i<raw_returns.size();++i)raw_equity*=1+raw_returns[i];
    for(std::size_t i=0;i<raw_returns.size();++i){const double nr=raw_returns[i]-costs[i];m.total_cost+=costs[i];net.push_back(nr);if(nr>0){++pos;gain+=nr;}else if(nr<0)loss-=nr;equity*=1+nr;if(!std::isfinite(equity)||equity<=0)throw std::runtime_error{"portfolio equity became nonpositive or nonfinite"};peak=std::max(peak,equity);down=std::max(down,(peak-equity)/peak);}
    m.raw_return=raw_equity-1;m.net_return=equity-1;m.sharpe=sharpe(net,horizon);double downside=0;std::size_t dn=0;const double mean=std::accumulate(net.begin(),net.end(),0.0)/double(net.size());for(double x:net)if(x<0){downside+=x*x;++dn;}m.sortino=dn?mean/std::sqrt(downside/double(dn))*std::sqrt(252.0/double(horizon)):NAN;m.cagr=std::pow(equity,252.0/(double(horizon)*double(net.size())))-1;m.max_drawdown=down;m.hit_rate=double(pos)/double(net.size());m.profit_factor=loss>0?gain/loss:(gain>0?INFINITY:NAN);m.fold_count=folds.size();return m;
}
[[nodiscard]] std::vector<std::map<std::string,double>> make_weights(const std::vector<Row>& rows,const std::vector<Interval>& intervals,int mode) {
    std::map<std::string,std::map<std::string,Row>> by;for(const auto&r:rows)by[r.date][r.etf_id]=r;std::vector<std::map<std::string,double>> out;for(const auto&i:intervals){if(mode==3){std::map<std::string,double>w;for(const auto sym:kSymbols)w[std::string{sym}]=1.0/11.0;out.push_back(std::move(w));}else out.push_back(choose(by.at(i.start),mode));}return out;
}
[[nodiscard]] std::vector<Interval> add_buy_hold(const std::vector<Interval>& intervals,const std::map<std::string,std::vector<DailyBar>>& prices) {
    auto out=intervals;for(auto& x:out){for(const auto sym:kSymbols){const auto& bars=prices.at(std::string{sym});const auto start=std::ranges::find(bars,x.start,&DailyBar::date);if(start==bars.end())throw std::runtime_error{"buy-and-hold refused: signal date absent from common price history: "+x.start+" "+std::string{sym}};
            const auto entry=std::ranges::find_if(start,bars.end(),[&](const DailyBar&b){return b.date>x.start;});
            const auto end=std::ranges::find(bars,x.end,&DailyBar::date);
            if(entry==bars.end()||end==bars.end()||entry->date>x.end)throw std::runtime_error{"buy-and-hold refused: price history does not cover open-to-close interval from next session through "+x.end};
            // All portfolios use the label's executable window: next-session open through horizon close.
            x.benchmark_returns[std::string{sym}]=end->close/entry->open-1.0;}}
    return out;
}
void run_cli(const std::filesystem::path& oos,const std::filesystem::path& price_dir,const std::filesystem::path& output,std::size_t horizon) {
    auto rows=load_oos(oos);auto intervals=nonoverlap_intervals(rows,horizon);const auto prices=load_prices(price_dir);auto full=add_buy_hold(intervals,prices);
    std::vector<Strategy> strategies;for(const auto& [name,mode]:std::array<std::pair<std::string,int>,4>{{{"ranker_top3",0},{"equal_weight_11",3},{"momentum_top3",1},{"ma_trend_top3",2}}})strategies.push_back({name,make_weights(rows,intervals,mode)});
    Strategy bh{"buy_and_hold_11",std::vector<std::map<std::string,double>>(intervals.size())};for(auto&w:bh.weights)for(const auto s:kSymbols)w[std::string{s}]=1.0/11.0;strategies.push_back(bh);
    std::ofstream out{output};if(!out)throw std::runtime_error{"cannot write backtest report"};out<<"strategy,horizon_sessions,intervals,fold_count,raw_return,net_return,total_cost,net_sharpe,net_sortino,cagr,max_drawdown,turnover,hit_rate,profit_factor,sharpe_ci_low,sharpe_ci_high,excess_vs_equal_weight_ci_low,excess_vs_equal_weight_ci_high\n"<<std::setprecision(12);
    auto return_path=output;return_path+=".returns.csv";std::ofstream ret{return_path};if(!ret)throw std::runtime_error{"cannot write interval return series"};ret<<"strategy,signal_date,interval_end,fold_month,raw_return,turnover,cost,net_return\n"<<std::setprecision(12);
    const auto equal_r=make_weights(rows,intervals,3);std::vector<double> equal_returns;for(std::size_t i=0;i<intervals.size();++i){double r=0;for(const auto&[s,w]:equal_r[i])r+=w*full[i].returns.at(s);equal_returns.push_back(r-turnover(i?equal_r[i-1]:std::map<std::string,double>{},equal_r[i])*0.0005);}equal_returns.back()-=turnover(equal_r.back(),{})*0.0005;
    for(const auto&s:strategies){const auto m=evaluate(full,s,horizon);std::vector<double> net;for(std::size_t i=0;i<intervals.size();++i){double r=0;const auto& returns=s.name=="buy_and_hold_11"?full[i].benchmark_returns:full[i].returns;for(const auto&[sym,w]:s.weights[i])r+=w*returns.at(sym);double t=turnover(i?s.weights[i-1]:std::map<std::string,double>{},s.weights[i]);double cost=t*0.0005;if(i+1==intervals.size())cost+=turnover(s.weights[i],{})*0.0005;net.push_back(r-cost);ret<<s.name<<','<<full[i].start<<','<<full[i].end<<','<<full[i].fold<<','<<r<<','<<(t+(i+1==intervals.size()?turnover(s.weights[i],{}):0.0))<<','<<cost<<','<<r-cost<<'\n';}const auto sci=block_bootstrap_sharpe_ci(net,4122026U,horizon);std::vector<double> excess;for(std::size_t i=0;i<net.size();++i)excess.push_back(net[i]-equal_returns[i]);const auto eci=block_bootstrap_ci(excess,4122027U);
        out<<s.name<<','<<horizon<<','<<m.intervals<<','<<m.fold_count<<','<<m.raw_return<<','<<m.net_return<<','<<m.total_cost<<','<<m.sharpe<<','<<m.sortino<<','<<m.cagr<<','<<m.max_drawdown<<','<<m.turnover<<','<<m.hit_rate<<','<<m.profit_factor<<','<<sci[0]<<','<<sci[1]<<','<<eci[0]<<','<<eci[1]<<'\n';}
}
} // namespace forward_rank_portfolio

#ifndef ARRAKIS_FORWARD_RANK_PORTFOLIO_NO_MAIN
int main(int argc,char**argv){try{if(argc!=5){std::cerr<<"Usage: arrakis-backtest-forward-rank-portfolio <oos.csv> <prices-dir> <report.csv> <horizon:5|20>\n";return 2;}const auto horizon=static_cast<std::size_t>(std::stoull(argv[4]));if(horizon!=5&&horizon!=20)throw std::invalid_argument{"horizon/rebalance interval must be 5 or 20"};forward_rank_portfolio::run_cli(argv[1],argv[2],argv[3],horizon);std::cout<<"Wrote development-only, cutoff-checked (<=2022-10-31) report for "<<horizon<<"-session intervals: "<<argv[3]<<'\n';return 0;}catch(const std::exception&e){std::cerr<<"arrakis-backtest-forward-rank-portfolio: "<<e.what()<<'\n';return 1;}}
#endif
