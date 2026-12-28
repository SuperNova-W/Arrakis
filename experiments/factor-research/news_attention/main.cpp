#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using Day = std::chrono::sys_days;
using namespace std::chrono;

namespace {
std::string iso(Day d) { const year_month_day ymd{d}; char b[16]{}; std::snprintf(b,sizeof(b),"%04d-%02u-%02u",static_cast<int>(ymd.year()),static_cast<unsigned>(ymd.month()),static_cast<unsigned>(ymd.day())); return b; }
Day parse_iso(const std::string& s) {
  int y=0,m=0,d=0; char a=0,b=0; std::istringstream in(s); in>>y>>a>>m>>b>>d;
  if (!in || a!='-' || b!='-') throw std::runtime_error("bad date: "+s);
  return year{y}/month{static_cast<unsigned>(m)}/day{static_cast<unsigned>(d)};
}
std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out; std::stringstream ss(s); std::string x;
  while(std::getline(ss,x,sep)) out.push_back(x); return out;
}
double mean(const std::vector<double>& v) { return v.empty()?0.0:std::accumulate(v.begin(),v.end(),0.0)/static_cast<double>(v.size()); }
double zscore(const std::vector<double>& v, double x) {
  if(v.size()<2) return 0.0;
  const double m=mean(v); double q=0; for(double a:v) q+=(a-m)*(a-m);
  const double sd=std::sqrt(q/static_cast<double>(v.size())); return sd>1e-12?(x-m)/sd:0.0;
}
double change(double now, double before) { return now-before; }
bool cutoff_visible(Day observation, Day session, int lag) { return observation+days{lag}<=session; }
std::optional<double> trailing_z(const std::vector<std::pair<Day,double>>& values, Day session, int lag, int window) {
  const Day last=session-days{lag};
  const auto end=std::upper_bound(values.begin(),values.end(),last,[](Day d,const auto& item){return d<item.first;});
  if(end==values.begin()) return std::nullopt;
  const Day first=last-days{window};
  const auto begin=std::lower_bound(values.begin(),end,first,[](const auto& item,Day d){return item.first<d;});
  if(std::distance(begin,end)<2) return std::nullopt;
  std::vector<double> trail; trail.reserve(static_cast<size_t>(std::distance(begin,end)));
  for(auto it=begin;it!=end;++it) trail.push_back(it->second);
  return zscore(trail,std::prev(end)->second);
}
std::optional<double> current(const std::vector<std::pair<Day,double>>& values, Day session, int lag) {
  const Day last=session-days{lag};
  const auto end=std::upper_bound(values.begin(),values.end(),last,[](Day d,const auto& item){return d<item.first;});
  if(end==values.begin()) return std::nullopt;
  return std::prev(end)->second;
}
Day monday_bucket(Day d) {
  const weekday wd{d};
  if(wd==Saturday) return d+days{2};
  if(wd==Sunday) return d+days{1};
  return d;
}
int new_york_hour_at_utc(int year_value, int month_value, int day_value, int hour_value) {
  setenv("TZ","America/New_York",1); tzset();
  std::tm tm{}; tm.tm_year=year_value-1900; tm.tm_mon=month_value-1; tm.tm_mday=day_value; tm.tm_hour=hour_value;
  const auto t=timegm(&tm); std::tm local{}; localtime_r(&t,&local); return local.tm_hour;
}
std::vector<Day> sessions(const fs::path& spy) {
  std::ifstream f(spy); std::string line; std::getline(f,line); std::vector<Day> out;
  setenv("TZ","America/New_York",1); tzset();
  while(std::getline(f,line)) { auto p=split(line,','); if(p.size()<2) continue; auto t=std::stoll(p[1]); std::time_t tt=static_cast<std::time_t>(t); std::tm tm{}; localtime_r(&tt,&tm); out.push_back(year{tm.tm_year+1900}/month{static_cast<unsigned>(tm.tm_mon+1)}/day{static_cast<unsigned>(tm.tm_mday)}); }
  std::sort(out.begin(),out.end()); out.erase(std::unique(out.begin(),out.end()),out.end()); return out;
}
std::vector<std::pair<Day,double>> load_epu(const fs::path& path) {
  std::ifstream f(path); std::string line; std::getline(f,line); std::vector<std::pair<Day,double>> v;
  while(std::getline(f,line)) { auto p=split(line,','); if(p.size()<2) continue; try { v.emplace_back(parse_iso(p[0]),std::log1p(std::stod(p[1]))); } catch(...){} }
  std::sort(v.begin(),v.end()); return v;
}
struct Series { std::string page; std::vector<std::pair<Day,double>> values; };
const std::array<std::pair<const char*,const char*>,18> mapping{{
 {"XLC","Telecommunications"},{"XLY","Retail"},{"XLP","Food_industry"},{"XLE","Petroleum_industry"},{"XLF","Bank"},{"XLV","Pharmaceutical_industry"},{"XLI","Aerospace"},{"XLB","Mining"},{"XLRE","Real_estate"},{"XLK","Technology"},{"XLU","Electric_power_industry"},{"SPY","S%26P_500"},{"QQQ","Nasdaq-100"},{"IWM","Stock_market_crash"},{"TLT","Treasury_security"},{"HYG","Corporate_bond"},{"GLD","Gold_as_an_investment"},{"USO","Petroleum"}}};
