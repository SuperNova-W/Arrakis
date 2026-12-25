#include "arrakis/model/feature_library.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace arrakis::model::features {
namespace {
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
const std::vector<int> kHorizons{1,2,3,5,10,21,63,126,252};
double mean(const std::vector<double>& x, std::size_t a, std::size_t b) {
    if (b < a || b-a+1 < 1) return kNan;
    double s=0; for(std::size_t j=a;j<=b;++j) s+=x[j]; return s/static_cast<double>(b-a+1);
}
double sd(const std::vector<double>& x, std::size_t a, std::size_t b) {
    if (b <= a) return kNan;
    const double m = mean(x, a, b);
    double s = 0;
    for(std::size_t j=a;j<=b;++j) s+=(x[j]-m)*(x[j]-m);
    return std::sqrt(s/static_cast<double>(b-a));
}
double safe_div(double a,double b) { return std::abs(b)>1e-15 ? a/b : kNan; }
void add(std::vector<NamedValue>& o, std::string n, double v, std::string f) { o.push_back({std::move(n),v,std::move(f)}); }
}

const std::vector<std::pair<std::string,std::string>>& schema() {
    static const auto s=[] {
        std::vector<std::pair<std::string,std::string>> v;
        auto put=[&](std::string n,std::string f){v.emplace_back(std::move(n),std::move(f));};
        for(int h:kHorizons) put("return_"+std::to_string(h),"price_momentum");
        for(auto n:{"reversal_1d","momentum_accel_5_21","dist_ma20","dist_ma50","dist_ma200","ma20_ma50_spread","ma50_ma200_spread","dist_52w_high","dist_52w_low","drawdown_252","gap_open_prev_close","intraday_range","candle_body","upper_shadow","lower_shadow"}) put(n,"price_momentum");
        for(int h:{5,10,21,63}) put("realized_vol_"+std::to_string(h),"volatility");
        for(auto n:{"parkinson_21","garman_klass_21","vol_of_vol_21","vol_ratio_5_63","atr_14","downside_semivar_21","skew_21","kurtosis_21"}) put(n,"volatility");
        for(auto n:{"volume_z_21","relative_volume_21","dollar_volume","amihud_21","obv_slope_21","price_volume_corr_21"}) put(n,"volume_liquidity");
        for(auto n:{"sentiment_momentum_5","sentiment_surprise_21","sentiment_dispersion","news_volume_shock_21","decay_sentiment_h1","decay_sentiment_h3","decay_sentiment_h7","holdings_sentiment","news_novelty","sentiment_x_volatility","has_news"}) put(n,"news");
        for(int i=0;i<8;++i) put("embedding_"+std::to_string(i),"news_embedding");
        for(auto n:{"day_of_week","month","turn_of_month","calendar_month_end_5","options_expiry_week"}) put(n,"calendar");
        for(auto sym:{"SPY","QQQ","IWM","TLT","HYG","GLD","USO"}) { put(std::string(sym)+"_ret_1","context_regime");put(std::string(sym)+"_ret_21","context_regime");put(std::string(sym)+"_vol_21","context_regime"); }
        for(auto n:{"risk_on_hyg_tlt","risk_on_iwm_spy","vix_level","vix_change","yield_10y_2y","yield_10y_3m","credit_spread","dollar_change","oil_change","trend_regime","volatility_regime","risk_on_regime"}) put(n,"context_regime");
        for(auto n:{"sector_equal_weight_ret_1","sector_momentum_rank","sector_news_rank","sector_return_dispersion","beta_spy_63","corr_spy_63","idiosyncratic_ret_1"}) put(n,"relative_cross_sectional");
        return v;
    }(); return s;
}

std::string schema_hash() {
    std::uint64_t h=14695981039346656037ULL;
    auto feed=[&](std::string_view x){for(char raw:x){const auto c=static_cast<unsigned char>(raw);h^=c;h*=1099511628211ULL;} h^=0xffU;h*=1099511628211ULL;};
    feed(kSchemaVersion); for(const auto& [n,f]:schema()){feed(n);feed(f);}
    std::ostringstream out; out<<std::hex<<std::setfill('0')<<std::setw(16)<<h; return out.str();
}

double release_lagged_value(const std::map<std::string,double>& observations,
                            const std::string& prediction_date, int lag_days) {
    using namespace std::chrono;
    if (lag_days < 0) throw std::invalid_argument("release lag cannot be negative");
    auto parse=[](const std::string& s) {
        if(s.size()!=10) throw std::invalid_argument("date must use YYYY-MM-DD");
        const int y=std::stoi(s.substr(0,4)); const unsigned m=static_cast<unsigned>(std::stoi(s.substr(5,2)));
        const unsigned d=static_cast<unsigned>(std::stoi(s.substr(8,2)));
        return sys_days{year{y}/month{m}/day{d}};
    };
    const auto cutoff=parse(prediction_date)-days{lag_days};
    auto it=observations.upper_bound(prediction_date);
    while(it!=observations.begin()) { --it; if(parse(it->first)<=cutoff) return it->second; }
    return kNan;
}

