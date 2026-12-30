#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
struct Row { std::string date; int y{}; double p{}; };
struct Metrics { std::size_t n{}; double auc{}, balanced{}, logloss{}, prior_loss{}; };
std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> out; std::stringstream ss(line); std::string part;
    while (std::getline(ss, part, ',')) out.push_back(part);
    return out;
}
std::vector<Row> read(const std::string& path) {
    std::ifstream in(path); if (!in) throw std::runtime_error("cannot read " + path);
    std::string line; std::getline(in, line); std::vector<Row> rows;
    while (std::getline(in, line)) { auto c = split(line); if (c.size() < 4) continue;
        rows.push_back({c[1], std::stoi(c[2]), std::stod(c[3])}); }
    return rows;
}
Metrics calculate(const std::vector<Row>& rows) {
    Metrics m; m.n = rows.size(); if (rows.empty()) return m;
    std::size_t pos=0,tp=0,tn=0; double ll=0; std::vector<std::pair<double,int>> rank;
    for (const auto& r : rows) { pos += static_cast<std::size_t>(r.y); const bool pred=r.p>=0.5;
        tp += static_cast<std::size_t>(pred && r.y); tn += static_cast<std::size_t>(!pred && !r.y);
        const double p=std::clamp(r.p,1e-7,1.0-1e-7); ll -= r.y?std::log(p):std::log(1-p); rank.emplace_back(r.p,r.y); }
    const auto neg=rows.size()-pos; m.balanced=(pos&&neg)?0.5*(static_cast<double>(tp)/static_cast<double>(pos)+static_cast<double>(tn)/static_cast<double>(neg)):NAN;
    m.logloss=ll/static_cast<double>(rows.size()); const double prior=static_cast<double>(pos)/static_cast<double>(rows.size());
    const double q=std::clamp(prior,1e-7,1.0-1e-7); m.prior_loss=-(prior*std::log(q)+(1-prior)*std::log(1-q));
    std::sort(rank.begin(),rank.end()); double sum=0; std::size_t i=0;
    while(i<rank.size()){std::size_t j=i+1; while(j<rank.size()&&rank[j].first==rank[i].first) ++j;
        const double avg=(static_cast<double>(i+1)+static_cast<double>(j))/2;
        for(std::size_t k=i;k<j;++k) if(rank[k].second) sum+=avg; i=j;}
    m.auc=(pos&&neg)?(sum-static_cast<double>(pos*(pos+1))/2)/(static_cast<double>(pos)*static_cast<double>(neg)):NAN;
    return m;
}
std::pair<double,double> boot_ci(const std::vector<double>& x, std::uint32_t seed) {
    if(x.empty()) return {NAN,NAN}; std::mt19937 rng(seed); std::uniform_int_distribution<std::size_t> pick(0,x.size()-1);
    std::vector<double> b; b.reserve(10000);
    for(int n=0;n<10000;++n){double s=0; for(std::size_t i=0;i<x.size();++i)s+=x[pick(rng)]; b.push_back(s/static_cast<double>(x.size()));}
    std::sort(b.begin(),b.end()); return {b[249],b[9749]};
}
void emit(std::ostream& o, const std::string& name, const std::vector<Row>& rows, std::uint32_t seed) {
    auto m=calculate(rows); std::map<std::string,std::vector<Row>> by_month;
    for(const auto& r:rows) by_month[r.date.substr(0,7)].push_back(r);
    std::vector<double> aucs, bals, deltas;
    for(const auto& [month, fold]:by_month){(void)month; auto f=calculate(fold); if(std::isfinite(f.auc)) aucs.push_back(f.auc); if(std::isfinite(f.balanced)) bals.push_back(f.balanced); deltas.push_back(f.logloss-f.prior_loss);}
    const auto ac=boot_ci(aucs,seed), bc=boot_ci(bals,seed+1), dc=boot_ci(deltas,seed+2);
    o<<name<<','<<m.n<<','<<by_month.size()<<','<<std::setprecision(6)<<m.auc<<','<<ac.first<<','<<ac.second<<','
      <<m.balanced<<','<<bc.first<<','<<bc.second<<','<<m.logloss<<','<<m.prior_loss<<','<<m.logloss-m.prior_loss<<','<<dc.first<<','<<dc.second<<'\n';
}
}
int main(int argc,char**argv){try{if(argc!=3)throw std::runtime_error("usage: summarize_target_study predictions.csv output.csv");
    const auto all=read(argv[1]); std::vector<Row> dev,hold; for(const auto&r:all)(r.date<"2023-01-01"?dev:hold).push_back(r);
    std::ofstream out(argv[2]); if(!out)throw std::runtime_error("cannot write output");
    out<<"period,rows,monthly_folds,roc_auc,auc_fold_bootstrap95_low,auc_fold_bootstrap95_high,balanced_accuracy,balanced_fold_bootstrap95_low,balanced_fold_bootstrap95_high,log_loss,retrospective_same_period_prevalence_baseline_log_loss,logloss_minus_baseline,fold_bootstrap_delta95_low,fold_bootstrap_delta95_high\n";
    emit(out,"all_2021_2023",all,42);emit(out,"development_2021_2022",dev,42);emit(out,"final_2023_holdout",hold,42);
    std::cout<<"Wrote "<<argv[2]<<" using 10,000 deterministic monthly-fold bootstrap replicates (seed 42).\n"; return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 2;}}
