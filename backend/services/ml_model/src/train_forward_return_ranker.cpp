#include <xgboost/c_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace forward_ranker {

constexpr std::size_t kSymbolsPerSession = 11;
constexpr std::size_t kValidationMonths = 6;

[[nodiscard]] const std::vector<std::string>& market_feature_allowlist() {
    static const std::vector<std::string> names{
        "return_1", "return_2", "return_3", "return_5", "return_10", "return_21", "return_63",
        "return_126", "return_252", "reversal_1d", "momentum_accel_5_21", "dist_ma20", "dist_ma50",
        "dist_ma200", "ma20_ma50_spread", "ma50_ma200_spread", "dist_52w_high", "dist_52w_low",
        "drawdown_252", "gap_open_prev_close", "intraday_range", "candle_body", "upper_shadow",
        "lower_shadow", "realized_vol_5", "realized_vol_10", "realized_vol_21", "realized_vol_63",
        "parkinson_21", "garman_klass_21", "vol_of_vol_21", "vol_ratio_5_63", "atr_14",
        "downside_semivar_21", "skew_21", "kurtosis_21", "volume_z_21", "relative_volume_21",
        "dollar_volume", "amihud_21", "obv_slope_21", "price_volume_corr_21", "day_of_week", "month",
        "turn_of_month", "calendar_month_end_5", "options_expiry_week", "SPY_ret_1", "SPY_ret_21",
        "SPY_vol_21", "QQQ_ret_1", "QQQ_ret_21", "QQQ_vol_21", "IWM_ret_1", "IWM_ret_21",
        "IWM_vol_21", "TLT_ret_1", "TLT_ret_21", "TLT_vol_21", "HYG_ret_1", "HYG_ret_21",
        "HYG_vol_21", "GLD_ret_1", "GLD_ret_21", "GLD_vol_21", "USO_ret_1", "USO_ret_21",
        "USO_vol_21", "risk_on_hyg_tlt", "risk_on_iwm_spy", "vix_level", "vix_change",
        "trend_regime", "volatility_regime", "risk_on_regime", "sector_equal_weight_ret_1",
        "sector_momentum_rank", "sector_return_dispersion", "beta_spy_63", "corr_spy_63", "idiosyncratic_ret_1"
    };
    return names;
}

[[nodiscard]] std::uint64_t feature_order_hash(const std::vector<std::string>& names) {
    // FNV-1a over UTF-8 names with NUL separators, stable across platforms.
    std::uint64_t hash = 14695981039346656037ULL;
    for (const auto& name : names) {
        for (const char raw_byte : name) {
            hash ^= static_cast<unsigned char>(raw_byte);
            hash *= 1099511628211ULL;
        }
        hash ^= 0U; hash *= 1099511628211ULL;
    }
    return hash;
}

[[nodiscard]] std::vector<std::string> csv_record(std::istream& input) {
    std::vector<std::string> fields; std::string field; bool quoted = false; char c = 0;
    while (input.get(c)) {
        if (c == '"') { if (quoted && input.peek() == '"') { input.get(c); field.push_back(c); } else quoted = !quoted; }
        else if (c == ',' && !quoted) { fields.push_back(field); field.clear(); }
        else if ((c == '\n' || c == '\r') && !quoted) { if (c == '\r' && input.peek() == '\n') input.get(c); fields.push_back(field); return fields; }
        else field.push_back(c);
    }
    if (quoted) throw std::runtime_error{"CSV ended inside quoted field"};
    if (!field.empty() || !fields.empty()) fields.push_back(field);
    return fields;
}

[[nodiscard]] std::size_t column(const std::vector<std::string>& header, std::string_view name) {
    const auto it = std::ranges::find(header, name);
    if (it == header.end()) throw std::runtime_error{"Missing CSV column: " + std::string{name}};
    return static_cast<std::size_t>(std::distance(header.begin(), it));
}

