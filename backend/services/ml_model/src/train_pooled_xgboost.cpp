#include "arrakis/model/dataset.hpp"

#include <openssl/evp.h>
#include <xgboost/c_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using arrakis::model::Dataset;
constexpr std::array<std::string_view, 11> kSectors{
    "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};
struct Row { std::string date; std::string sector; std::vector<float> x; float y{}; };
struct Fold { std::string month; std::vector<float> y, pooled, prior, legacy; std::vector<std::string> sector, date; };

void check(int rc, std::string_view what) {
    if (rc != 0) throw std::runtime_error{std::string{what} + ": " + XGBGetLastError()};
}
std::string sha256(const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    if (!in) throw std::runtime_error{"Cannot read " + path.string()};
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) throw std::runtime_error{"SHA-256 init failed"};
    std::array<char, 1 << 16> buffer{};
    while (in) { in.read(buffer.data(), static_cast<std::streamsize>(buffer.size())); const auto n = in.gcount(); if (n > 0 && EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<std::size_t>(n)) != 1) throw std::runtime_error{"SHA-256 update failed"}; }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{}; unsigned int n{};
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &n) != 1) throw std::runtime_error{"SHA-256 final failed"};
    std::ostringstream out; out << std::hex << std::setfill('0'); for (unsigned int i=0; i<n; ++i) out << std::setw(2) << static_cast<unsigned>(digest[i]); return out.str();
}
struct Matrix {
    DMatrixHandle h{};
    Matrix(const std::vector<float>& x, std::size_t n, std::size_t p, const std::vector<float>* y=nullptr) {
        check(XGDMatrixCreateFromMat(x.data(), static_cast<bst_ulong>(n), static_cast<bst_ulong>(p), std::numeric_limits<float>::quiet_NaN(), &h), "DMatrix create");
        if (y) check(XGDMatrixSetFloatInfo(h, "label", y->data(), static_cast<bst_ulong>(y->size())), "DMatrix labels");
    }
    ~Matrix(){ if(h) XGDMatrixFree(h); } Matrix(const Matrix&)=delete; Matrix& operator=(const Matrix&)=delete;
};
struct Model {
    BoosterHandle h{};
    explicit Model(const std::vector<DMatrixHandle>& cache){check(XGBoosterCreate(cache.data(), static_cast<bst_ulong>(cache.size()), &h), "Booster create");}
    ~Model(){if(h) XGBoosterFree(h);} Model(const Model&)=delete; Model& operator=(const Model&)=delete;
    void param(const char* k,const char* v){check(XGBoosterSetParam(h,k,v),"Booster parameter");}
    void fit(DMatrixHandle train, int rounds){for(int i=0;i<rounds;++i) check(XGBoosterUpdateOneIter(h,i,train),"Booster update");}
    std::vector<float> predict(DMatrixHandle d){constexpr char cfg[] = R"({"type":0,"training":false,"iteration_begin":0,"iteration_end":0,"strict_shape":true})"; const bst_ulong* shape{}; bst_ulong dims{}; const float* p{}; check(XGBoosterPredictFromDMatrix(h,d,cfg,&shape,&dims,&p),"Predict"); if(dims!=2 || shape[1]!=1) throw std::runtime_error{"Unexpected prediction shape"}; return {p,p+shape[0]};}
    void load(const std::filesystem::path& p){check(XGBoosterLoadModel(h,p.string().c_str()),"Load model");}
};
std::array<double,6> metrics(const std::vector<float>& y,const std::vector<float>& p) {
    double ll=0,brier=0,tp=0,tn=0,fp=0,fn=0,pos=0; std::vector<std::pair<float,float>> ranks; ranks.reserve(y.size());
    for(std::size_t i=0;i<y.size();++i){ const double q=std::clamp(static_cast<double>(p[i]),1e-7,1.0-1e-7); const double z=y[i]; ll-=z*std::log(q)+(1-z)*std::log(1-q); brier+=(q-z)*(q-z); pos+=z; if(p[i]>=0.5F){if(y[i]>0.5F)tp++;else fp++;}else{if(y[i]>0.5F)fn++;else tn++;} ranks.emplace_back(p[i],y[i]); }
    std::sort(ranks.begin(),ranks.end()); double rank_sum=0; for(std::size_t i=0;i<ranks.size();){std::size_t j=i+1;double tie_positives=ranks[i].second>0.5F?1.0:0.0;while(j<ranks.size()&&ranks[j].first==ranks[i].first){if(ranks[j].second>0.5F)tie_positives+=1.0;++j;}const double average_rank=(static_cast<double>(i+1)+static_cast<double>(j))/2.0;rank_sum+=tie_positives*average_rank;i=j;}
    const double n=static_cast<double>(y.size()), positives=pos, negatives=n-pos; const double auc=(positives>0&&negatives>0)?(rank_sum-positives*(positives+1)/2)/(positives*negatives):0.5;
    const double ba=0.5*((tp+fn>0?tp/(tp+fn):0)+(tn+fp>0?tn/(tn+fp):0));
    // ECE uses ten fixed probability bins; Brier is also retained as a proper score.
    double ece=0; for(int b=0;b<10;++b){double count=0,ph=0,yy=0;for(std::size_t i=0;i<y.size();++i){const int bin=std::min(9,static_cast<int>(p[i]*10));if(bin==b){count++;ph+=p[i];yy+=y[i];}}if(count>0)ece+=count/n*std::abs(ph/count-yy/count);}
    return {auc,ba,ll/n,brier/n,ece,pos/n};
}
void write_metrics(std::ostream& o,std::string_view name,const std::vector<float>& y,const std::vector<float>& p){const auto m=metrics(y,p);o<<name<<','<<y.size()<<','<<m[0]<<','<<m[1]<<','<<m[2]<<','<<m[3]<<','<<m[4]<<','<<m[5]<<'\n';}
}

