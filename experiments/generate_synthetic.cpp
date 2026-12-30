#include <boost/json.hpp>

#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
std::uint64_t parse(const char* s, const char* name) {
  std::uint64_t n{}; const std::string v(s);
  auto r = std::from_chars(v.data(), v.data() + v.size(), n);
  if (r.ec != std::errc{} || r.ptr != v.data() + v.size()) throw std::invalid_argument(std::string("invalid ") + name);
  return n;
}
std::uint64_t mix(std::uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL; x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL; return x ^ (x >> 31U);
}
}
int main(int argc, char** argv) { try {
  if (argc < 2) { std::cerr << "usage: arrakis-generate-synthetic OUTPUT.jsonl [unique-occurrences=100000] [symbols=16] [candidate-repeat-every=100] [seed=20261203] [duration-ms=900000] [delivery-repeat-every=50]\n"; return 2; }
  const std::uint64_t count = argc > 2 ? parse(argv[2], "unique-occurrences") : 100000;
  const std::uint64_t symbols = argc > 3 ? parse(argv[3], "symbols") : 16;
  const std::uint64_t candidate_every = argc > 4 ? parse(argv[4], "candidate-repeat-every") : 100;
  const std::uint64_t seed = argc > 5 ? parse(argv[5], "seed") : 20261203;
  const std::uint64_t duration = argc > 6 ? parse(argv[6], "duration-ms") : 900000;
  const std::uint64_t delivery_every = argc > 7 ? parse(argv[7], "delivery-repeat-every") : 50;
  if (count == 0 || count > 5'000'000 || symbols == 0 || symbols > 10000 || duration == 0 || duration > 30ULL*24*60*60*1000)
    throw std::invalid_argument("synthetic generator parameter outside bounds");
  std::ofstream out(argv[1]); if (!out) throw std::runtime_error("cannot open output");
  const std::uint64_t base = (1'700'000'000'000ULL/60000ULL)*60000ULL;
  std::uint64_t sequence=0, candidate_repeats=0, delivery_repeats=0;
  auto emit = [&](std::uint64_t i, bool same_content_new_occurrence, bool same_occurrence_delivery) {
    const auto offset=i*duration/count, lag=mix(seed^i)%5001, event=base+(offset>lag?offset-lag:0);
    const auto si=(symbols==1||i%2==0)?0:1+mix(seed+i*17U)%(symbols-1);
    const std::string symbol=si==0?"XLK":"SYM"+std::to_string(si);
    const auto id="synthetic-candidate-"+std::to_string(i);
    const double price=100.0+static_cast<double>(i%1000)/1000.0, volume=1.0+static_cast<double>(i%7);
    const std::string occurrence="seed-"+std::to_string(seed)+":trade:"+std::to_string(i);
    boost::json::object row{{"type","trade"},{"occurrence_id",occurrence},{"symbol",symbol},{"event_id",id},
      {"event_time_ms",event},{"receive_monotonic_ns",sequence*1'000'000ULL},{"price",price},{"volume",volume},{"input_ordinal",sequence}};
    if (same_content_new_occurrence) { row["occurrence_id"]="seed-"+std::to_string(seed)+":candidate-repeat:"+std::to_string(i); ++candidate_repeats; }
    if (same_occurrence_delivery) ++delivery_repeats;
    out<<boost::json::serialize(row)<<'\n'; ++sequence;
  };
  for(std::uint64_t i=0;i<count;++i) {
    emit(i,false,false);
    if(candidate_every && (i+1)%candidate_every==0) emit(i,true,false);
    if(delivery_every && (i+1)%delivery_every==0) emit(i,false,true);
  }
  out.close(); if(!out) throw std::runtime_error("failed writing generated workload");
  std::cout<<boost::json::serialize(boost::json::object{{"source_label","synthetic"},{"unique_occurrences",count},
    {"delivery_records",sequence},{"distinct_content_candidate_repeats",candidate_repeats},
    {"same_occurrence_redeliveries",delivery_repeats},{"symbol_count",symbols},{"hot_symbol","XLK"},{"seed",seed},
    {"event_time_span_ms",duration},{"arrival_spacing_ns",1'000'000},{"event_time_lateness_jitter_max_ms",5000},{"path",argv[1]}})<<'\n';
  return 0;
} catch(const std::exception& e) { std::cerr<<"generator-error: "<<e.what()<<'\n'; return 1; }}