struct Dataset {
    std::vector<std::string> dates, etfs, months, feature_names;
    std::vector<float> returns, target_ranks, momentum_21, ma20_minus_ma50, features;
    [[nodiscard]] std::size_t rows() const { return dates.size(); }
    [[nodiscard]] std::size_t cols() const { return feature_names.size(); }
};

[[nodiscard]] std::string month_of(std::string_view key) {
    if (key.size() < 10 || key[4] != '-' || key[7] != '-') throw std::runtime_error{"Expected YYYY-MM-DD|ETF date key"};
    return std::string{key.substr(0, 7)};
}
[[nodiscard]] std::string etf_of(std::string_view key) {
    const auto split = key.find('|');
    if (split == std::string_view::npos || split + 1 >= key.size()) throw std::runtime_error{"Date key lacks ETF ID"};
    return std::string{key.substr(split + 1)};
}

[[nodiscard]] Dataset load_dataset(const std::filesystem::path& path) {
    std::ifstream input{path}; if (!input) throw std::runtime_error{"Cannot open input CSV"};
    const auto header = csv_record(input);
    const auto date_col = column(header, "date"), return_col = column(header, "target_forward_return"), rank_col = column(header, "target_rank");
    const auto sector_col = column(header, "sector_id"); static_cast<void>(sector_col);
    Dataset data; std::vector<std::size_t> features;
    const auto optional_column = [&](std::string_view name) {
        const auto found = std::ranges::find(header, name);
        return found == header.end() ? header.size() : static_cast<std::size_t>(std::distance(header.begin(), found));
    };
    const auto momentum_col = optional_column("return_21");
    const auto ma20_col = optional_column("dist_ma20");
    const auto ma50_col = optional_column("dist_ma50");
    const auto parse_feature_value = [](const std::string& value) {
        if (value.empty() || value == "nan" || value == "NaN" || value == "NA") {
            return std::numeric_limits<float>::quiet_NaN();
        }
        const auto parsed = std::stof(value);
        if (std::isinf(parsed)) throw std::runtime_error{"Infinite feature value"};
        return parsed;
    };
    for (const auto& allowed : market_feature_allowlist()) {
        const auto found = std::ranges::find(header, allowed);
        if (found != header.end()) { data.feature_names.push_back(allowed); features.push_back(static_cast<std::size_t>(std::distance(header.begin(), found))); }
    }
    if (features.empty()) throw std::runtime_error{"No allowlisted market/context features found; news and uncertain-timestamp columns are excluded"};
    std::string prior;
    while (true) {
        const auto fields = csv_record(input); if (fields.empty()) break;
        if (fields.size() != header.size()) throw std::runtime_error{"Malformed input CSV row"};
        const auto month = month_of(fields[date_col]);
        // The candidate's development data ends in 2022. Do not parse targets/features from later rows.
        if (month > "2022-12") break;
        if (!prior.empty() && fields[date_col] < prior) throw std::runtime_error{"Input must be chronological and sorted by date and ETF"};
        prior = fields[date_col];
        const auto target_return = std::stof(fields[return_col]);
        const auto target_rank = std::stof(fields[rank_col]);
        if (!std::isfinite(target_return) || !std::isfinite(target_rank) || target_rank < 0.0F) {
            throw std::runtime_error{"Target return/rank must be finite and rank must be nonnegative"};
        }
        data.dates.push_back(fields[date_col]); data.etfs.push_back(etf_of(fields[date_col])); data.months.push_back(month);
        data.returns.push_back(target_return); data.target_ranks.push_back(target_rank);
        data.momentum_21.push_back(momentum_col == header.size() ? std::numeric_limits<float>::quiet_NaN() : parse_feature_value(fields[momentum_col]));
        if (ma20_col == header.size() || ma50_col == header.size()) {
            data.ma20_minus_ma50.push_back(std::numeric_limits<float>::quiet_NaN());
        } else {
            const auto ma20 = parse_feature_value(fields[ma20_col]);
            const auto ma50 = parse_feature_value(fields[ma50_col]);
            data.ma20_minus_ma50.push_back(std::isfinite(ma20) && std::isfinite(ma50)
                ? ma20 - ma50 : std::numeric_limits<float>::quiet_NaN());
        }
        for (const auto idx : features) {
            data.features.push_back(parse_feature_value(fields[idx]));
        }
    }
    if (data.rows() == 0) throw std::runtime_error{"No development rows through 2022-12"};
    return data;
}

