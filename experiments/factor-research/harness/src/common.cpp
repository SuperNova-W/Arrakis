#include "common.hpp"

#include <openssl/evp.h>

#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <numeric>
#include <sstream>
#include <stdexcept>

using namespace std::chrono;

namespace factor {
std::vector<std::string> csv(std::string_view s) {
 std::vector<std::string> out; std::string cur; bool q=false;
 for(std::size_t i=0;i<s.size();++i){char c=s[i];if(c=='"'){if(q&&i+1<s.size()&&s[i+1]=='"'){cur+='"';++i;}else q=!q;}else if(c==','&&!q){out.push_back(cur);cur.clear();}else cur+=c;}
 out.push_back(cur); return out;
}
std::vector<std::string> tsv(std::string_view s) {
 std::vector<std::string> out;
 std::stringstream in{std::string{s}};
 std::string value;
 while (std::getline(in, value, '\t')) out.push_back(value);
 return out;
}
void require(bool ok,const std::string& msg){if(!ok)throw std::runtime_error(msg);}
std::string sha256(const fs::path& p){std::ifstream f(p,std::ios::binary);require(bool(f),"cannot hash "+p.string());EVP_MD_CTX* raw=EVP_MD_CTX_new();require(raw!=nullptr,"SHA256 context allocation failed");std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(raw,EVP_MD_CTX_free);require(EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"SHA256 init failed");std::array<char,32768>b{};while(f){f.read(b.data(),static_cast<std::streamsize>(b.size()));auto n=f.gcount();if(n>0)require(EVP_DigestUpdate(ctx.get(),b.data(),static_cast<std::size_t>(n))==1,"SHA256 update failed");}std::array<unsigned char,EVP_MAX_MD_SIZE> h{};unsigned int len=0;require(EVP_DigestFinal_ex(ctx.get(),h.data(),&len)==1,"SHA256 final failed");std::ostringstream o;o<<std::hex<<std::setfill('0');for(unsigned int i=0;i<len;++i)o<<std::setw(2)<<static_cast<unsigned>(h[i]);return o.str();}
std::string date_of(std::int64_t seconds){const sys_days d=floor<days>(sys_seconds{std::chrono::seconds{seconds}});const year_month_day y{d};std::ostringstream o;o<<std::setfill('0')<<std::setw(4)<<int(y.year())<<'-'<<std::setw(2)<<unsigned(y.month())<<'-'<<std::setw(2)<<unsigned(y.day());return o.str();}
double mean(const std::vector<double>& x,std::size_t a,std::size_t b){if(b<a)return NAN;return std::accumulate(x.begin()+static_cast<std::ptrdiff_t>(a),x.begin()+static_cast<std::ptrdiff_t>(b+1),0.0)/static_cast<double>(b-a+1);}
double sd(const std::vector<double>& x,std::size_t a,std::size_t b){if(b<=a)return NAN;const double m=mean(x,a,b);double s=0;for(std::size_t j=a;j<=b;++j)s+=(x[j]-m)*(x[j]-m);return std::sqrt(s/static_cast<double>(b-a));}

void require_not_late(std::string_view date, std::string_view what) {
  if (date > cutoff) {
    throw std::runtime_error(std::string(what) + " dated after " + std::string(cutoff) + ": " +
                             std::string(date));
  }
}
}  // namespace factor