std::vector<std::string> features() {
  std::vector<std::string> f; for(const auto& [sym,page]:mapping) { (void)page; f.push_back(std::string(sym)+"_attention_63_z"); f.push_back(std::string(sym)+"_attention_5d_change"); }
  for(auto n:{"market_attention_mean_63_z","market_attention_dispersion","fear_attention","inflation_attention","fed_attention","epu_63_z","epu_5d_change","market_attention_5d_change"}) f.emplace_back(n); return f;
}
void build(const fs::path& data, const fs::path& spy, const fs::path& config) {
  std::ifstream cf(config); std::ostringstream config_text; config_text<<cf.rdbuf();
  if(!cf && config_text.str().empty()) throw std::runtime_error("cannot read ETF universe config");
  for(const auto& [sym,page]:mapping) { (void)page; if(config_text.str().find(std::string("\"")+sym+"\"")==std::string::npos) throw std::runtime_error("symbol missing from ETF universe: "+std::string(sym)); }
  const auto sess=sessions(spy); std::map<std::string,Series> pages;
  for(const auto& [sym,page]:mapping) { (void)sym; if(!pages.contains(page)) pages.emplace(page,Series{page,{}}); }
  for(const auto* page:{"Recession","Inflation","Federal_Reserve_System"}) pages.emplace(page,Series{page,{}});
  // wiki.csv rows are ISO date, article, views. Split the normalized bundle by article.
  std::ifstream wf(data/"raw/wiki.csv"); std::string line; std::getline(wf,line);
  std::map<std::pair<std::string,Day>,double> grouped;
  while(std::getline(wf,line)) { auto p=split(line,','); if(p.size()>=3&&pages.contains(p[1])) grouped[{p[1],monday_bucket(parse_iso(p[0]))}]+=std::stod(p[2]); }
  for(const auto& [key,views]:grouped) pages[key.first].values.emplace_back(key.second,std::log1p(views));
  for(auto& [k,s]:pages) { (void)k; std::sort(s.values.begin(),s.values.end()); }
  const auto epu=load_epu(data/"raw/epu.csv"); const auto fsx=features();
  auto write=[&](const fs::path& path, Day lo, Day hi) {
    std::ofstream o(path); o<<"session_date,symbol"; for(const auto& x:fsx)o<<','<<x; o<<'\n';
    for(Day d:sess) if(d>=lo&&d<=hi) {
      for(const auto& [sym,page]:mapping) {
        if(std::string(sym)=="XLC"&&d<parse_iso("2018-06-19")) continue;
        std::vector<std::optional<double>> vals; const auto& v=pages.at(page).values;
        auto z=trailing_z(v,d,2,63); vals.push_back(z);
        auto c=current(v,d,2); std::optional<double> prev; if(d>=parse_iso("1900-01-06")) prev=current(v,d-days{5},2); vals.push_back(c&&prev?std::optional<double>{change(*c,*prev)}:std::nullopt);
        o<<iso(d)<<','<<sym;
        for(const auto& [column_symbol,column_page]:mapping) {
          (void)column_page;
          if(column_symbol==sym) { for(const auto& x:vals) { if(x)o<<','<<std::setprecision(12)<<*x; else o<<','; } }
          else o<<",,";
        }
        for(size_t i=0;i<8;i++)o<<','; o<<'\n';
      }
      std::vector<double> zvals; for(const auto& [sym,page]:mapping) { (void)sym; auto z=trailing_z(pages.at(page).values,d,2,63); if(z)zvals.push_back(*z); }
      auto epz=trailing_z(epu,d,7,63); auto epc=current(epu,d,7); auto epb=d>=parse_iso("1900-01-06")?current(epu,d-days{5},7):std::nullopt;
      std::array<std::optional<double>,8> m{}; if(!zvals.empty()) m[0]=mean(zvals); if(zvals.size()>1) { double q=0; for(double z:zvals)q+=(z-mean(zvals))*(z-mean(zvals)); m[1]=std::sqrt(q/static_cast<double>(zvals.size())); }
      for(const auto& pair: {std::pair<int,const char*>{2,"Recession"},{3,"Inflation"},{4,"Federal_Reserve_System"}}) m[static_cast<size_t>(pair.first)]=trailing_z(pages.at(pair.second).values,d,2,63);
      m[5]=epz; if(epc&&epb)m[6]=change(*epc,*epb); auto mk=current(pages.at("Stock_market_crash").values,d,2); auto mb=d>=parse_iso("1900-01-06")?current(pages.at("Stock_market_crash").values,d-days{5},2):std::nullopt; if(mk&&mb)m[7]=change(*mk,*mb);
      o<<iso(d)<<",*"; for(size_t i=0;i<36;i++) o<<','; for(auto x:m) { if(x)o<<','<<std::setprecision(12)<<*x; else o<<','; } o<<'\n';
    }
  };
  write(data/"panel_dev.csv",Day{year{1900}/January/1},Day{year{2022}/December/30});
  write(data/"panel_later.csv",Day{year{2022}/December/31},Day{year{2099}/December/31});
}
bool tests() {
  if(std::abs(zscore({1,2,3},3)-1.224744871391589)>1e-9) return false;
  if(!cutoff_visible(parse_iso("2024-03-08"),parse_iso("2024-03-11"),2)) return false;
  if(cutoff_visible(parse_iso("2024-03-09"),parse_iso("2024-03-10"),2)) return false;
  if(!cutoff_visible(parse_iso("2024-01-05"),parse_iso("2024-01-08"),2)) return false;
  if(monday_bucket(parse_iso("2024-01-06"))!=parse_iso("2024-01-08") || monday_bucket(parse_iso("2024-01-07"))!=parse_iso("2024-01-08")) return false;
  if(new_york_hour_at_utc(2024,7,2,0)!=20 || new_york_hour_at_utc(2024,1,2,0)!=19) return false;
  std::vector<std::pair<Day,double>> v{{parse_iso("2024-01-01"),1},{parse_iso("2024-01-02"),2},{parse_iso("2024-01-03"),3}};
  if(std::abs(*current(v,parse_iso("2024-01-05"),2)-3)>1e-12) return false;
  // Prefix equivalence: observations arriving after each cut cannot alter an earlier row.
  for(const auto cut:{"2020-03-31","2022-12-30","2025-06-30"}) { auto d=parse_iso(cut); const auto a=current(v,d,2); auto extended=v; extended.emplace_back(d+days{10},99); if(a!=current(extended,d,2))return false; }
  return true;
}
}

int main(int argc,char** argv) {
  try { if(argc==1) { if(!tests()) return EXIT_FAILURE; std::cout<<"news_attention_factor tests ok\n"; return EXIT_SUCCESS; }
    if(argc==5&&std::string(argv[1])=="--build") { build(argv[2],argv[3],argv[4]); return EXIT_SUCCESS; }
    std::cerr<<"usage: news_attention_factor [--build FACTOR_DATA SPY_CSV ETF_UNIVERSE_JSON]\n"; return EXIT_FAILURE;
  } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return EXIT_FAILURE; }
}