struct Range { std::string key; std::size_t begin{}, end{}; };
[[nodiscard]] std::vector<Range> sessions(const Dataset& d) {
    std::vector<Range> result;
    for (std::size_t i = 0; i < d.rows(); ++i) {
        const auto key = d.dates[i].substr(0, 10);
        if (result.empty() || result.back().key != key) result.push_back({key, i, i + 1}); else result.back().end = i + 1;
    }
    for (const auto& s : result) {
        if (s.end - s.begin != kSymbolsPerSession) throw std::runtime_error{"Every date must have exactly 11 ETF rows: " + s.key};
        std::unordered_set<std::string> unique;
        for (std::size_t i = s.begin; i < s.end; ++i) unique.insert(d.etfs[i]);
        if (unique.size() != kSymbolsPerSession) throw std::runtime_error{"Duplicate ETF in 11-row date: " + s.key};
    }
    return result;
}
[[nodiscard]] std::vector<Range> months(const Dataset& d) {
    std::vector<Range> result;
    for (std::size_t i = 0; i < d.rows(); ++i) {
        if (result.empty() || result.back().key != d.months[i]) result.push_back({d.months[i], i, i + 1}); else result.back().end = i + 1;
    }
    return result;
}
[[nodiscard]] int month_ordinal(std::string_view month) {
    return std::stoi(std::string{month.substr(0, 4)}) * 12 + std::stoi(std::string{month.substr(5, 2)});
}

struct FoldRanges { std::string month; Range train, validation, test; };
[[nodiscard]] std::vector<FoldRanges> build_folds(const Dataset& d, std::string_view first, std::string_view last, std::size_t purge_sessions) {
    if (first.size() != 7 || last.size() != 7 || first > last || last > "2022-12") throw std::invalid_argument{"Test months must be ordered YYYY-MM values no later than 2022-12"};
    if (purge_sessions == 0) throw std::invalid_argument{"Purge sessions must be positive"};
    const auto ms = months(d); const auto ss = sessions(d); std::vector<FoldRanges> result;
    for (std::size_t t = 0; t < ms.size(); ++t) {
        if (ms[t].key < first || ms[t].key > last) continue;
        if (t < kValidationMonths) throw std::runtime_error{"A test month needs six preceding validation months"};
        const auto& vmonth = ms[t - kValidationMonths];
        if (month_ordinal(ms[t].key) - month_ordinal(vmonth.key) != static_cast<int>(kValidationMonths)) {
            throw std::runtime_error{"Validation history must contain six consecutive calendar months"};
        }
        // Validation spans exactly the six months preceding test, train expands from dataset start.
        const auto test = ms[t];
        std::size_t validation_begin = vmonth.begin;
        std::size_t validation_end = test.begin;
        std::size_t train_end = validation_begin;
        auto session_index = [&](std::size_t row) {
            return static_cast<std::size_t>(std::distance(ss.begin(), std::ranges::find_if(ss, [row](const Range& r){ return r.begin == row; })));
        };
        const auto v_session = session_index(validation_begin);
        const auto t_session = session_index(test.begin);
        if (v_session < purge_sessions || t_session < purge_sessions) throw std::runtime_error{"Purge exceeds available sessions"};
        train_end = ss[v_session - purge_sessions].begin;
        validation_end = ss[t_session - purge_sessions].begin;
        if (train_end == 0 || validation_end <= validation_begin || test.end <= test.begin) throw std::runtime_error{"Purging produced empty fold slice"};
        result.push_back({ms[t].key, {"train", 0, train_end}, {"validation", validation_begin, validation_end}, test});
    }
    if (result.empty()) throw std::runtime_error{"No test months selected"};
    return result;
}