int main(int argc,char** argv){
 try {
    if(argc<3) throw std::invalid_argument{"usage: arrakis-train-pooled-xgboost <sector-csv-dir> <artifact-dir> [legacy-model-dir]"};
    const std::filesystem::path input=argv[1], out=argv[2], legacy=argc>3?argv[3]:"deploy/news_models";
    if(std::filesystem::exists(out)) throw std::runtime_error{"Refusing to overwrite artifact directory: "+out.string()};
    std::filesystem::create_directories(out);
    std::vector<Row> rows; std::map<std::string,std::string> hashes; std::vector<std::string> feature_names;
    for(std::size_t s=0;s<kSectors.size();++s){const auto sym=std::string{kSectors[s]};const auto path=input/(sym+".csv");hashes[sym]=sha256(path);const Dataset d=arrakis::model::load_csv(path,"target_next_close_up");if(feature_names.empty())feature_names=d.feature_names;else if(feature_names!=d.feature_names)throw std::runtime_error{"Feature schema mismatch: "+sym};
        for(std::size_t i=0;i<d.row_count();++i){Row r; r.date=d.dates[i];r.sector=sym;r.y=d.labels[i];const auto begin=d.features.begin()+static_cast<std::ptrdiff_t>(i*d.feature_count());r.x.assign(begin,begin+static_cast<std::ptrdiff_t>(d.feature_count()));for(std::size_t j=0;j<kSectors.size();++j)r.x.push_back(j==s?1.0F:0.0F);rows.push_back(std::move(r));}}
    std::sort(rows.begin(),rows.end(),[](const Row&a,const Row&b){return a.date==b.date?a.sector<b.sector:a.date<b.date;});
    std::vector<Fold> folds;
    for(int year=2021;year<=2023;++year) for(int month=1;month<=12;++month){char b[8]{};std::snprintf(b,sizeof(b),"%04d-%02d",year,month);Fold f;f.month=b;std::vector<Row> train,test;for(const auto&r:rows){const auto row_month=r.date.substr(0,7);if(row_month<f.month)train.push_back(r);else if(row_month==f.month)test.push_back(r);}if(train.size()<100||test.empty())continue;
        const std::size_t p=feature_names.size()+kSectors.size();std::vector<float> tx,ty,vx,vy;for(const auto&r:train){tx.insert(tx.end(),r.x.begin(),r.x.end());ty.push_back(r.y);}for(const auto&r:test){vx.insert(vx.end(),r.x.begin(),r.x.end());vy.push_back(r.y);f.sector.push_back(r.sector);f.date.push_back(r.date);}
        Matrix train_m{tx,train.size(),p,&ty},test_m{vx,test.size(),p};Model model{{train_m.h,test_m.h}};model.param("objective","binary:logistic");model.param("eval_metric","logloss");model.param("tree_method","hist");model.param("max_depth","3");model.param("eta","0.05");model.param("min_child_weight","1");model.param("subsample","0.8");model.param("colsample_bytree","0.8");model.param("lambda","1");model.param("seed","42");model.param("nthread","1");model.fit(train_m.h,50);f.pooled=model.predict(test_m.h);
        double positive=0;for(float y:ty)positive+=y;const float prior=static_cast<float>(positive/static_cast<double>(ty.size()));f.prior.assign(test.size(),prior);
        f.y=vy;for(const auto&r:test){if(r.date.substr(0,4)!="2023"){f.legacy.push_back(std::numeric_limits<float>::quiet_NaN());continue;}const auto lp=legacy/(r.sector+".json");if(std::filesystem::exists(lp)){Model old{{test_m.h}};old.load(lp);std::vector<float> one(r.x.begin(),r.x.begin()+static_cast<std::ptrdiff_t>(feature_names.size()));Matrix om{one,1,feature_names.size()};auto pr=old.predict(om.h);f.legacy.push_back(pr.front());}else throw std::runtime_error{"Missing existing per-sector model: "+lp.string()};}
        folds.push_back(std::move(f));}
    if(folds.empty())throw std::runtime_error{"No complete monthly folds"};
    std::ofstream pred{out/"heldout_predictions.csv"};pred<<"fold_month,date,sector,target,pooled_probability,train_base_rate,existing_sector_model_probability\n"<<std::setprecision(9);
    std::vector<float> all_y,all_p,all_prior,all_up,compare_y,compare_p,compare_prior,compare_legacy;for(const auto&f:folds)for(std::size_t i=0;i<f.y.size();++i){pred<<f.month<<','<<f.date[i]<<','<<f.sector[i]<<','<<f.y[i]<<','<<f.pooled[i]<<','<<f.prior[i]<<',';if(f.date[i].substr(0,4)=="2023")pred<<f.legacy[i];else pred<<"NA";pred<<'\n';all_y.push_back(f.y[i]);all_p.push_back(f.pooled[i]);all_prior.push_back(f.prior[i]);all_up.push_back(1.0F);if(f.date[i].substr(0,4)=="2023"){compare_y.push_back(f.y[i]);compare_p.push_back(f.pooled[i]);compare_prior.push_back(f.prior[i]);compare_legacy.push_back(f.legacy[i]);}}
    std::vector<float> compare_up(compare_y.size(),1.0F);std::ofstream report{out/"metrics.csv"};report<<"model,rows,roc_auc,balanced_accuracy,log_loss,brier,ece10,positive_rate\n"<<std::setprecision(9);write_metrics(report,"pooled_2021_2023",all_y,all_p);write_metrics(report,"train_base_rate_2021_2023",all_y,all_prior);write_metrics(report,"always_up_2021_2023",all_y,all_up);write_metrics(report,"pooled_2023_comparison_rows",compare_y,compare_p);write_metrics(report,"train_base_rate_2023_comparison_rows",compare_y,compare_prior);write_metrics(report,"always_up_2023_comparison_rows",compare_y,compare_up);write_metrics(report,"existing_per_sector_models_2023_comparison_rows",compare_y,compare_legacy);
    for(const auto sym:kSectors){std::vector<float> y,p,prior,old;for(const auto&f:folds)for(std::size_t i=0;i<f.y.size();++i)if(f.sector[i]==sym){y.push_back(f.y[i]);p.push_back(f.pooled[i]);prior.push_back(f.prior[i]);if(f.date[i].substr(0,4)=="2023")old.push_back(f.legacy[i]);}if(!y.empty()){write_metrics(report,std::string{sym}+"_pooled_2021_2023",y,p);if(!old.empty()){std::vector<float> cy,cp,cb;for(const auto&f:folds)for(std::size_t i=0;i<f.y.size();++i)if(f.sector[i]==sym&&f.date[i].substr(0,4)=="2023"){cy.push_back(f.y[i]);cp.push_back(f.pooled[i]);cb.push_back(f.prior[i]);}write_metrics(report,std::string{sym}+"_pooled_2023",cy,cp);write_metrics(report,std::string{sym}+"_base_rate_2023",cy,cb);write_metrics(report,std::string{sym}+"_existing_model_2023",cy,old);}}}
    std::ofstream config{out/"config.json"};config<<"{\n  \"target\": \"target_next_close_up\",\n  \"sector_encoding\": \"11 binary one-hot columns appended in XLB,XLC,XLE,XLF,XLI,XLK,XLP,XLRE,XLU,XLV,XLY order\",\n  \"cross_sectional_normalization\": \"none; source features are passed through unchanged\",\n  \"folds\": \"expanding training through the month before each test month; monthly test windows 2021-01 through 2023-12\",\n  \"baselines\": \"fold-local training positive rate and always-up probability 1.0\",\n  \"existing_model_comparison\": \"2023 only: the checked-in per-sector models were trained through 2022 and cannot provide leakage-safe predictions for 2021-2022\",\n  \"rounds\": 50, \"seed\": 42, \"nthread\": 1, \"max_depth\": 3, \"eta\": 0.05,\n  \"features\": [";for(std::size_t i=0;i<feature_names.size();++i)config<<(i?",":"")<<'\"'<<feature_names[i]<<'\"';for(const auto sym:kSectors)config<<",\"sector_"<<sym<<'\"';config<<"],\n  \"inputs\": {";std::size_t ix=0;for(const auto&[sym,hash]:hashes)config<<(ix++?",":"")<<"\n    \""<<sym<<"\": \""<<hash<<"\"";config<<"\n  },\n  \"fold_boundaries\": [";for(std::size_t i=0;i<folds.size();++i){const auto&f=folds[i];auto minmax=std::minmax_element(f.date.begin(),f.date.end());config<<(i?",":"")<<"\n    {\"test_month\":\""<<f.month<<"\",\"test_start\":\""<<*minmax.first<<"\",\"test_end\":\""<<*minmax.second<<"\"}";}config<<"\n  ]\n}\n";
    std::cout<<"wrote "<<folds.size()<<" monthly folds and "<<all_y.size()<<" held-out rows to "<<out<<'\n';return 0;
 }catch(const std::exception&e){std::cerr<<"arrakis-train-pooled-xgboost: "<<e.what()<<'\n';return 1;}
}
