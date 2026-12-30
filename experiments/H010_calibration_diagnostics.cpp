#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

struct R { std::string date, month, sector; int y; double p, base, corrected; };
static std::vector<std::string> split(const std::string& s) { std::vector<std::string> v; std::stringstream q(s); std::string x; while(std::getline(q,x,',')) v.push_back(x); return v; }
static double clip(double p) { return std::clamp(p, 1e-6, 1.0-1e-6); }
struct M { double ll=0,b=0; size_t n=0; void add(int y,double p){p=clip(p);ll-=y*std::log(p)+(1-y)*std::log(1-p);b+=(p-y)*(p-y);++n;} void out(const std::string& name) const {std::cout<<name<<','<<n<<','<<ll/n<<','<<b/n<<'\n';} };
static int ym(const std::string& s){return std::stoi(s.substr(0,4))*12+std::stoi(s.substr(5,2));}
static std::pair<double,double> scores(const std::vector<const R*>& xs,bool corrected){M m;for(auto*r:xs)m.add(r->y,corrected?r->corrected:r->p);return {m.ll/xs.size(),m.b/xs.size()};}
static double quantile(std::vector<double> x,double q){std::sort(x.begin(),x.end());return x[static_cast<size_t>(q*(x.size()-1))];}
int main(int argc,char**argv){
 if(argc!=2){std::cerr<<"usage: H010_calibration_diagnostics fold_predictions.csv\n";return 2;}
 std::ifstream f(argv[1]);std::string line;std::getline(f,line);auto h=split(line);int si=-1,di=-1,yi=-1,pi=-1,bi=-1,ti=-1;
 for(int i=0;i<(int)h.size();++i){if(h[i]=="set")si=i;if(h[i]=="date")di=i;if(h[i]=="target")yi=i;if(h[i]=="probability")pi=i;if(h[i]=="train_base_rate")bi=i;if(h[i]=="sector")ti=i;}
 if(si<0||di<0||yi<0||pi<0||bi<0||ti<0)return 3;std::vector<R> rs;
 while(std::getline(f,line)){auto v=split(line);if(v.size()<=size_t(std::max({si,di,yi,pi,bi,ti})))continue;
  // Exclude 2022-12-30: its next-session label resolves on 2023-01-03.
  if(v[si]!="full_minus_context_regime"||v[di]>"2022-12-29")continue;
  try{rs.push_back({v[di],v[di].substr(0,7),v[ti],std::stoi(v[yi]),std::stod(v[pi]),std::stod(v[bi]),0});}catch(...){}
 }
 std::sort(rs.begin(),rs.end(),[](auto&a,auto&b){return a.date<b.date||(a.date==b.date&&a.sector<b.sector);});
 // Pooled residual history, six complete months; skip the immediately prior month
 // so its last session's next-session label has at least one-session completion lag.
 for(auto&r:rs){double residual=0;size_t n=0;int cur=ym(r.month);for(auto&q:rs){int past=ym(q.month);if(past>=cur-7&&past<=cur-2){residual+=q.y-q.p;++n;}}r.corrected=n>=60?clip(r.p+residual/n):r.p;}
 std::map<std::string,std::vector<const R*>> groups;for(auto&r:rs){groups["ALL"].push_back(&r);if(r.sector=="XLK")groups["XLK"].push_back(&r);}
 std::cout<<"group,method,n,log_loss,brier\n";
 for(auto&[name,xs]:groups){M raw,base,adj;for(auto*r:xs){raw.add(r->y,r->p);base.add(r->y,r->base);adj.add(r->y,r->corrected);}raw.out(name+"_raw");base.out(name+"_fold_train_base_rate");adj.out(name+"_causal_6mo_pooled_bias");}
 // Paired circular moving-block bootstrap over calendar months (3-month blocks).
 std::map<std::string,std::map<std::string,std::vector<const R*>>> by_month;
 for(auto&r:rs){by_month["ALL"][r.month].push_back(&r);if(r.sector=="XLK")by_month["XLK"][r.month].push_back(&r);}
 std::mt19937_64 rng(20261224);constexpr int B=10000,L=3;
 std::cout<<"group,metric,delta_raw_minus_corrected,ci95_low,ci95_high,bootstrap_reps,block_months\n";
 for(auto&[name,months]:by_month){std::vector<std::string> keys;for(auto&[k,_]:months)keys.push_back(k);std::vector<double> dll,db;auto all=groups[name];auto a=scores(all,false),c=scores(all,true);double obsll=a.first-c.first,obsb=a.second-c.second;
  std::uniform_int_distribution<int> pick(0,(int)keys.size()-1);for(int b=0;b<B;++b){std::vector<const R*> sample;while(sample.size()<all.size()){int start=pick(rng);for(int j=0;j<L;++j){auto& block=months[keys[(start+j)%keys.size()]];sample.insert(sample.end(),block.begin(),block.end());}}if(sample.size()>all.size())sample.resize(all.size());auto x=scores(sample,false),y=scores(sample,true);dll.push_back(x.first-y.first);db.push_back(x.second-y.second);}
  std::cout<<name<<",log_loss,"<<obsll<<','<<quantile(dll,.025)<<','<<quantile(dll,.975)<<','<<B<<','<<L<<'\n';std::cout<<name<<",brier,"<<obsb<<','<<quantile(db,.025)<<','<<quantile(db,.975)<<','<<B<<','<<L<<'\n';
 }
}