[[nodiscard]] double average_rank_correlation(const Dataset& d, const Range& r, const std::vector<float>& scores) {
    if (scores.size() != r.end - r.begin) throw std::runtime_error{"Score count mismatch"};
    double total = 0.0; std::size_t groups = 0;
    for (std::size_t b = 0; b < scores.size();) {
        std::size_t e = b + 1; const auto key = d.dates[r.begin + b].substr(0, 10);
        while (e < scores.size() && d.dates[r.begin + e].substr(0, 10) == key) ++e;
        auto ranks = [](const std::vector<double>& values) {
            std::vector<std::size_t> order(values.size()); std::iota(order.begin(), order.end(), 0U);
            std::ranges::sort(order, [&](auto a, auto b){ return values[a] < values[b]; });
            std::vector<double> out(values.size());
            for (std::size_t i = 0; i < order.size();) { auto j=i+1; while(j<order.size() && values[order[j]] == values[order[i]]) ++j; const double rank=(static_cast<double>(i+1)+static_cast<double>(j))/2.0; for(auto k=i;k<j;++k) out[order[k]]=rank; i=j; }
            return out;
        };
        std::vector<double> a, y; for (std::size_t i=b;i<e;++i) { a.push_back(scores[i]); y.push_back(d.returns[r.begin+i]); }
        const auto ra = ranks(a), ry = ranks(y); const auto ma=std::accumulate(ra.begin(),ra.end(),0.0)/static_cast<double>(ra.size()); const auto my=std::accumulate(ry.begin(),ry.end(),0.0)/static_cast<double>(ry.size());
        double cov=0, va=0, vy=0; for(std::size_t i=0;i<ra.size();++i){const auto x=ra[i]-ma,z=ry[i]-my;cov+=x*z;va+=x*x;vy+=z*z;} if(va>0 && vy>0) total += cov/std::sqrt(va*vy); ++groups; b=e;
    }
    return groups == 0 ? std::numeric_limits<double>::quiet_NaN() : total/static_cast<double>(groups);
}

struct DMatrix {
    DMatrixHandle h{};
    DMatrix(const Dataset& d, const Range& r, bool ranking) {
        const auto offset=r.begin*d.cols(); const auto n=r.end-r.begin;
        check(XGDMatrixCreateFromMat(d.features.data()+static_cast<std::ptrdiff_t>(offset), static_cast<bst_ulong>(n), static_cast<bst_ulong>(d.cols()), std::numeric_limits<float>::quiet_NaN(), &h), "DMatrix create");
        std::vector<float> labels(d.target_ranks.begin()+static_cast<std::ptrdiff_t>(r.begin), d.target_ranks.begin()+static_cast<std::ptrdiff_t>(r.end));
        check(XGDMatrixSetFloatInfo(h,"label",labels.data(),static_cast<bst_ulong>(labels.size())),"label set");
        if (ranking) { std::vector<unsigned> groups; for(std::size_t i=r.begin;i<r.end;){const auto day=d.dates[i].substr(0,10); std::size_t j=i+1;while(j<r.end && d.dates[j].substr(0,10)==day)++j;groups.push_back(static_cast<unsigned>(j-i));i=j;} check(XGDMatrixSetUIntInfo(h,"group",groups.data(),static_cast<bst_ulong>(groups.size())),"group set"); }
    }
    ~DMatrix(){ if(h) static_cast<void>(XGDMatrixFree(h)); } DMatrix(const DMatrix&)=delete; DMatrix& operator=(const DMatrix&)=delete;
    static void check(int rc, std::string_view op){if(rc!=0)throw std::runtime_error{std::string{op}+": "+XGBGetLastError()};}
};
void check(int rc, std::string_view op){DMatrix::check(rc,op);}

