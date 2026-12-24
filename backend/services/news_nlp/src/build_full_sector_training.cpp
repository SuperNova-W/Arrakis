#include "arrakis/news/aggregation.hpp"
#include "arrakis/news/sector_membership.hpp"
#include "arrakis/news/feature_schema.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Row = std::vector<std::string>;
constexpr std::array<const char*, 11> sectors{"XLB","XLC","XLE","XLF","XLI","XLK","XLP","XLRE","XLU","XLV","XLY"};
Row read_csv(std::istream& in) {
    Row out; std::string field; bool quoted=false; char c{};
    while (in.get(c)) {
        if (c=='"') { if (quoted && in.peek()=='"') { in.get(c); field.push_back('"'); } else quoted=!quoted; }
        else if (c==',' && !quoted) { out.push_back(field); field.clear(); }
        else if ((c=='\n'||c=='\r') && !quoted) { if(c=='\r'&&in.peek()=='\n')in.get(c); out.push_back(field); return out; }
        else field.push_back(c);
    }
    if (quoted) throw std::runtime_error{"unterminated CSV quote"};
    if (!field.empty()||!out.empty()) out.push_back(field); return out;
}
std::size_t col(const Row& h,const std::string& name) { auto i=std::find(h.begin(),h.end(),name); if(i==h.end())throw std::runtime_error{"missing column: "+name}; return static_cast<std::size_t>(i-h.begin()); }
std::int64_t utc_ms(const std::string& value) {
    std::tm tm{}; std::istringstream in(value); in >> std::get_time(&tm,"%Y-%m-%d %H:%M:%S");
    if(in.fail()) throw std::runtime_error{"invalid UTC timestamp: "+value};
    return static_cast<std::int64_t>(timegm(&tm))*1000;
}
std::int64_t preopen_cutoff_ms(const std::string& date) {
    std::tm parsed{}; std::istringstream in(date); in >> std::get_time(&parsed,"%Y-%m-%d");
    if(in.fail()) throw std::runtime_error{"invalid session date: "+date};
    const int year=parsed.tm_year+1900, month=parsed.tm_mon+1, day=parsed.tm_mday;
    std::tm march{}; march.tm_year=year-1900; march.tm_mon=2; march.tm_mday=1;
    const auto march_epoch=timegm(&march); const auto march_weekday=gmtime(&march_epoch)->tm_wday;
    const int second_sunday=1+((7-march_weekday)%7)+7;
    std::tm november{}; november.tm_year=year-1900; november.tm_mon=10; november.tm_mday=1;
    const auto november_epoch=timegm(&november); const auto november_weekday=gmtime(&november_epoch)->tm_wday;
    const int first_sunday=1+((7-november_weekday)%7);
    const bool daylight=(month>3&&month<11)||(month==3&&day>=second_sunday)||(month==11&&day<first_sunday);
    return utc_ms(date+(daylight?" 13:20:00":" 14:20:00"));
}
std::string csv_escape(const std::string& s) { if(s.find_first_of(",\"\n\r")==std::string::npos)return s; std::string o="\""; for(char c:s){o+=c;if(c=='"')o+='"';}return o+'"'; }
std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream in(path,std::ios::binary); if(!in)throw std::runtime_error{"cannot hash "+path.string()};
    EVP_MD_CTX* ctx=EVP_MD_CTX_new(); if(!ctx||EVP_DigestInit_ex(ctx,EVP_sha256(),nullptr)!=1)throw std::runtime_error{"sha init failed"};
    std::array<char,65536> b{}; while(in){in.read(b.data(),static_cast<std::streamsize>(b.size())); auto n=in.gcount(); if(n>0)EVP_DigestUpdate(ctx,b.data(),static_cast<std::size_t>(n));}
    std::array<unsigned char,EVP_MAX_MD_SIZE> d{};unsigned int n{};EVP_DigestFinal_ex(ctx,d.data(),&n);EVP_MD_CTX_free(ctx);std::ostringstream o;o<<std::hex<<std::setfill('0');for(unsigned i=0;i<n;++i)o<<std::setw(2)<<static_cast<unsigned>(d[i]);return o.str();
}
struct Cached { std::array<double,4> p{}; std::vector<double> embedding; };
}
int main(int argc,char** argv) try {
    if(argc!=5){std::cerr<<"usage: arrakis-build-full-sector-training <normalized.csv> <cache-dir> <market-training-dir> <output-dir>\n";return 2;}
    const std::filesystem::path source=argv[1], cache=argv[2], market_dir=argv[3], output_dir=argv[4];
    std::map<std::string,Cached> outputs;
    { std::ifstream idx(cache/"index.csv"); Row h=read_csv(idx); auto ri=col(h,"row"), hi=col(h,"input_hash"); std::ifstream e(cache/"embeddings.f32",std::ios::binary),s(cache/"sentiment.f32",std::ios::binary); if(!idx||!e||!s)throw std::runtime_error{"cache files unavailable"};
      for(Row r=read_csv(idx);!r.empty();r=read_csv(idx)){std::size_t row=static_cast<std::size_t>(std::stoull(r.at(ri)));Cached c;c.embedding.resize(768);std::array<float,768> emb{};std::array<float,4> sen{};e.seekg(static_cast<std::streamoff>(row*768*sizeof(float)));s.seekg(static_cast<std::streamoff>(row*4*sizeof(float)));if(!e.read(reinterpret_cast<char*>(emb.data()),static_cast<std::streamsize>(sizeof(emb)))||!s.read(reinterpret_cast<char*>(sen.data()),static_cast<std::streamsize>(sizeof(sen))))throw std::runtime_error{"cache matrix truncated"};for(std::size_t j=0;j<768;++j)c.embedding[j]=emb[j];for(std::size_t j=0;j<4;++j)c.p[j]=sen[j];outputs.emplace(r.at(hi),std::move(c));} }
    
    std::ifstream occ_in(cache/"article_occurrences.csv"); Row oh=read_csv(occ_in); auto ohash=col(oh,"content_hash"), oinput=col(oh,"input_hash"), opub=col(oh,"published_at_utc"), odate=col(oh,"trading_date"), osector=col(oh,"sector"), osymbol=col(oh,"symbol"), osampled=col(oh,"selected_for_inference");
    auto membership=arrakis::news::SectorMembershipResolver::from_csv("data/metadata/sector_holdings_history.csv");
    // Occurrence records retain publication time, date and sector associations after cache filtering.

    std::map<std::string,std::map<std::string,std::vector<arrakis::news::EnrichedArticle>>> daily;
    std::map<std::string,std::vector<std::string>> market_dates;
    for(const char* sector:sectors){std::ifstream m(market_dir/(std::string(sector)+".csv"));if(!m)throw std::runtime_error{"missing sector training: "+std::string(sector)};Row h=read_csv(m);auto d=col(h,"date");for(Row r=read_csv(m);!r.empty();r=read_csv(m))market_dates[sector].push_back(r.at(d));}
    std::map<std::string,std::map<std::string,std::string>> previous;
    for(const char* sector:sectors){const auto& dates=market_dates[sector];for(std::size_t i=1;i<dates.size();++i)previous[sector][dates[i]]=dates[i-1];}
    std::size_t occurrence_count=0,cache_hits=0;
    for(Row r=read_csv(occ_in);!r.empty();r=read_csv(occ_in)){
        if(r.size()<=std::max({ohash,oinput,opub,odate,osector,osymbol,osampled}))continue; ++occurrence_count;
        if(r[osampled]!="true")continue;
        auto pit=previous[r[osector]].find(r[odate]);if(pit==previous[r[osector]].end())continue;
        auto ci=outputs.find(r[oinput]);if(ci==outputs.end())continue; auto weight=membership.weight_available_before(r[osector],r[osymbol],r[odate]);if(!weight)continue;
        arrakis::news::EnrichedArticle a;a.article.published_at_unix_ms=utc_ms(r[opub]);a.article.normalized_content_hash=r[ohash];a.article.source_id="FNSPID";a.feature.positive_probability=ci->second.p[0];a.feature.negative_probability=ci->second.p[1];a.feature.neutral_probability=ci->second.p[2];a.feature.sentiment_score=ci->second.p[3];a.feature.pooled_embedding=ci->second.embedding;a.entity_weight=*weight/100.0;a.holding_related=true;a.sector_related=true;daily[r[osector]][pit->second].push_back(std::move(a));++cache_hits;
    }
    std::filesystem::create_directories(output_dir);
    for(const char* sector:sectors){std::ifstream in(market_dir/(std::string(sector)+".csv"));Row h=read_csv(in);auto d=col(h,"date");std::ofstream out(output_dir/(std::string(sector)+".csv"));for(std::size_t i=0;i<h.size();++i){if(i)out<<',';out<<csv_escape(h[i]);}out<<'\n';const auto& dates=market_dates[sector]; std::map<std::string,std::string> next_session; for(std::size_t j=0;j+1<dates.size();++j)next_session[dates[j]]=dates[j+1]; for(Row r=read_csv(in);!r.empty();r=read_csv(in)){auto date=r.at(d);auto ni=next_session.find(date);auto cutoff=preopen_cutoff_ms(ni==next_session.end()?date:ni->second);auto result=arrakis::news::aggregate_daily(date,cutoff,std::move(daily[sector][date]));for(std::size_t i=0;i<r.size();++i){if(i)out<<',';if(i>=10&&i<37)out<<std::setprecision(9)<<result.values[i-10];else out<<csv_escape(r[i]);}out<<'\n';}}
    std::ifstream cache_manifest_in(cache/"manifest.json");
    std::ostringstream cache_manifest_buffer; cache_manifest_buffer<<cache_manifest_in.rdbuf();
    const std::string cache_manifest=cache_manifest_buffer.str();
    constexpr std::string_view limit_key{"\"input_limit_per_cache_run\":"};
    constexpr std::string_view sampling_key{"\"input_sampling\":"};
    const auto limit_marker=cache_manifest.find(limit_key);
    const auto sampling_marker=cache_manifest.find(sampling_key);
    std::string limit_value="unknown", sampling_value="unknown";
    if(limit_marker!=std::string::npos){auto start=cache_manifest.find_first_not_of(" \t",limit_marker+limit_key.size());auto end=cache_manifest.find_first_of(",\n",start);limit_value=cache_manifest.substr(start,end-start);}
    if(sampling_marker!=std::string::npos){auto start=cache_manifest.find('"',sampling_marker+sampling_key.size());if(start!=std::string::npos){++start;auto end=cache_manifest.find('"',start);if(end!=std::string::npos)sampling_value=cache_manifest.substr(start,end-start);}}
    std::ofstream manifest(output_dir/"manifest.json");
    manifest<<"{\n  \"aggregation_version\": \""<<arrakis::news::kFinbertDailyAggregationVersion
            <<"\",\n  \"cache_input_limit_policy\": \""
            <<limit_value
            <<"\",\n  \"cache_sampling_policy\": \""
            <<sampling_value
            <<"\",\n  \"cache_rows\": "<<outputs.size()<<",\n  \"occurrence_rows\": "<<occurrence_count
            <<",\n  \"occurrences_with_cache_and_membership\": "<<cache_hits
            <<",\n  \"normalized_source_sha256\": \""<<sha256_file(source)
            <<"\",\n  \"cache_index_sha256\": \""<<sha256_file(cache/"index.csv")
            <<"\",\n  \"feature_names_sha256\": \""<<arrakis::news::combined_feature_names_sha256()<<"\",\n  \"datasets\": {";
    for(std::size_t i=0;i<sectors.size();++i){if(i)manifest<<',';manifest<<"\n    \""<<sectors[i]<<"\": \""<<sha256_file(output_dir/(std::string(sectors[i])+".csv"))<<"\"";}
    manifest<<"\n  }\n}\n";
    std::cout<<"built 11 sector CSVs; cache_rows="<<outputs.size()<<" occurrence_rows="<<occurrence_count<<" matched_occurrences="<<cache_hits<<"\n";return 0;
} catch(const std::exception& e){std::cerr<<"error: "<<e.what()<<'\n';return 1;}
