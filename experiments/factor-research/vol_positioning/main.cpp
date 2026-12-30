#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Values = std::map<std::string, double>;
using Row = std::vector<std::string>;

static std::vector<std::string> split(const std::string& s, char d = ',') {
  std::vector<std::string> out; std::string x; bool quoted = false;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '"') { if (quoted && i + 1 < s.size() && s[i + 1] == '"') { x += c; ++i; } else quoted = !quoted; }
    else if (c == d && !quoted) { out.push_back(x); x.clear(); }
    else x += c;
  }
  out.push_back(x); return out;
}
static double number(const std::string& s) { try { size_t n; double x=std::stod(s,&n); return n==s.size()&&std::isfinite(x)?x:NAN; } catch (...) { return NAN; } }
static std::string fmt(double x) { if (!std::isfinite(x)) return ""; std::ostringstream o; o<<std::setprecision(10)<<x; return o.str(); }
static std::map<std::string,double> csv_map(const fs::path& p) {
  std::map<std::string,double> m; std::ifstream f(p); std::string l; std::getline(f,l);
  while (std::getline(f,l)) { auto a=split(l); if(a.size()>1) { double x=number(a[1]); if(std::isfinite(x))m[a[0]]=x; } } return m;
}
static double percentile(const std::vector<double>& v, size_t i, size_t w) {
  if(i+1<w || !std::isfinite(v[i])) return NAN; size_t n=0,k=0;
  for(size_t j=i+1-w;j<=i;++j) if(std::isfinite(v[j])) { ++n; if(v[j]<=v[i])++k; }
  return n>=w*0.8?double(k)/double(n):NAN;
}
static double lag_value(const std::vector<double>& v,size_t i,size_t lag,size_t tolerance=3) {
  if(i<lag)return NAN; size_t target=i-lag, lo=target>tolerance?target-tolerance:0;
  for(size_t j=target+1;j>lo;--j) if(std::isfinite(v[j-1])) return v[j-1]; return NAN;
}
static double change5(const std::vector<double>& v,size_t i) {
  if(!std::isfinite(v[i]))return NAN; double old=lag_value(v,i,5); return std::isfinite(old)&&old!=0?v[i]/old-1:NAN;
}
static std::string iso(long long t) { std::time_t z=static_cast<time_t>(t); std::tm* p=std::gmtime(&z); char b[16]; std::strftime(b,sizeof b,"%Y-%m-%d",p); return b; }
static double date_price(const std::map<std::string,double>& prices,const std::string& date) { auto it=prices.find(date);return it==prices.end()?NAN:it->second; }
static double realized_variance(const std::vector<double>& returns,size_t i) { if(i<20)return NAN;double sum=0;int n=0;for(size_t k=i+1;k>i-20;--k)if(std::isfinite(returns[k-1])){sum+=returns[k-1]*returns[k-1];++n;}return n>=18?sum/n*252:NAN; }
static double window_sd(const std::vector<double>& v,size_t i,size_t w) { size_t lo=i+1>w?i+1-w:0;double mean=0;size_t n=0;for(size_t j=lo;j<=i;++j)if(std::isfinite(v[j])){mean+=v[j];++n;}if(n<2)return NAN;mean/=double(n);double sum=0;for(size_t j=lo;j<=i;++j)if(std::isfinite(v[j]))sum+=(v[j]-mean)*(v[j]-mean);return std::sqrt(sum/double(n-1)); }
static double window_z(const std::vector<double>&v,size_t i,size_t w){if(!std::isfinite(v[i]))return NAN;size_t lo=i+1>w?i+1-w:0;double mean=0;size_t n=0;for(size_t j=lo;j<=i;++j)if(std::isfinite(v[j])){mean+=v[j];++n;}double sd=window_sd(v,i,w);return n&&sd>0?(v[i]-mean/double(n))/sd:NAN;}
struct Cot { std::string date, code, group; double value=NAN; };
static std::vector<Cot> read_cot(const fs::path& path) {
  std::vector<Cot> out; std::ifstream f(path); std::string l; if(!std::getline(f,l))return out;
  auto h=split(l); auto idx=[&](const std::string& key){for(size_t i=0;i<h.size();++i)if(h[i]==key)return i;return h.size();};
  size_t di=idx("report_date"),ci=idx("market_code"),gi=idx("trader_class"),li=idx("longs"),si=idx("shorts"),oi=idx("open_interest");
  if(std::max({di,ci,gi,li,si,oi})>=h.size())return out;
  while(std::getline(f,l)){auto a=split(l);if(a.size()<=oi)continue;double longs=number(a[li]),shorts=number(a[si]),open=number(a[oi]);if(open>0&&std::isfinite(longs)&&std::isfinite(shorts))out.push_back({a[di],a[ci],a[gi],(longs-shorts)/open});}
  return out;
}
static std::string safe_date(const std::string& report) {
  // Normal weeks publish Friday 15:30 ET. Holiday weeks are delayed to the following
  // Monday (Tuesday when Monday is the observed federal holiday). Conservative shutdown gates.
  if(report >= "2018-12-22" && report <= "2019-01-25") return "2019-03-04";
  static const std::map<std::string,std::string> catchup={
    {"2025-09-30","2025-11-19"},{"2025-10-07","2025-11-21"},{"2025-10-14","2025-11-25"},
    {"2025-10-21","2025-12-02"},{"2025-10-28","2025-12-05"},{"2025-11-04","2025-12-09"},
    {"2025-11-10","2025-12-12"},{"2025-11-18","2025-12-16"},{"2025-11-25","2025-12-19"},
    {"2025-12-02","2025-12-23"},{"2025-12-09","2025-12-30"},{"2025-12-16","2026-01-06"},
    {"2025-12-23","2026-01-09"},{"2025-12-30","2026-01-13"},{"2026-01-06","2026-01-16"},
    {"2026-01-13","2026-01-20"},{"2026-01-20","2026-01-23"}};
  if(auto it=catchup.find(report);it!=catchup.end()) return it->second;
  if(report >= "2025-10-01" && report < "2025-11-18") return "2025-12-09";
  auto y=std::stoi(report.substr(0,4)),m=std::stoi(report.substr(5,2)),d=std::stoi(report.substr(8,2));
  std::tm tm{};tm.tm_year=y-1900;tm.tm_mon=m-1;tm.tm_mday=d+3;std::mktime(&tm);char b[16];std::strftime(b,sizeof b,"%Y-%m-%d",&tm);
  static const std::set<std::string> holidays={
    "2015-01-19","2015-02-16","2015-05-25","2015-07-03","2015-09-07","2015-11-26","2015-12-25",
    "2016-01-18","2016-02-15","2016-05-30","2016-07-04","2016-09-05","2016-11-24","2016-12-26",
    "2017-01-16","2017-02-20","2017-05-29","2017-07-04","2017-09-04","2017-11-23","2017-12-25",
    "2018-01-15","2018-02-19","2018-05-28","2018-06-19","2018-07-04","2018-09-03","2018-11-22","2018-12-25",
    "2019-01-21","2019-02-18","2019-05-27","2019-07-04","2019-09-02","2019-11-28","2019-12-25",
    "2020-01-20","2020-02-17","2020-05-25","2020-07-03","2020-09-07","2020-11-26","2020-12-25",
    "2021-01-18","2021-02-15","2021-05-31","2021-07-05","2021-09-06","2021-11-25","2021-12-24",
    "2022-01-17","2022-02-21","2022-05-30","2022-06-20","2022-07-04","2022-09-05","2022-11-24","2022-12-26",
    "2023-01-16","2023-02-20","2023-05-29","2023-06-19","2023-07-04","2023-09-04","2023-11-23","2023-12-25",
    "2024-01-15","2024-02-19","2024-05-27","2024-06-19","2024-07-04","2024-09-02","2024-11-28","2024-12-25",
    "2025-01-20","2025-02-17","2025-05-26","2025-06-19","2025-07-04","2025-09-01","2025-11-27",
    "2026-01-19","2026-02-16","2026-05-25","2026-06-19","2026-07-03","2026-09-07","2026-11-26","2026-12-25"};
  std::string friday=b;
  // A holiday anywhere in the report week delays publication to the following Monday.
  std::tm report_tm{};report_tm.tm_year=y-1900;report_tm.tm_mon=m-1;report_tm.tm_mday=d;std::mktime(&report_tm);
  auto monday=report_tm; monday.tm_mday-=((monday.tm_wday+6)%7);std::mktime(&monday);char mb[16];std::strftime(mb,sizeof mb,"%Y-%m-%d",&monday);
  bool week_holiday=false; for(int k=0;k<5;++k){auto q=monday;q.tm_mday+=k;std::mktime(&q);char qb[16];std::strftime(qb,sizeof qb,"%Y-%m-%d",&q);if(holidays.count(qb))week_holiday=true;}
  if(week_holiday){monday.tm_mday+=7;std::mktime(&monday);char next_monday[16];std::strftime(next_monday,sizeof next_monday,"%Y-%m-%d",&monday);if(holidays.count(next_monday))monday.tm_mday+=1;std::mktime(&monday);char result[16];std::strftime(result,sizeof result,"%Y-%m-%d",&monday);return result;}
  return friday;
}
static bool selftest() {
  std::vector<double> a{1,2,3,4}; if(percentile(a,3,4)!=1.0)return false;
  std::vector<double> miss{10,NAN,NAN,NAN,14,16}; if(lag_value(miss,5,5)!=10 || std::abs(change5(miss,5)-.6)>1e-12)return false;
  // Date-keyed join: XLC begins in 2018; no positional values can appear in 2016–17.
  std::map<std::string,double> xlc{{"2018-06-19",49.0},{"2018-06-20",50.0}};
  if(std::isfinite(date_price(xlc,"2016-08-01")) || date_price(xlc,"2018-06-20")!=50.0)return false;
  if(safe_date("2019-01-08")!="2019-03-04" || safe_date("2025-10-07")!="2025-11-21"){std::cerr<<"shutdown release self-test failed\n";return false;}
  if(safe_date("2020-02-04")!="2020-02-07" || safe_date("2020-06-30")!="2020-07-06"){std::cerr<<"holiday release self-test failed: "<<safe_date("2020-02-04")<<" "<<safe_date("2020-06-30")<<"\n";return false;}
  if(std::abs(realized_variance(std::vector<double>(21,.01),20)-.0252)>1e-12){std::cerr<<"variance self-test failed\n";return false;}
  return true;
}
int main(int argc,char**argv) {
  if(argc==2&&std::string(argv[1])=="--self-test")return selftest()?0:1;
  if(argc!=3){std::cerr<<"usage: factor_builder REPO_ROOT DATA_DIR\n";return 2;}
  fs::path root=argv[1],data=argv[2],raw=data/"raw";
  const std::vector<std::string> syms={"XLC","XLY","XLP","XLE","XLF","XLV","XLI","XLB","XLRE","XLK","XLU","SPY","QQQ","IWM","TLT","HYG","GLD","USO"};
  const std::vector<std::string> ids={"VIXCLS","VXVCLS","VXNCLS","RVXCLS","OVXCLS","GVZCLS"};
  const std::vector<std::string> cotgroups={"spx","nasdaq","russell","tnote","tbond","vix","crude","gold"};
  std::map<std::string,std::map<std::string,double>> fred; for(const auto&id:ids)fred[id]=csv_map(raw/(id+".csv"));
  std::vector<std::string> dates; std::ifstream sf(root/"backend/data/history/SPY.csv"); std::string l; std::getline(sf,l);
  while(std::getline(sf,l)){auto a=split(l);if(a.size()>1)dates.push_back(iso(std::stoll(a[1])));} if(dates.empty())return 3;
  std::map<std::string,std::map<std::string,double>> prices;
  for(const auto&s:syms){std::ifstream f(root/"backend/data/history"/(s+".csv"));std::getline(f,l);while(std::getline(f,l)){auto a=split(l);if(a.size()>5)prices[s][iso(std::stoll(a[1]))]=number(a[5]);}}
  std::map<std::string,std::vector<double>> v;for(const auto&id:ids)for(const auto&d:dates){auto it=fred[id].find(d);v[id].push_back(it==fred[id].end()?NAN:it->second);}
  std::map<std::string,std::vector<Cot>> cot;
  for(const auto&g:cotgroups)cot[g]=read_cot(raw/(g=="crude"||g=="gold"?"cot_disagg.csv":"cot_tff.csv"));
  std::map<std::string,std::map<std::string,std::array<double,5>>> cot_features;
  std::map<std::string,std::map<std::string,std::array<double,5>>> cot_asset_features;
  for(const auto&g:cotgroups){const std::string code=g=="spx"?"13874A":g=="nasdaq"?"20974+":g=="russell"?"239742":g=="tnote"?"043602":g=="tbond"?"020601":g=="vix"?"1170E1":g=="crude"?"06765A":"088691";auto compute=[&](const std::string&trader){std::vector<std::pair<std::string,double>> pub;for(const auto&c:cot[g])if(c.code==code&&c.group==trader)pub.emplace_back(safe_date(c.date),c.value);std::sort(pub.begin(),pub.end());std::map<std::string,std::array<double,5>> result;for(const auto&d:dates){size_t n=0;while(n<pub.size()&&pub[n].first<=d)++n;double cur=n?pub[n-1].second:NAN,old1=n>=2?pub[n-2].second:NAN,old4=n>=5?pub[n-5].second:NAN,p=NAN;if(n>=156){size_t rank=0;for(size_t z=n-156;z<n;++z)if(pub[z].second<=cur)++rank;p=double(rank)/156.0;}double c1=std::isfinite(cur)&&std::isfinite(old1)?cur-old1:NAN,c4=std::isfinite(cur)&&std::isfinite(old4)?cur-old4:NAN,crowd=std::isfinite(p)&&std::isfinite(cur)?(p-.5)*2+cur:NAN;result[d]={cur,p,c1,c4,crowd};}return result;};cot_features[g]=compute((g=="crude"||g=="gold")?"managed_money":"leveraged_funds");if(g!="crude"&&g!="gold")cot_asset_features[g]=compute("asset_managers");}
  std::map<std::string,std::vector<double>> realized,vrp_series;
  for(const auto&s:syms){std::vector<double> returns(dates.size(),NAN);for(size_t j=1;j<dates.size();++j){double a=date_price(prices[s],dates[j]),b=date_price(prices[s],dates[j-1]);if(std::isfinite(a)&&std::isfinite(b)&&a>0&&b>0)returns[j]=std::log(a/b);}
    realized[s].assign(dates.size(),NAN);for(size_t j=0;j<dates.size();++j)realized[s][j]=realized_variance(returns,j);
    vrp_series[s].assign(dates.size(),NAN);for(size_t j=0;j<dates.size();++j){double iv=(s=="QQQ"||s=="XLK")?v["VXNCLS"][j]:(s=="IWM"?v["RVXCLS"][j]:(s=="GLD"?v["GVZCLS"][j]:((s=="USO"||s=="XLE")?v["OVXCLS"][j]:v["VIXCLS"][j])));if(s!="TLT"&&s!="HYG"&&std::isfinite(iv)&&std::isfinite(realized[s][j]))vrp_series[s][j]=std::pow(iv/100,2)-realized[s][j];}}
  std::vector<std::string> cols={"vix_p252","vix_chg1","vix_chg5","vix3m_p252","vix3m_chg5","vix_curve_ratio","vix_inversion","vix_inversion_days","vix_slope_chg5","vxn_vix_spread","rvx_vix_spread","vxn_vix_z63","rvx_vix_z63","ovx_p252","gvz_p252","vix_volvol21","vix_volvol63","vrp","vrp_p252","vrp_chg5","iv_rv_ratio","iv_p252","iv_chg5"};
  for(const auto&g:cotgroups)for(const auto&s:{"net_oi","p156","chg1","chg4","crowding"})cols.push_back("cot_"+g+"_"+s);
  for(const auto&g:cotgroups)if(g!="crude"&&g!="gold")for(const auto&s:{"net_oi","p156","chg1","chg4","crowding"})cols.push_back("cot_"+g+"_asset_"+s);
  std::vector<double> slope(dates.size(),NAN),vxn_spread(dates.size(),NAN),rvx_spread(dates.size(),NAN),vix_change(dates.size(),NAN);for(size_t i=0;i<dates.size();++i){if(std::isfinite(v["VIXCLS"][i])&&std::isfinite(v["VXVCLS"][i]))slope[i]=v["VIXCLS"][i]-v["VXVCLS"][i];if(std::isfinite(v["VXNCLS"][i])&&std::isfinite(v["VIXCLS"][i]))vxn_spread[i]=v["VXNCLS"][i]-v["VIXCLS"][i];if(std::isfinite(v["RVXCLS"][i])&&std::isfinite(v["VIXCLS"][i]))rvx_spread[i]=v["RVXCLS"][i]-v["VIXCLS"][i];if(i&&std::isfinite(v["VIXCLS"][i])&&std::isfinite(v["VIXCLS"][i-1]))vix_change[i]=v["VIXCLS"][i]-v["VIXCLS"][i-1];}
  std::map<std::string,std::map<std::string,Row>> panel; for(size_t i=0;i<dates.size();++i){const auto&d=dates[i];double vix=v["VIXCLS"][i],v3=v["VXVCLS"][i],vxn=v["VXNCLS"][i],rvx=v["RVXCLS"][i],ovx=v["OVXCLS"][i],gvz=v["GVZCLS"][i];
    double slope_old=lag_value(slope,i,5),ch21=window_sd(vix_change,i,21),ch63=window_sd(vix_change,i,63);
    std::vector<double> m={percentile(v["VIXCLS"],i,252),i&&std::isfinite(vix)&&std::isfinite(v["VIXCLS"][i-1])?vix/v["VIXCLS"][i-1]-1:NAN,change5(v["VIXCLS"] ,i),percentile(v["VXVCLS"],i,252),change5(v["VXVCLS"],i),std::isfinite(vix)&&v3?vix/v3:NAN,std::isfinite(vix)&&std::isfinite(v3)?double(vix>v3):NAN,NAN,std::isfinite(slope[i])&&std::isfinite(slope_old)?slope[i]-slope_old:NAN,vxn_spread[i],rvx_spread[i],window_z(vxn_spread,i,63),window_z(rvx_spread,i,63),percentile(v["OVXCLS"],i,252),percentile(v["GVZCLS"],i,252),ch21,ch63};
    double inv=0;for(size_t j=i+1;j>0&&j>i-252;--j){size_t k=j-1;if(std::isfinite(v["VIXCLS"][k])&&std::isfinite(v["VXVCLS"][k])&&v["VIXCLS"][k]>v["VXVCLS"][k])++inv;else break;}m[7]=inv;
    Row market={d,"*"};for(double q:m)market.push_back(fmt(q));for(size_t k=17;k<cols.size();++k)market.push_back("");panel["*"][d]=market;
    for(const auto&s:syms){auto pit=prices[s].find(d);if(pit==prices[s].end())continue;double implied=(s=="QQQ"||s=="XLK")?vxn:(s=="IWM"?rvx:(s=="GLD"?gvz:((s=="USO"||s=="XLE")?ovx:vix)));
      double rvar=realized[s][i],vrp=vrp_series[s][i];const auto& ivseries=(s=="QQQ"||s=="XLK")?v["VXNCLS"]:(s=="IWM"?v["RVXCLS"]:(s=="GLD"?v["GVZCLS"]:((s=="USO"||s=="XLE")?v["OVXCLS"]:v["VIXCLS"])));
      std::vector<double> extra={vrp,percentile(vrp_series[s],i,252),change5(vrp_series[s],i),std::isfinite(implied)&&std::isfinite(rvar)&&rvar>0?std::pow(implied/100,2)/rvar:NAN,percentile(ivseries,i,252),change5(ivseries,i)}; Row row={d,s};for(size_t q=0;q<m.size();++q)row.push_back("");for(double q:extra)row.push_back(fmt(q));
      for(const auto&g:cotgroups){auto feat=cot_features[g][d];double cur=feat[0],p=feat[1],c1=feat[2],c4=feat[3],crowd=feat[4];
        bool mapped=(g=="spx"&&(s=="SPY"||s=="XLC"||s=="XLY"||s=="XLP"||s=="XLE"||s=="XLF"||s=="XLV"||s=="XLI"||s=="XLB"||s=="XLRE"||s=="XLU"))||(g=="nasdaq"&&(s=="QQQ"||s=="XLK"))||(g=="russell"&&s=="IWM")||((g=="tnote"||g=="tbond")&&(s=="TLT"||s=="XLU"||s=="XLRE"))||(g=="crude"&&(s=="USO"||s=="XLE"))||(g=="gold"&&s=="GLD")||(g=="vix");
        row.push_back(mapped?fmt(cur):"");row.push_back(mapped?fmt(p):"");row.push_back(mapped?fmt(c1):"");row.push_back(mapped?fmt(c4):"");row.push_back(mapped?fmt(crowd):"");}
      for(const auto&g:cotgroups)if(g!="crude"&&g!="gold"){auto feat=cot_asset_features[g][d];bool mapped=(g=="spx"&&(s=="SPY"||s=="XLC"||s=="XLY"||s=="XLP"||s=="XLE"||s=="XLF"||s=="XLV"||s=="XLI"||s=="XLB"||s=="XLRE"||s=="XLU"))||(g=="nasdaq"&&(s=="QQQ"||s=="XLK"))||(g=="russell"&&s=="IWM")||((g=="tnote"||g=="tbond")&&(s=="TLT"||s=="XLU"||s=="XLRE"))||(g=="vix");for(double q:feat)row.push_back(mapped?fmt(q):"");}
      panel[s][d]=row;
    }
  }
  auto write=[&](const fs::path&p,size_t lo,size_t hi){std::ofstream f(p);f<<"session_date,symbol";for(auto&c:cols)f<<','<<c;f<<'\n';for(size_t i=lo;i<hi;++i){const auto&date=dates[i];auto emit=[&](const Row&r){for(size_t j=0;j<r.size();++j)f<<(j?",":"")<<r[j];f<<'\n';};emit(panel["*"][date]);for(const auto&s:syms){auto it=panel[s].find(date);if(it!=panel[s].end())emit(it->second);}}};
  size_t cut=0;while(cut<dates.size()&&dates[cut]<="2022-12-30")++cut;write(data/"panel_dev.csv",0,cut);write(data/"panel_later.csv",cut,dates.size());
  std::ofstream d(data/"dictionary.tsv");d<<"feature\tfamily\tdefinition\tsource\tpublication_rule\tvintage_status\tfirst_date\tprior_direction\trationale\n";
  for(const auto&c:cols){std::string def="",src="FRED Cboe daily volatility-index close" ,dir="none",why="No stable directional prior is assumed for this descriptive measure.",first="1990-01-02";if(c=="vrp"||c=="vrp_p252"||c=="vrp_chg5"||c=="iv_rv_ratio"){def="ETF-mapped implied variance premium or ratio versus trailing 21-session annualized realized variance; blank for TLT and HYG.";src="Cboe implied index and date-keyed ETF close history";dir="-";why="High implied variance relative to realized variance tends to normalize, but this is a hypothesis, not a result.";first="2016-07-28";}else if(c.rfind("iv_",0)==0){def="Trailing rank or five-session change in the ETF-mapped implied volatility index.";why="Elevated implied volatility can signal greater near-term uncertainty; changes have no fixed sign.";first="1990-01-02";}else if(c.rfind("cot_",0)==0){def="Futures-only CFTC net position/open interest, trailing 156-report percentile, one/four-report change, or crowding composite.";src="CFTC futures-only TFF and Disaggregated archives";dir=c.find("net_oi")!=std::string::npos?"-":"none";why="Extreme trader exposure may unwind; the net-position sign is fixed as contrarian. Percentiles and changes have no fixed direction.";first="2015-12-29";}else{def="Trailing market-wide volatility level, curve, spread, inversion, or volatility-of-change statistic.";why="These describe market uncertainty; no ETF return-direction prior is assumed.";}d<<c<<"\tvol_positioning\t"<<def<<"\t"<<src<<"\tCboe close assumed available by 17:00 ET; COT Friday 15:30 ET or documented safe delayed date\treal_time\t"<<first<<"\t"<<dir<<"\t"<<why<<"\n";}
  return 0;
}