struct Booster {
    BoosterHandle h{}; explicit Booster(const std::vector<DMatrixHandle>& mats){check(XGBoosterCreate(mats.data(),static_cast<bst_ulong>(mats.size()),&h),"booster create");}
    ~Booster(){if(h)static_cast<void>(XGBoosterFree(h));}
    void param(std::string_view k,std::string_view v){std::string a{k},b{v};check(XGBoosterSetParam(h,a.c_str(),b.c_str()),"set parameter");}
    void save(const std::filesystem::path& p){check(XGBoosterSaveModel(h,p.string().c_str()),"save checkpoint");}
    void load(const std::filesystem::path& p){check(XGBoosterLoadModel(h,p.string().c_str()),"load checkpoint");}
    std::vector<float> predict(DMatrixHandle m){constexpr char cfg[]="{\"type\":0,\"training\":false,\"iteration_begin\":0,\"iteration_end\":0,\"strict_shape\":true}"; const bst_ulong* shape=nullptr;bst_ulong dim=0;const float* out=nullptr;check(XGBoosterPredictFromDMatrix(h,m,cfg,&shape,&dim,&out),"predict");if(!shape||!out||dim==0)throw std::runtime_error{"Invalid rank scores"};std::size_t n=1;for(bst_ulong i=0;i<dim;++i)n*=static_cast<std::size_t>(shape[i]);return {out,out+n};}
};

struct Metric { double ic{}, top1{}, top1_excess{}, top3{}, top3_excess{}, top3_positive_rate{}, equal_weight{}; std::size_t top3_positive_count{}, days{}; };
[[nodiscard]] Metric metrics(const Dataset& d,const Range& r,const std::vector<float>& scores){
    if (scores.size() != r.end - r.begin) throw std::runtime_error{"Metric score count mismatch"};
    Metric m; double ic_sum=0, top1=0, top1_excess=0, top3=0, excess=0, hit=0, ew=0; std::size_t days=0;
    for(std::size_t b=0;b<scores.size();){std::size_t e=b+1;const auto key=d.dates[r.begin+b].substr(0,10);while(e<scores.size()&&d.dates[r.begin+e].substr(0,10)==key)++e;
        std::vector<std::size_t> ix(e-b);std::iota(ix.begin(),ix.end(),b);std::ranges::sort(ix,[&](auto x,auto y){return scores[x]>scores[y];});
        double day=0;for(std::size_t i=b;i<e;++i)day+=d.returns[r.begin+i];day/=static_cast<double>(e-b);ew+=day;const auto best_return=d.returns[r.begin+ix[0]];top1+=best_return;top1_excess+=best_return-day;double top=0;std::size_t pos=0;for(std::size_t k=0;k<std::min<std::size_t>(3,ix.size());++k){const auto ret=d.returns[r.begin+ix[k]];top+=ret;if(ret>0)++pos;}top/=static_cast<double>(std::min<std::size_t>(3,ix.size()));top3+=top;excess+=top-day;hit+=static_cast<double>(pos);m.top3_positive_count+=pos;ic_sum+=average_rank_correlation(d,{"day",r.begin+b,r.begin+e},std::vector<float>(scores.begin()+static_cast<std::ptrdiff_t>(b),scores.begin()+static_cast<std::ptrdiff_t>(e)));++days;b=e;}
    if(days){m.ic=ic_sum/static_cast<double>(days);m.top1=top1/static_cast<double>(days);m.top1_excess=top1_excess/static_cast<double>(days);m.top3=top3/static_cast<double>(days);m.top3_excess=excess/static_cast<double>(days);m.top3_positive_rate=hit/(3.0*static_cast<double>(days));m.equal_weight=ew/static_cast<double>(days);m.days=days;}return m;
}