std::vector<NamedValue> calculate(const std::vector<Bar>& b,std::size_t i,const News& news) {
    if(i>=b.size()) throw std::out_of_range("feature index outside bars");
    std::vector<double> r(b.size()),lr(b.size()),obv(b.size()),closes;closes.reserve(i+1);for(std::size_t j=0;j<=i;++j)closes.push_back(b[j].close);
    for(std::size_t j=1;j<=i;++j){r[j]=b[j].close/b[j-1].close-1.0;lr[j]=std::log(b[j].close/b[j-1].close); obv[j]=obv[j-1]+(b[j].close>b[j-1].close?b[j].volume:(b[j].close<b[j-1].close?-b[j].volume:0.0));}
    std::vector<NamedValue> o; o.reserve(schema().size());
    auto window_start=[&](int h){return i>=static_cast<std::size_t>(h)?i-static_cast<std::size_t>(h):i+1;};
    for(int h:kHorizons) add(o,"return_"+std::to_string(h),i>=static_cast<std::size_t>(h)?b[i].close/b[i-static_cast<std::size_t>(h)].close-1.0:kNan,"price_momentum");
    auto ma=[&](std::size_t n){return i+1>=n?mean(closes,i+1-n,i):kNan;};
    const double m20=ma(20),m50=ma(50),m200=ma(200);
    double high = kNan, low = kNan, peak = kNan;
    if (i >= 252) {
        const auto first = i - 252;
        high = b[first].high;
        low = b[first].low;
        peak = b[first].close;
        for (auto j = first + 1; j <= i; ++j) {
            high = std::max(high, b[j].high);
            low = std::min(low, b[j].low);
            peak = std::max(peak, b[j].close);
        }
    }
    add(o,"reversal_1d",-r[i],"price_momentum"); add(o,"momentum_accel_5_21",(i>=21?b[i].close/b[i-5].close-1.0:kNan)-(i>=42?b[i-5].close/b[i-26].close-1.0:kNan),"price_momentum");
    add(o,"dist_ma20",safe_div(b[i].close,m20)-1,"price_momentum");add(o,"dist_ma50",safe_div(b[i].close,m50)-1,"price_momentum");add(o,"dist_ma200",safe_div(b[i].close,m200)-1,"price_momentum");add(o,"ma20_ma50_spread",safe_div(m20,m50)-1,"price_momentum");add(o,"ma50_ma200_spread",safe_div(m50,m200)-1,"price_momentum");
    add(o,"dist_52w_high",safe_div(b[i].close,high)-1,"price_momentum");add(o,"dist_52w_low",safe_div(b[i].close,low)-1,"price_momentum");add(o,"drawdown_252",safe_div(b[i].close,peak)-1,"price_momentum");
    const double range=b[i].high-b[i].low;add(o,"gap_open_prev_close",i?b[i].open/b[i-1].close-1:kNan,"price_momentum");add(o,"intraday_range",safe_div(range,b[i].close),"price_momentum");add(o,"candle_body",safe_div(b[i].close-b[i].open,range),"price_momentum");add(o,"upper_shadow",safe_div(b[i].high-std::max(b[i].open,b[i].close),range),"price_momentum");add(o,"lower_shadow",safe_div(std::min(b[i].open,b[i].close)-b[i].low,range),"price_momentum");
    for(int h:{5,10,21,63}){auto a=window_start(h);add(o,"realized_vol_"+std::to_string(h),a<i?sd(lr,a+1,i)*std::sqrt(252.0):kNan,"volatility");}
    double pk=0,gk=0;std::vector<double> v21;const auto v0=window_start(21);for(std::size_t j=v0;j<=i;++j){const auto& x=b[j];if(x.low>0&&x.high>=x.low){pk+=std::pow(std::log(x.high/x.low),2)/(4*std::log(2.0));gk+=0.5*std::pow(std::log(x.high/x.low),2)-(2*std::log(2.0)-1)*std::pow(std::log(x.close/x.open),2);}if(j>0)v21.push_back(lr[j]);}
    add(o,"parkinson_21",std::sqrt(pk/std::max(1.0,static_cast<double>(i-v0+1))*252),"volatility");add(o,"garman_klass_21",std::sqrt(std::max(0.0,gk/std::max(1.0,static_cast<double>(i-v0+1))*252)),"volatility");
    const double vs=sd(lr,window_start(21)+((window_start(21)==0)?1:0),i); add(o,"vol_of_vol_21",vs,"volatility");add(o,"vol_ratio_5_63",safe_div(sd(lr,window_start(5)+1,i),sd(lr,window_start(63)+1,i)),"volatility");
    double tr=0,down=0;const auto a14=window_start(14);for(std::size_t j=a14;j<=i;++j){double prev=j?b[j-1].close:b[j].close;tr+=std::max({b[j].high-b[j].low,std::abs(b[j].high-prev),std::abs(b[j].low-prev)});if(j&&r[j]<0)down+=r[j]*r[j];}add(o,"atr_14",tr/static_cast<double>(i-a14+1),"volatility");add(o,"downside_semivar_21",down/21.0,"volatility");
    double skew=kNan,kurt=kNan;if(v21.size()>2){double m=0;for(double x:v21)m+=x;m/=static_cast<double>(v21.size());double s2=0,s3=0,s4=0;for(double x:v21){double d=x-m;s2+=d*d;s3+=d*d*d;s4+=d*d*d*d;}const double n=static_cast<double>(v21.size());s2/=n;s3/=n;s4/=n;skew=s2>0?s3/std::pow(s2,1.5):kNan;kurt=s2>0?s4/(s2*s2)-3:kNan;}add(o,"skew_21",skew,"volatility");add(o,"kurtosis_21",kurt,"volatility");
    std::vector<double> vols,amih;for(std::size_t j=window_start(21);j<=i;++j){vols.push_back(b[j].volume);if(j)amih.push_back(std::abs(r[j])/std::max(1.0,b[j].close*b[j].volume));}double vm=0,vsq=0;for(double x:vols){vm+=x;vsq+=x*x;}vm/=std::max(1.0,static_cast<double>(vols.size()));vsq=std::sqrt(std::max(0.0,vsq/std::max(1.0,static_cast<double>(vols.size()))-vm*vm));add(o,"volume_z_21",safe_div(b[i].volume-vm,vsq),"volume_liquidity");add(o,"relative_volume_21",safe_div(b[i].volume,vm),"volume_liquidity");add(o,"dollar_volume",b[i].close*b[i].volume,"volume_liquidity");add(o,"amihud_21",amih.empty()?kNan:mean(amih,0,amih.size()-1),"volume_liquidity");
    add(o, "obv_slope_21", i >= 21 ? obv[i] - obv[i - 21] : kNan, "volume_liquidity");
    double pxm=0,vlm=0,pv=0,px2=0,vl2=0;std::size_t corr_n=0;for(std::size_t j=window_start(21)+1;j<=i;++j){double x=lr[j],y=std::log(std::max(1.0,b[j].volume)/std::max(1.0,b[j-1].volume));pxm+=x;vlm+=y;pv+=x*y;px2+=x*x;vl2+=y*y;++corr_n;}double corr=kNan;if(corr_n>1){double n=static_cast<double>(corr_n),cov=pv-pxm*vlm/n,varx=px2-pxm*pxm/n,vary=vl2-vlm*vlm/n;corr=safe_div(cov,std::sqrt(varx*vary));}add(o,"price_volume_corr_21",corr,"volume_liquidity");
    const double ns=news.available&&std::isfinite(news.sentiment)?news.sentiment:kNan;add(o,"sentiment_momentum_5",ns,"news");add(o,"sentiment_surprise_21",ns,"news");add(o,"sentiment_dispersion",news.available?news.sentiment_stddev:kNan,"news");add(o,"news_volume_shock_21",news.available?news.article_count:kNan,"news");for(int h:{1,3,7})add(o,"decay_sentiment_h"+std::to_string(h),ns,"news");add(o,"holdings_sentiment",news.available?news.holding_sentiment:kNan,"news");add(o,"news_novelty",news.available?news.novelty:kNan,"news");add(o,"sentiment_x_volatility",news.available?ns*sd(lr,window_start(21)+1,i):kNan,"news");add(o,"has_news",news.available?1.0:0.0,"news");for(int k=0;k<8;++k)add(o,"embedding_"+std::to_string(k),news.available?news.embedding[k]:kNan,"news_embedding");
    const int day=std::stoi(b[i].date.substr(8,2)),month=std::stoi(b[i].date.substr(5,2)),year=std::stoi(b[i].date.substr(0,4));using namespace std::chrono;const year_month_day ymd{std::chrono::year{year},std::chrono::month{static_cast<unsigned int>(month)},std::chrono::day{static_cast<unsigned int>(day)}};const auto weekday_value=weekday{sys_days{ymd}}.c_encoding();add(o,"day_of_week",static_cast<double>(weekday_value),"calendar");add(o,"month",month,"calendar");add(o,"turn_of_month",day<=3||day>=28?1:0,"calendar");add(o,"calendar_month_end_5",day>=26?1:0,"calendar");add(o,"options_expiry_week",day>=15&&day<=21?1:0,"calendar");
    for(auto sym:{"SPY","QQQ","IWM","TLT","HYG","GLD","USO"}){add(o,std::string(sym)+"_ret_1",kNan,"context_regime");add(o,std::string(sym)+"_ret_21",kNan,"context_regime");add(o,std::string(sym)+"_vol_21",kNan,"context_regime");}
    for(auto n:{"risk_on_hyg_tlt","risk_on_iwm_spy","vix_level","vix_change","yield_10y_2y","yield_10y_3m","credit_spread","dollar_change","oil_change","trend_regime","volatility_regime","risk_on_regime"})add(o,n,kNan,"context_regime");
    for(auto n:{"sector_equal_weight_ret_1","sector_momentum_rank","sector_news_rank","sector_return_dispersion","beta_spy_63","corr_spy_63","idiosyncratic_ret_1"})add(o,n,kNan,"relative_cross_sectional");
    if (o.size() != schema().size())
        throw std::logic_error("feature schema/value count mismatch");
    return o;
}
} // namespace arrakis::model::features