struct CI { double low{}, high{}; };
[[nodiscard]] bool validation_improves(double validation_metric, double best_metric) noexcept {
    return std::isfinite(validation_metric) && validation_metric > best_metric + 1.0e-12;
}
[[nodiscard]] CI bootstrap(const std::vector<double>& values,std::uint32_t seed=4122026U){
    if(values.empty())return {NAN,NAN}; std::mt19937 rng{seed};std::uniform_int_distribution<std::size_t> pick{0,values.size()-1};std::vector<double> means;means.reserve(10000);
    for(int b=0;b<10000;++b){double sum=0;for(std::size_t i=0;i<values.size();++i)sum+=values[pick(rng)];means.push_back(sum/static_cast<double>(values.size()));}
    std::ranges::sort(means);return {means[249],means[9749]};
}

} // namespace forward_ranker

#ifndef ARRAKIS_FORWARD_RANKER_NO_MAIN
int main(int argc,char** argv){
    using namespace forward_ranker;
    try {
        if(argc!=8){std::cout<<"Usage: arrakis-train-forward-return-ranker <input.csv> <output.json> <checkpoint-dir> <test-start-month> <test-end-month> <horizon-sessions> <purge-sessions>\n";return 2;}
        const auto horizon=static_cast<std::size_t>(std::stoull(argv[6]));const auto purge=static_cast<std::size_t>(std::stoull(argv[7]));if(horizon==0||purge<horizon)throw std::invalid_argument{"purge-sessions must be >= horizon-sessions and both must be positive"};
        auto data=load_dataset(argv[1]);static_cast<void>(sessions(data));auto folds=build_folds(data,argv[4],argv[5],purge);
        const std::filesystem::path checkpoints{argv[3]};std::filesystem::create_directories(checkpoints);
        std::vector<double> ics, top1_excess_values, excess, momentum_ics, momentum_excess, ma_ics, ma_excess;
        std::ofstream pred{std::string{argv[2]}+".oos_predictions.csv"};
        if(!pred)throw std::runtime_error{"Cannot write prediction output"};
        pred<<"date,etf_id,actual_forward_return,target_rank,predicted_rank_score,momentum_21,ma20_minus_ma50,fold_month\n"<<std::setprecision(9);
        std::vector<Metric> fold_metrics;std::size_t total_test_rows=0;
        std::vector<Metric> momentum_fold_metrics, ma_fold_metrics;
        for(const auto& f:folds){DMatrix train{data,f.train,true},val{data,f.validation,true};Booster model{{train.h,val.h}};model.param("objective","rank:pairwise");model.param("eval_metric","ndcg@3");model.param("eta","0.03");model.param("max_depth","3");model.param("min_child_weight","10");model.param("subsample","0.8");model.param("colsample_bytree","0.8");model.param("lambda","10");model.param("tree_method","hist");model.param("seed","42");model.param("nthread","2");
            double best=-std::numeric_limits<double>::infinity();int best_iter=0,stale=0;const auto ck=checkpoints/("forward_ranker_"+f.month+".json");
            for(int iter=0;iter<400;++iter){check(XGBoosterUpdateOneIter(model.h,iter,train.h),"update ranker");auto score=model.predict(val.h);const auto ic=average_rank_correlation(data,f.validation,score);if(validation_improves(ic,best)){best=ic;best_iter=iter+1;stale=0;model.save(ck);}else if(++stale>=30)break;}
            if(best_iter==0)throw std::runtime_error{"Validation selection produced no checkpoint"};model.load(ck);std::error_code ec;std::filesystem::remove(ck,ec);
            DMatrix test{data,f.test,true};
            const auto score=model.predict(test.h);
            const auto met=metrics(data,f.test,score);
            std::vector<float> momentum(data.momentum_21.begin()+static_cast<std::ptrdiff_t>(f.test.begin),data.momentum_21.begin()+static_cast<std::ptrdiff_t>(f.test.end));
            std::vector<float> ma(data.ma20_minus_ma50.begin()+static_cast<std::ptrdiff_t>(f.test.begin),data.ma20_minus_ma50.begin()+static_cast<std::ptrdiff_t>(f.test.end));
            if(std::ranges::any_of(momentum,[](float value){return !std::isfinite(value);}) ||
               std::ranges::any_of(ma,[](float value){return !std::isfinite(value);})) {
                throw std::runtime_error{"Momentum or moving-average baseline is missing in an OOS row"};
            }
            const auto momentum_metric=metrics(data,f.test,momentum);
            const auto ma_metric=metrics(data,f.test,ma);
            ics.push_back(met.ic);top1_excess_values.push_back(met.top1_excess);excess.push_back(met.top3_excess);
            momentum_ics.push_back(momentum_metric.ic);momentum_excess.push_back(momentum_metric.top3_excess);
            ma_ics.push_back(ma_metric.ic);ma_excess.push_back(ma_metric.top3_excess);
            fold_metrics.push_back(met);momentum_fold_metrics.push_back(momentum_metric);ma_fold_metrics.push_back(ma_metric);
            total_test_rows+=score.size();
            for(std::size_t i=0;i<score.size();++i){const auto row=f.test.begin+i;pred<<data.dates[row]<<','<<data.etfs[row]<<','<<data.returns[row]<<','<<data.target_ranks[row]<<','<<score[i]<<','<<momentum[i]<<','<<ma[i]<<','<<f.month<<'\n';}
        }
        const auto ic_ci=bootstrap(ics),top1_ci=bootstrap(top1_excess_values,4122027U),ex_ci=bootstrap(excess,4122028U);
        const auto momentum_ic_ci=bootstrap(momentum_ics,4122029U),momentum_excess_ci=bootstrap(momentum_excess,4122030U);
        const auto ma_ic_ci=bootstrap(ma_ics,4122031U),ma_excess_ci=bootstrap(ma_excess,4122032U);
        std::ofstream report{argv[2]};if(!report)throw std::runtime_error{"Cannot write report"};report<<std::fixed<<std::setprecision(6);
        report<<"{\n  \"candidate\": \"market/context-only forward-return ranker\",\n  \"objective\": \"rank:pairwise\",\n  \"probabilities\": \"unavailable for ranking objective\",\n  \"development_cutoff\": \"2022-10\",\n  \"horizon_sessions\": "<<horizon<<",\n  \"purge_sessions\": "<<purge<<",\n  \"validation_window_months\": 6,\n  \"nthread\": 2,\n  \"feature_policy\": \"fixed market/context allowlist; news, timestamp-uncertain, sector_id and target columns excluded\",\n  \"feature_order_hash_fnv1a64\": \""<<std::hex<<feature_order_hash(data.feature_names)<<std::dec<<"\",\n  \"features\": [";
        for(std::size_t i=0;i<data.feature_names.size();++i)report<<(i?",":"")<<'"'<<data.feature_names[i]<<'"';report<<"],\n  \"fold_count\": "<<folds.size()<<",\n  \"test_row_count\": "<<total_test_rows<<",\n  \"mean_fold_rank_ic\": "<<std::accumulate(ics.begin(),ics.end(),0.0)/static_cast<double>(ics.size())<<",\n  \"rank_ic_fold_bootstrap_95_ci\": ["<<ic_ci.low<<','<<ic_ci.high<<"],\n  \"mean_fold_top1_excess_return\": "<<std::accumulate(top1_excess_values.begin(),top1_excess_values.end(),0.0)/static_cast<double>(top1_excess_values.size())<<",\n  \"top1_excess_fold_bootstrap_95_ci\": ["<<top1_ci.low<<','<<top1_ci.high<<"],\n  \"mean_fold_top3_excess_return\": "<<std::accumulate(excess.begin(),excess.end(),0.0)/static_cast<double>(excess.size())<<",\n  \"top3_excess_fold_bootstrap_95_ci\": ["<<ex_ci.low<<','<<ex_ci.high<<"],\n  \"bootstrap\": {\"replicates\":10000,\"seeds\":[4122026,4122027,4122028],\"unit\":\"fold; multiplicity across candidate/model selection is not adjusted\"},\n  \"fold_metrics\": [\n";
        for(std::size_t i=0;i<folds.size();++i){
            const auto&m=fold_metrics[i];const auto&mom=momentum_fold_metrics[i];const auto&ma=ma_fold_metrics[i];const auto&f=folds[i];
            report<<"    {\"month\":\""<<f.month<<"\",\"train_start\":\""<<data.dates[f.train.begin].substr(0,10)
                  <<"\",\"train_end\":\""<<data.dates[f.train.end-1].substr(0,10)<<"\",\"train_rows\":"<<(f.train.end-f.train.begin)
                  <<",\"validation_start\":\""<<data.dates[f.validation.begin].substr(0,10)<<"\",\"validation_end\":\""
                  <<data.dates[f.validation.end-1].substr(0,10)<<"\",\"validation_rows\":"<<(f.validation.end-f.validation.begin)
                  <<",\"test_start\":\""<<data.dates[f.test.begin].substr(0,10)<<"\",\"test_end\":\""
                  <<data.dates[f.test.end-1].substr(0,10)<<"\",\"test_rows\":"<<(f.test.end-f.test.begin)
                  <<",\"rank_ic\":"<<m.ic<<",\"top1_realized_return\":"<<m.top1<<",\"top1_excess_vs_equal_weight\":"<<m.top1_excess
                  <<",\"top3_realized_return\":"<<m.top3<<",\"top3_excess_vs_equal_weight\":"<<m.top3_excess
                  <<",\"momentum_rank_ic\":"<<mom.ic<<",\"momentum_top3_excess_vs_equal_weight\":"<<mom.top3_excess
                  <<",\"moving_average_rank_ic\":"<<ma.ic<<",\"moving_average_top3_excess_vs_equal_weight\":"<<ma.top3_excess
                  <<",\"top3_positive_count\":"<<m.top3_positive_count<<",\"top3_positive_fraction\":"<<m.top3_positive_rate
                  <<",\"equal_weight_return\":"<<m.equal_weight<<",\"sessions\":"<<m.days<<"}"
                  <<(i+1==folds.size()?"\n":",\n");
        }
        report<<"  ],\n  \"baselines\": {\"momentum_21\": {\"mean_rank_ic\":"<<std::accumulate(momentum_ics.begin(),momentum_ics.end(),0.0)/static_cast<double>(momentum_ics.size())<<",\"rank_ic_fold_bootstrap_95_ci\":["<<momentum_ic_ci.low<<','<<momentum_ic_ci.high<<"],\"mean_top3_excess_vs_equal_weight\":"<<std::accumulate(momentum_excess.begin(),momentum_excess.end(),0.0)/static_cast<double>(momentum_excess.size())<<",\"top3_excess_fold_bootstrap_95_ci\":["<<momentum_excess_ci.low<<','<<momentum_excess_ci.high<<"]},\"moving_average_20_50\": {\"mean_rank_ic\":"<<std::accumulate(ma_ics.begin(),ma_ics.end(),0.0)/static_cast<double>(ma_ics.size())<<",\"rank_ic_fold_bootstrap_95_ci\":["<<ma_ic_ci.low<<','<<ma_ic_ci.high<<"],\"mean_top3_excess_vs_equal_weight\":"<<std::accumulate(ma_excess.begin(),ma_excess.end(),0.0)/static_cast<double>(ma_excess.size())<<",\"top3_excess_fold_bootstrap_95_ci\":["<<ma_excess_ci.low<<','<<ma_excess_ci.high<<"]}},\n  \"pairwise_auc\": \"skipped: target_rank is ordinal, not binary\"\n}\n";
        std::cout<<"Completed "<<folds.size()<<" chronological folds; OOS rows="<<total_test_rows<<"\n";return 0;
    }catch(const std::exception&e){std::cerr<<"arrakis-train-forward-return-ranker: "<<e.what()<<'\n';return 1;}
}
#endif
