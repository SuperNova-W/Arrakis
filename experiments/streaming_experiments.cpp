#include <boost/json.hpp>
#include <openssl/evp.h>
#include "capture_replay.hpp"
#include "arrakis/market/normalization.hpp"
#include "arrakis/bar_aggregator/aggregation.hpp"
#include "arrakis/streaming/watermark.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory_resource>
#include <random>
#include <numeric>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Input JSONL contract is shared with beam_oracle: {"type":"trade","occurrence_id", "symbol",
// "event_id","event_time_ms","receive_monotonic_ns","price","volume"} and
// {"type":"watermark","symbol","watermark_ms","receive_monotonic_ns"}.
// A content-derived event_id is only a candidate duplicate key; occurrence_id is always distinct.
namespace {
using boost::json::object;
struct Trade { std::string occurrence, symbol, id; std::uint64_t event{}, receive{}, ordinal{}; double price{}, volume{};
 std::uint64_t source_receive{},received_unix_ms{};std::string source_domain; };
struct Progress { std::string symbol; std::uint64_t watermark{}, receive{}; bool terminal{}; };
std::uint64_t u64(const object& o, const char* k) {
    const auto& v=o.at(k); if(v.is_uint64()) return v.as_uint64();
    if(v.is_int64() && v.as_int64()>=0) return static_cast<std::uint64_t>(v.as_int64());
    throw std::runtime_error(std::string("invalid integer: ")+k);
}
std::string str(const object& o, const char* k) { return std::string(o.at(k).as_string()); }
double num(const object& o,const char* k) { return o.at(k).to_number<double>(); }
std::string checksum(const std::string& data) {
  std::array<unsigned char,EVP_MAX_MD_SIZE> b{}; unsigned int n{};
  EVP_Digest(data.data(),data.size(),b.data(),&n,EVP_sha256(),nullptr);
  constexpr char h[]="0123456789abcdef"; std::string out; for(unsigned i=0;i<n;++i){out+=h[b[i]>>4];out+=h[b[i]&15];} return out;
}
std::string pct(std::vector<std::uint64_t> a,double p) {
  if(a.empty()) return "null"; std::sort(a.begin(),a.end());
  const auto rank=static_cast<std::size_t>(std::ceil(p*static_cast<double>(a.size()))-1.0);
  return std::to_string(a[std::min(a.size()-1,rank)]);
}
boost::json::value percentile_json(const std::vector<std::uint64_t>& values,double p) { if(values.empty())return nullptr;const auto text=pct(values,p);return std::stoull(text); }
std::vector<Trade> trades,delivery_rows; std::vector<Progress> progress;
std::uint64_t candidate_repeat_occurrences{};
struct Step { bool is_progress{}; Trade trade; Progress watermark; };
std::vector<Step> steps;
std::vector<Step> delivery_steps;
std::string source_checksum;
std::string source_clock_domain;
std::string checksum_label(const std::string& raw){return source_checksum.empty()?checksum(raw):source_checksum;}
std::string make_key(const std::string& symbol,const std::string& id){std::string k=symbol;k.push_back('\0');k+=id;return k;}
std::uint64_t stable_hash(std::string_view text,std::uint64_t seed){std::uint64_t h=14695981039346656037ULL^seed;for(char raw:text){const auto c=static_cast<unsigned char>(raw);h^=c;h*=1099511628211ULL;}return h;}
class CountingResource final:public std::pmr::memory_resource{
 public:std::size_t current{},peak{},total{};
 private:
  void* do_allocate(std::size_t bytes,std::size_t alignment) override{void*p=std::pmr::new_delete_resource()->allocate(bytes,alignment);current+=bytes;total+=bytes;peak=std::max(peak,current);return p;}
  void do_deallocate(void*p,std::size_t bytes,std::size_t alignment) override{current-=bytes;std::pmr::new_delete_resource()->deallocate(p,bytes,alignment);}
  bool do_is_equal(const std::pmr::memory_resource&other)const noexcept override{return this==&other;}
};
void read(const std::string& path,std::string& raw) {
 std::ifstream f(path); if(!f) throw std::runtime_error("cannot open input");
 std::string line; std::map<std::string,std::string> occ;std::uint64_t previous_receive=0;
 std::size_t count=0;while(std::getline(f,line)){raw+=line+"\n";if(raw.size()>256U*1024U*1024U)throw std::runtime_error("input exceeds 256 MiB limit");if(++count>5'000'000U)throw std::runtime_error("input exceeds 5,000,000 row limit");auto v=boost::json::parse(line).as_object();
  if(str(v,"type")=="trade"){Trade t{str(v,"occurrence_id"),str(v,"symbol"),str(v,"event_id"),u64(v,"event_time_ms"),u64(v,"receive_monotonic_ns"),count,num(v,"price"),num(v,"volume"),0,0,{}};t.source_receive=v.if_contains("source_receive_monotonic_ns")?u64(v,"source_receive_monotonic_ns"):t.receive;t.received_unix_ms=v.if_contains("received_timestamp_unix_ms")?u64(v,"received_timestamp_unix_ms"):t.receive/1'000'000ULL;t.source_domain=v.if_contains("source_clock_domain")?str(v,"source_clock_domain"):source_clock_domain;if(t.receive<previous_receive)throw std::runtime_error("receive monotonic time regressed in input order");previous_receive=t.receive;if(t.occurrence.empty()||t.symbol.empty()||t.id.empty()||!std::isfinite(t.price)||!std::isfinite(t.volume)||t.price<=0||t.volume<0)throw std::runtime_error("trade record has invalid identity or values");delivery_rows.push_back(t);delivery_steps.push_back({false,t,{}});auto payload=v;payload.erase("receive_monotonic_ns");payload.erase("input_ordinal");const auto canonical=boost::json::serialize(payload);auto [it,inserted]=occ.emplace(t.occurrence,canonical);if(!inserted){if(it->second!=canonical)throw std::runtime_error("repeated occurrence_id has conflicting canonical trade payload");continue;}trades.push_back(t);steps.push_back({false,t,{}});}
  else if(str(v,"type")=="watermark"){Progress p{str(v,"symbol"),u64(v,"watermark_ms"),u64(v,"receive_monotonic_ns"),v.if_contains("terminal")&&v.at("terminal").is_bool()&&v.at("terminal").as_bool()};if(p.receive<previous_receive)throw std::runtime_error("receive monotonic time regressed in input order");previous_receive=p.receive;progress.push_back(p);steps.push_back({true,{},p});delivery_steps.push_back({true,{},p});}
  else throw std::runtime_error("unknown input type");
 }
 if(trades.empty()) throw std::runtime_error("input has no trades");
}
void read_capture(const std::string& path,std::string& raw,std::string& source) {
 const auto capture=arrakis::capture::read_capture(path);
 source=capture.source=="synthetic"?"synthetic":"real_captured_replay";
 source_clock_domain="capture-session:"+capture.session_id;
 source_checksum=capture.sha256;
 for(const auto& frame:capture.records){
  const auto normalized=arrakis::market::normalize_finnhub_frame(frame.raw_frame,"finnhub",capture.session_id,
      frame.record_index,frame.frame_index,static_cast<std::uint64_t>(frame.receive_unix_ns/1'000'000));
  for(const auto&t:normalized){
  Trade row{t.source_occurrence_id,t.symbol,t.event_id,t.source_timestamp_unix_ms,
      static_cast<std::uint64_t>(frame.receive_monotonic_ns),trades.size()+1,t.price,t.volume,
      static_cast<std::uint64_t>(frame.receive_monotonic_ns),static_cast<std::uint64_t>(frame.receive_unix_ns/1'000'000),
      "capture-session:"+capture.session_id};
   if(!std::isfinite(row.price)||!std::isfinite(row.volume)||row.price<=0||row.volume<0)throw std::runtime_error("production parser returned invalid normalized trade");
   trades.push_back(row);delivery_rows.push_back(row);steps.push_back({false,row,{}});delivery_steps.push_back({false,row,{}});
   boost::json::object value{{"type","trade"},{"occurrence_id",row.occurrence},{"symbol",row.symbol},
      {"event_id",row.id},{"event_time_ms",row.event},{"receive_monotonic_ns",row.receive},{"source_receive_monotonic_ns",row.source_receive},{"source_clock_domain",row.source_domain},{"input_ordinal",row.ordinal},
      {"price",row.price},{"volume",row.volume}};
   raw+=boost::json::serialize(value)+"\n";
  }
 }
 if(trades.empty())throw std::runtime_error("capture has no Finnhub trade frames");
}
struct Run { double lateness{}; std::uint64_t accepted{}, late{}, duplicates{}, complete{}, finalized_contributions{}, expected_finalized_contributions{},live_finalized_contributions{},right_censored_trade_contributions{},right_censored_windows{},idle_promotions{},idle_resume_late{}; std::vector<std::uint64_t> delay_before_terminal_eos,delay_after_terminal_eos; std::vector<std::string> bars,bars_5m; std::vector<std::string> late_occurrences; };
Run aggregate(double allowance_s,bool use_explicit_progress=false,std::string_view watermark_policy="fixed-lag",std::uint64_t idle_timeout_ms=1000,bool terminal_eos=false,std::string_view source_clock_domain_value={}) {
 Run r;r.lateness=allowance_s;
 arrakis::bar_aggregator::BarAggregator aggregator(60,0,15,std::chrono::milliseconds(1),std::max<std::size_t>(trades.size()+1,1));
 const auto policy=watermark_policy=="feed-idleness"?arrakis::streaming::WatermarkCandidate::Policy::feed_idleness:arrakis::streaming::WatermarkCandidate::Policy::fixed_event_time_lag;
 const std::string policy_clock_domain=std::string(source_clock_domain_value);
 arrakis::streaming::WatermarkCandidate watermark_candidate({policy,static_cast<std::uint64_t>(allowance_s*1000.0),idle_timeout_ms*1'000'000ULL,policy_clock_domain});
 std::map<std::string,std::uint64_t> max_event,receive_by_occurrence,final_watermark,last_receive_by_symbol;
 std::set<std::string> idle_promoted;
 std::uint64_t global_receive_high{};
 bool terminal_eos_emitting=false;
 auto emit=[&](const std::vector<arrakis::bar_aggregator::MarketBar>& bars,std::uint64_t receive){
  for(const auto&b:bars){++r.complete;r.finalized_contributions+=b.trade_count;std::uint64_t latest_receive=0;
   for(const auto&id:b.trade_event_ids){auto it=receive_by_occurrence.find(id.event_id);if(it!=receive_by_occurrence.end())latest_receive=std::max(latest_receive,it->second);}
   auto& delay_sink=terminal_eos_emitting? r.delay_after_terminal_eos : r.delay_before_terminal_eos;
   delay_sink.push_back(receive>=latest_receive?receive-latest_receive:0);
   const auto start=static_cast<std::uint64_t>(b.bar_start.time_since_epoch().count());
   boost::json::array ids;for(const auto&id:b.trade_event_ids)ids.emplace_back(id.event_id);
   boost::json::object row{{"bar_id",b.event_id},{"symbol",b.symbol},{"interval",b.interval},{"window_start_ms",start},{"window_end_ms",static_cast<std::uint64_t>(b.bar_end.time_since_epoch().count())},
      {"open",b.open},{"high",b.high},{"low",b.low},{"close",b.close},{"volume",b.volume},{"trade_count",b.trade_count},
      {"first_trade_time_ms",static_cast<std::uint64_t>(b.first_trade_time.time_since_epoch().count())},{"last_trade_time_ms",static_cast<std::uint64_t>(b.last_trade_time.time_since_epoch().count())},
      {"source_min_received_timestamp_unix_ms",b.source_min_received_timestamp_unix_ms},{"source_max_received_timestamp_unix_ms",b.source_max_received_timestamp_unix_ms},{"trade_event_ids",std::move(ids)}};
   auto& sink=b.interval=="5m"?r.bars_5m:r.bars;sink.push_back(boost::json::serialize(row));
  }
  for(const auto&b:aggregator.drainCompletedFiveMinuteBars()){
   const auto start=static_cast<std::uint64_t>(b.bar_start.time_since_epoch().count());boost::json::array ids;for(const auto&id:b.trade_event_ids)ids.emplace_back(id.event_id);
   boost::json::object row{{"bar_id",b.event_id},{"symbol",b.symbol},{"interval",b.interval},{"window_start_ms",start},{"window_end_ms",static_cast<std::uint64_t>(b.bar_end.time_since_epoch().count())},
      {"open",b.open},{"high",b.high},{"low",b.low},{"close",b.close},{"volume",b.volume},{"trade_count",b.trade_count},
      {"first_trade_time_ms",static_cast<std::uint64_t>(b.first_trade_time.time_since_epoch().count())},{"last_trade_time_ms",static_cast<std::uint64_t>(b.last_trade_time.time_since_epoch().count())},
      {"source_min_received_timestamp_unix_ms",b.source_min_received_timestamp_unix_ms},{"source_max_received_timestamp_unix_ms",b.source_max_received_timestamp_unix_ms},{"trade_event_ids",std::move(ids)}};
   r.bars_5m.push_back(boost::json::serialize(row));
  }
 };
 for(const auto&step:steps){
  if(step.is_progress){if(use_explicit_progress){const auto wm=step.watermark.terminal?std::numeric_limits<std::uint64_t>::max():step.watermark.watermark;final_watermark[step.watermark.symbol]=std::max(final_watermark[step.watermark.symbol],wm);emit(aggregator.advanceWatermarkForSymbol(step.watermark.symbol,wm),step.watermark.receive);}continue;}
  const auto&t=step.trade;
  if(!use_explicit_progress) {
   global_receive_high=std::max(global_receive_high,t.receive);
   const auto clock_domain=t.source_domain.empty()?policy_clock_domain:t.source_domain;
   if(!clock_domain.empty()) {
    const auto checkpoint=watermark_candidate.snapshot();
    if(!checkpoint.source_clock_domain.empty()&&checkpoint.source_clock_domain!=clock_domain)
     watermark_candidate.rebase_source_clock_domain(clock_domain);
   }
   const auto policy_receive=t.source_domain.empty()?t.receive:t.source_receive;
   const auto advances=watermark_candidate.on_trade(t.symbol,t.event,policy_receive,clock_domain,!clock_domain.empty());
   for(const auto&advance:advances){
    if(advance.reason==arrakis::streaming::WatermarkCandidate::Advance::Reason::feed_idleness){idle_promoted.insert(advance.symbol);++r.idle_promotions;}
    auto&current=final_watermark[advance.symbol];if(advance.watermark_ms>current){current=advance.watermark_ms;emit(aggregator.advanceWatermarkForSymbol(advance.symbol,current),t.receive);}
   }
  }
  arrakis::market::NormalizedTrade normalized;
  normalized.source="capture";normalized.symbol=t.symbol;normalized.event_id=t.occurrence;
  normalized.source_occurrence_id=t.occurrence;normalized.price=t.price;normalized.volume=t.volume;
  normalized.source_timestamp_unix_ms=t.event;normalized.received_timestamp_unix_ms=t.received_unix_ms;
  receive_by_occurrence.try_emplace(t.occurrence,t.receive);
  last_receive_by_symbol[t.symbol]=t.receive;
  const auto before_dup=aggregator.duplicate_count();const auto before_late=aggregator.late_count();
  (void)aggregator.onTrade(normalized);
  if(aggregator.duplicate_count()!=before_dup){++r.duplicates;continue;}
  if(aggregator.late_count()!=before_late){++r.late;if(idle_promoted.contains(t.symbol))++r.idle_resume_late;r.late_occurrences.push_back(t.occurrence);(void)aggregator.drainLateTrades();continue;}
  ++r.accepted;max_event[t.symbol]=std::max(max_event[t.symbol],t.event);
 }
 r.live_finalized_contributions=r.finalized_contributions;
 std::set<std::pair<std::string,std::uint64_t>> censored_windows;
 for(const auto&t:trades){const auto w=final_watermark.find(t.symbol);const auto window_end=(t.event/60000)*60000+60000;if(w!=final_watermark.end()&&window_end<=w->second)++r.expected_finalized_contributions;else{++r.right_censored_trade_contributions;censored_windows.emplace(t.symbol,window_end);}}
 r.right_censored_windows=censored_windows.size();
 if(!use_explicit_progress&&terminal_eos){
  std::uint64_t receive=global_receive_high;for(const auto&[_,last]:last_receive_by_symbol)receive=std::max(receive,last);receive+=1'000'000ULL;
  terminal_eos_emitting=true;
  for(const auto&[symbol,high]:max_event){const auto end=(high/60000)*60000+60000;const auto wm=std::max(final_watermark[symbol],end);final_watermark[symbol]=wm;emit(aggregator.advanceWatermarkForSymbol(symbol,wm),receive);}
 }
 return r;
}
void dedup(const std::string& raw,const std::string& source,double replay_factor,std::uint64_t ttl,std::size_t bits_per_event,std::size_t query_count,std::size_t epoch_slices) {
 constexpr std::uint64_t bloom_seed=0x9e3779b97f4a7c15ULL;
 const std::size_t epoch_count=epoch_slices+1U;
 const std::uint64_t epoch_ms=(ttl+epoch_slices-1U)/epoch_slices;
 const std::size_t cumulative_bits=std::max<std::size_t>(64,trades.size()*bits_per_event);
 std::vector<std::uint64_t> cumulative((cumulative_bits+63U)/64U);
 auto hashes=[&](const std::string& key,std::size_t bit_count){auto h1=stable_hash(key,bloom_seed);auto h2=stable_hash(key,bloom_seed^0xd6e8feb86659fd93ULL)|1ULL;return std::pair<std::size_t,std::size_t>{static_cast<std::size_t>(h1%bit_count),static_cast<std::size_t>(h2%bit_count)};};
 auto maybe=[&](const std::vector<std::uint64_t>& bits,std::size_t bit_count,const std::string& key){const auto[a,b]=hashes(key,bit_count);return (bits[a/64U]>>(a%64U)&1U)&&(bits[b/64U]>>(b%64U)&1U);};
 auto insert_bits=[&](std::vector<std::uint64_t>& bits,std::size_t bit_count,const std::string& key){const auto[a,b]=hashes(key,bit_count);bits[a/64U]|=1ULL<<(a%64U);bits[b/64U]|=1ULL<<(b%64U);};
 struct EpochBucket{std::uint64_t epoch{std::numeric_limits<std::uint64_t>::max()};std::vector<std::uint64_t> bits;};
 struct EpochBloom{std::size_t bit_count{};std::vector<EpochBucket> buckets;};
 std::map<std::string,std::size_t> symbol_events;for(const auto&t:trades)++symbol_events[t.symbol];
 std::map<std::string,EpochBloom> epoch_filters;
 for(const auto&[symbol,n]:symbol_events){const auto per_epoch=(n+epoch_slices-1U)/epoch_slices;
  const auto bucket_bits=std::max<std::size_t>(64,per_epoch*bits_per_event*2);
  auto& filter=epoch_filters[symbol];filter.bit_count=bucket_bits;filter.buckets.resize(epoch_count);
  for(auto&bucket:filter.buckets)bucket.bits.assign((bucket_bits+63U)/64U,0);
 }
 CountingResource exact_resource,index_resource,history_resource;
 std::pmr::unordered_set<std::pmr::string> exact(&exact_resource);std::pmr::set<std::pmr::string,std::less<>> ever_seen(&history_resource);
 using ExpiryKey=std::pair<std::pmr::string,std::uint64_t>;
 std::pmr::multimap<ExpiryKey,std::pmr::string> expiry(&index_resource);
 std::map<std::string,std::uint64_t> high_event;
 std::uint64_t cumulative_positive=0,epoch_positive=0,confirmed=0,aged_repeat=0,unseen_positive=0,
   epoch_aged_repeat=0,epoch_unseen_positive=0,expired=0,epoch_false_negatives=0,stale_inputs=0;
 const auto started=std::chrono::steady_clock::now();
 for(const auto&t:delivery_rows){auto& high=high_event[t.symbol];high=std::max(high,t.event);
  auto it=expiry.lower_bound(ExpiryKey{std::pmr::string(t.symbol,&index_resource),0});
  while(it!=expiry.end()&&std::string_view(it->first.first)==t.symbol&&high>it->first.second&&high-it->first.second>ttl){
   std::pmr::string probe(it->second,&exact_resource);if(exact.erase(probe))++expired;it=expiry.erase(it);
  }
  const auto k=make_key(t.symbol,t.occurrence);const bool cumulative_maybe=maybe(cumulative,cumulative_bits,k);
  auto& filter=epoch_filters.at(t.symbol);const auto high_epoch=high/epoch_ms;const auto event_epoch=t.event/epoch_ms;
  for(auto&bucket:filter.buckets)if(bucket.epoch!=std::numeric_limits<std::uint64_t>::max()&&high_epoch>bucket.epoch&&high_epoch-bucket.epoch>=epoch_count){std::fill(bucket.bits.begin(),bucket.bits.end(),0);bucket.epoch=std::numeric_limits<std::uint64_t>::max();}
  const bool stale=high>t.event&&high-t.event>ttl;if(stale)++stale_inputs;
  if(!stale){auto&target=filter.buckets[event_epoch%epoch_count];if(target.epoch!=event_epoch){std::fill(target.bits.begin(),target.bits.end(),0);target.epoch=event_epoch;}}
  bool epoch_maybe=false;for(const auto&bucket:filter.buckets)if(bucket.epoch!=std::numeric_limits<std::uint64_t>::max()&&high_epoch>=bucket.epoch&&high_epoch-bucket.epoch<epoch_count&&maybe(bucket.bits,filter.bit_count,k)){epoch_maybe=true;break;}
  std::pmr::string probe(k,&exact_resource);const bool present=exact.contains(probe);
  if(cumulative_maybe){++cumulative_positive;if(present)++confirmed;else if(ever_seen.contains(std::string_view(k)))++aged_repeat;else ++unseen_positive;}
  if(epoch_maybe){++epoch_positive;if(present){}else if(ever_seen.contains(std::string_view(k)))++epoch_aged_repeat;else ++epoch_unseen_positive;}
  if(present&&!epoch_maybe)++epoch_false_negatives;
  if(!present&&!stale){exact.insert(std::move(probe));expiry.emplace(ExpiryKey{std::pmr::string(t.symbol,&index_resource),t.event},std::pmr::string(k,&index_resource));}
  ever_seen.emplace(std::pmr::string(k,&history_resource));
  insert_bits(cumulative,cumulative_bits,k);
  if(!stale){auto&target=filter.buckets[event_epoch%epoch_count];insert_bits(target.bits,filter.bit_count,k);}
 }
 const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count();
 std::uint64_t key_bytes=0;for(const auto&k:exact)key_bytes+=k.capacity();
 const double estimated_fpr=std::pow(1.0-std::exp(-2.0*static_cast<double>(exact.size())/static_cast<double>(cumulative_bits)),2.0);
 const double throughput=elapsed>0?static_cast<double>(delivery_rows.size())*1e9/static_cast<double>(elapsed):0.0;
 std::mt19937_64 rng(0x617272616b697332ULL);std::uint64_t cumulative_query_fp=0,epoch_query_fp=0;
 std::vector<std::string> symbols;for(const auto&[symbol,_]:epoch_filters)symbols.push_back(symbol);
 for(std::size_t i=0;i<query_count;++i){const auto&symbol=symbols[i%symbols.size()];auto candidate=make_key(symbol,"UNSEEN:"+std::to_string(rng()));while(ever_seen.contains(std::string_view(candidate)))candidate=make_key(symbol,"UNSEEN:"+std::to_string(rng()));
  if(maybe(cumulative,cumulative_bits,candidate))++cumulative_query_fp;
  const auto high_it=high_event.find(symbol);if(high_it!=high_event.end()){const auto high_epoch=high_it->second/epoch_ms;const auto&filter=epoch_filters.at(symbol);
   for(const auto&bucket:filter.buckets)if(bucket.epoch!=std::numeric_limits<std::uint64_t>::max()&&high_epoch>=bucket.epoch&&high_epoch-bucket.epoch<epoch_count&&maybe(bucket.bits,filter.bit_count,candidate)){++epoch_query_fp;break;}}
 }
 std::size_t epoch_bit_bytes=0,epoch_descriptor_bytes=0,epoch_requested_bits=0,epoch_effective_bits=0;
 for(const auto&[_,filter]:epoch_filters){epoch_descriptor_bytes+=filter.buckets.capacity()*sizeof(EpochBucket);for(const auto&bucket:filter.buckets){epoch_bit_bytes+=bucket.bits.capacity()*sizeof(std::uint64_t);epoch_requested_bits+=filter.bit_count;epoch_effective_bits+=bucket.bits.capacity()*sizeof(std::uint64_t)*8U;}}
 std::cout<<"{\"kind\":\"dedup_experiment\",\"execution_mode\":\"offline_trace_simulation\",\"latency_basis\":\"recorded receive monotonic deltas; no pacing\",\"source_label\":\""<<source<<"\",\"declared_replay_factor\":"<<replay_factor<<",\"replay_factor_applied\":false,\"input_sha256\":\""<<checksum_label(raw)<<"\",\"delivery_records\":"<<delivery_rows.size()<<",\"unique_capture_occurrences\":"<<trades.size()<<",\"candidate_content_repeat_occurrences_distinct_IDs\":"<<candidate_repeat_occurrences<<",\"exact_keys_retained\":"<<exact.size()<<",\"exact_set_owned_allocated_bytes_current\":"<<exact_resource.current<<",\"exact_set_owned_allocated_bytes_peak\":"<<exact_resource.peak<<",\"exact_set_owned_total_allocated_bytes\":"<<exact_resource.total<<",\"expiry_index_owned_allocated_bytes_current\":"<<index_resource.current<<",\"expiry_index_owned_allocated_bytes_peak\":"<<index_resource.peak<<",\"exact_plus_expiry_current_allocated_bytes\":"<<exact_resource.current+index_resource.current<<",\"diagnostic_history_owned_allocated_bytes_current\":"<<history_resource.current<<",\"diagnostic_history_owned_allocated_bytes_peak\":"<<history_resource.peak<<",\"exact_active_expiry_and_history_total_current_allocated_bytes\":"<<exact_resource.current+index_resource.current+history_resource.current<<",\"exact_key_string_capacity_bytes_only\":"<<key_bytes<<",\"cumulative_bloom_requested_bits\":"<<delivery_rows.size()*bits_per_event<<",\"cumulative_bloom_actual_bits\":"<<cumulative.size()*sizeof(std::uint64_t)*8U<<",\"cumulative_bloom_bytes\":"<<cumulative.capacity()*sizeof(std::uint64_t)<<",\"cumulative_bloom_expiration\":\"none\",\"cumulative_bloom_bits_per_delivery_record_requested\":"<<static_cast<double>(delivery_rows.size()*bits_per_event)/static_cast<double>(delivery_rows.size())<<",\"cumulative_bloom_bits_per_unique_occurrence_actual\":"<<static_cast<double>(cumulative.size()*sizeof(std::uint64_t)*8U)/static_cast<double>(trades.size())<<",\"cumulative_bloom_theoretical_fpr_approx\":"<<estimated_fpr<<",\"cumulative_bloom_seeded_unseen_query_fp\":"<<cumulative_query_fp<<",\"epoch_bloom_slices\":"<<epoch_slices<<",\"epoch_bloom_bucket_count\":"<<epoch_count<<",\"epoch_bloom_epoch_ms\":"<<epoch_ms<<",\"epoch_bloom_max_expiration_slack_ms\":"<<epoch_ms<<",\"epoch_bloom_requested_bits\":"<<epoch_requested_bits<<",\"epoch_bloom_actual_bits\":"<<epoch_effective_bits<<",\"epoch_bloom_bit_storage_bytes\":"<<epoch_bit_bytes<<",\"epoch_bloom_bucket_descriptor_bytes\":"<<epoch_descriptor_bytes<<",\"epoch_bloom_requested_bits_per_unique_occurrence\":"<<static_cast<double>(epoch_requested_bits)/static_cast<double>(trades.size())<<",\"epoch_bloom_actual_bits_per_unique_occurrence\":"<<static_cast<double>(epoch_effective_bits)/static_cast<double>(trades.size())<<",\"epoch_bloom_seeded_unseen_query_fp\":"<<epoch_query_fp<<",\"seeded_unseen_query_count\":"<<query_count<<",\"seeded_unseen_query_fpr_cumulative\":"<<(query_count?static_cast<double>(cumulative_query_fp)/static_cast<double>(query_count):0.0)<<",\"seeded_unseen_query_fpr_epoch\":"<<(query_count?static_cast<double>(epoch_query_fp)/static_cast<double>(query_count):0.0)<<",\"cumulative_maybe_duplicate_occurrences\":"<<cumulative_positive<<",\"epoch_maybe_duplicate_occurrences\":"<<epoch_positive<<",\"confirmed_active_occurrence_redeliveries\":"<<confirmed<<",\"expired_occurrence_replays\":"<<aged_repeat<<",\"epoch_expired_occurrence_replays\":"<<epoch_aged_repeat<<",\"unseen_occurrence_bloom_positives_cumulative\":"<<unseen_positive<<",\"unseen_occurrence_bloom_positives_epoch\":"<<epoch_unseen_positive<<",\"active_ttl_bloom_false_negatives_epoch\":"<<epoch_false_negatives<<",\"stale_event_time_inputs\":"<<stale_inputs<<",\"expired_exact_occurrence_ids\":"<<expired<<",\"insertion_failures\":0,\"processing_elapsed_ns\":"<<elapsed<<",\"combined_exact_and_filters_events_per_second\":"<<throughput<<",\"hash_seed\":"<<bloom_seed<<",\"query_seed\":7018133208656352050,\"ttl_ms\":"<<ttl<<",\"bits_per_event_requested\":"<<bits_per_event<<",\"mode\":\"diagnostic only; active filter positives exact-confirmed; occurrence identity is the decision key\"}\n";
}
}
int main(int argc,char**argv){try{
 if(argc<7){std::cerr<<"usage: arrakis-streaming-experiments (--input INPUT.jsonl --source synthetic|real_captured_replay | --capture FILE.arrcap) --output OUTPUT.jsonl --replay-factor N\n";return 2;}
 std::string input,capture_path,output,source,source_clock_domain_arg,mode="sweep",watermark_policy="fixed-lag";bool terminal_eos=false;std::uint64_t idle_timeout_ms=1000;double replay_factor=0,lateness_max=30,lateness_step=1,canonical_lag=5;std::uint64_t ttl_ms=900000;std::size_t bloom_bits_per_event=12,query_count=10000,bloom_epochs=16;
 for(int i=1;i<argc;i+=2){if(i+1>=argc)throw std::runtime_error("option missing value");std::string k=argv[i],v=argv[i+1];if(k=="--input")input=v;else if(k=="--capture")capture_path=v;else if(k=="--output")output=v;else if(k=="--source")source=v;else if(k=="--source-clock-domain")source_clock_domain_arg=v;else if(k=="--replay-factor")replay_factor=std::stod(v);else if(k=="--mode")mode=v;else if(k=="--watermark-policy")watermark_policy=v;else if(k=="--idle-timeout-ms")idle_timeout_ms=std::stoull(v);else if(k=="--terminal-eos"){if(v!="true"&&v!="false")throw std::runtime_error("--terminal-eos must be true or false");terminal_eos=(v=="true");}else if(k=="--lateness-max-s")lateness_max=std::stod(v);else if(k=="--lateness-step-s")lateness_step=std::stod(v);else if(k=="--canonical-lag-s")canonical_lag=std::stod(v);else if(k=="--dedup-ttl-ms")ttl_ms=std::stoull(v);else if(k=="--bloom-bits-per-event")bloom_bits_per_event=static_cast<std::size_t>(std::stoull(v));else if(k=="--bloom-fpr-queries")query_count=static_cast<std::size_t>(std::stoull(v));else if(k=="--bloom-epochs")bloom_epochs=static_cast<std::size_t>(std::stoull(v));else throw std::runtime_error("unknown option: "+k);}
 if(mode!="sweep"&&mode!="oracle")throw std::runtime_error("mode must be sweep or oracle");if(watermark_policy!="fixed-lag"&&watermark_policy!="feed-idleness")throw std::runtime_error("watermark policy must be fixed-lag or feed-idleness");if(idle_timeout_ms==0||idle_timeout_ms>3'600'000)throw std::runtime_error("idleness threshold outside 1..3600000ms");
 if((input.empty()==capture_path.empty())||output.empty())throw std::runtime_error("provide exactly one input or capture and an output");
 if(input.empty()&&!source.empty())throw std::runtime_error("capture provenance comes from its verified container header; do not override --source");
 if(!input.empty()&&source!="synthetic"&&source!="real_captured_replay")throw std::runtime_error("JSONL requires explicit --source synthetic or real_captured_replay");
 if(input.empty()&&!source_clock_domain_arg.empty())throw std::runtime_error("capture clock domain comes from the verified capture session header");
 if(!input.empty())source_clock_domain=source_clock_domain_arg;
 if(!std::isfinite(replay_factor)||replay_factor<=0)throw std::runtime_error("replay factor must be finite and positive");
 if(!std::isfinite(lateness_max)||lateness_max<0||lateness_max>86400||!std::isfinite(lateness_step)||lateness_step<=0||lateness_step>86400||!std::isfinite(canonical_lag)||canonical_lag<0||canonical_lag>86400)throw std::runtime_error("lateness values must be finite in 0..86400 seconds; step must be positive and <=86400");
 if(ttl_ms==0||bloom_bits_per_event==0||bloom_bits_per_event>1024||bloom_epochs==0||bloom_epochs>256)throw std::runtime_error("dedup TTL/bloom sizing is invalid");
 std::string raw;if(input.empty())read_capture(capture_path,raw,source);else {read(input,raw);source_checksum=checksum(raw);}
 if(mode=="sweep"&&watermark_policy=="feed-idleness"&&source_clock_domain.empty()&&
    std::any_of(trades.begin(),trades.end(),[](const Trade& trade){return trade.source_domain.empty();}))
  throw std::runtime_error("feed-idleness requires a source clock domain for every JSONL trade or --source-clock-domain");
 std::ofstream out(output);if(!out)throw std::runtime_error("cannot create output");
 std::ofstream canonical(output+(mode=="sweep"?".bars-5s.jsonl":".bars.jsonl"));if(!canonical)throw std::runtime_error("cannot create canonical bars output");
 std::ofstream canonical_5m(output+".bars-5m.jsonl");if(!canonical_5m)throw std::runtime_error("cannot create canonical five-minute bars output");
 std::map<std::string,std::uint64_t> per_symbol;std::map<std::string,std::uint64_t> high;
 std::vector<std::uint64_t> disorder, canonical_receive_gaps, delivery_receive_gaps;std::uint64_t previous_receive=0;
 for(const auto&step:steps){if(step.is_progress)continue;const auto&t=step.trade;if(previous_receive&&t.receive>=previous_receive)canonical_receive_gaps.push_back(t.receive-previous_receive);previous_receive=t.receive;
  auto& h=high[t.symbol];if(h>t.event)disorder.push_back(h-t.event);h=std::max(h,t.event);++per_symbol[t.symbol];}
 previous_receive=0;
 for(const auto&step:delivery_steps){const auto receive=step.is_progress?step.watermark.receive:step.trade.receive;if(previous_receive&&receive>=previous_receive)delivery_receive_gaps.push_back(receive-previous_receive);previous_receive=receive;}
 const auto hot=per_symbol.empty()?0:std::max_element(per_symbol.begin(),per_symbol.end(),[](auto&a,auto&b){return a.second<b.second;})->second;
 std::map<std::string,std::uint64_t> counts;for(const auto&t:trades)++counts[make_key(t.symbol,t.id)];std::uint64_t candidates=0;for(const auto&[k,n]:counts)if(n>1)candidates+=n-1;candidate_repeat_occurrences=candidates;const std::string trace_meta="\"execution_mode\":\"offline_trace_simulation\",\"latency_basis\":\"recorded receive monotonic deltas; input not paced\",\"declared_replay_factor\":"+std::to_string(replay_factor)+",\"replay_factor_applied\":false,";
 out<<"{\"kind\":\"event_disorder\","<<trace_meta<<"\"source_label\":\""<<source<<"\",\"input_sha256\":\""<<checksum_label(raw)<<"\",\"normalized_trade_jsonl_sha256\":\""<<checksum(raw)<<"\",\"canonical_unique_capture_occurrences\":"<<trades.size()<<",\"physical_delivery_rows\":"<<delivery_rows.size()<<",\"event_time_disorder_ms_p50\":"<<pct(disorder,.50)<<",\"event_time_disorder_ms_p95\":"<<pct(disorder,.95)<<",\"event_time_disorder_ms_p99\":"<<pct(disorder,.99)<<",\"canonical_source_occurrence_receive_gap_ns_p50\":"<<pct(canonical_receive_gaps,.50)<<",\"canonical_source_occurrence_receive_gap_ns_p95\":"<<pct(canonical_receive_gaps,.95)<<",\"canonical_source_occurrence_receive_gap_ns_p99\":"<<pct(canonical_receive_gaps,.99)<<",\"physical_delivery_receive_gap_ns_p50\":"<<pct(delivery_receive_gaps,.50)<<",\"physical_delivery_receive_gap_ns_p95\":"<<pct(delivery_receive_gaps,.95)<<",\"physical_delivery_receive_gap_ns_p99\":"<<pct(delivery_receive_gaps,.99)<<",\"maximum_symbol_canonical_occurrences\":"<<hot<<",\"exchange_to_receive_age\":null,\"exchange_to_receive_age_note\":\"not computable without receive wall timestamp and clock uncertainty\",\"same_content_candidate_pairs\":";
 out<<candidates<<",\"note\":\"content identity is not proof of provider duplicate\"}\n";
 if(mode=="sweep") {
  std::vector<double> allowances{0.0};
  if(lateness_max>=0.5) allowances.push_back(0.5);
  for(double a=lateness_step;a<=lateness_max+1e-9;a+=lateness_step)allowances.push_back(a);
  std::sort(allowances.begin(),allowances.end());
  allowances.erase(std::unique(allowances.begin(),allowances.end()),allowances.end());
  for(const auto a:allowances) {
   const auto r=aggregate(a,false,watermark_policy,idle_timeout_ms,terminal_eos,source_clock_domain);
   const auto eligible_pct=r.expected_finalized_contributions?boost::json::value(100.0*static_cast<double>(r.live_finalized_contributions)/static_cast<double>(r.expected_finalized_contributions)):boost::json::value(nullptr);
   const auto input_pct=!trades.empty()?boost::json::value(100.0*static_cast<double>(r.live_finalized_contributions)/static_cast<double>(trades.size())):boost::json::value(nullptr);
   boost::json::object row{{"kind","watermark_sweep"},{"execution_mode","offline_trace_simulation"},
    {"latency_basis","recorded receive monotonic deltas; input not paced"},{"source_label",source},
    {"declared_replay_factor",replay_factor},{"replay_factor_applied",false},{"input_sha256",checksum_label(raw)},
    {"watermark_policy",watermark_policy},{"idle_timeout_ms",idle_timeout_ms},
    {"source_clock_domain",source_clock_domain.empty()?boost::json::value(nullptr):boost::json::value(source_clock_domain)},
    {"idleness_clock","canonical source-occurrence receive_monotonic_ns; transport redeliveries do not advance policy clock; clock domain recorded separately"},
    {"idleness_clock_policy","policy advances only on first-seen canonical occurrence after identity validation; physical-delivery gaps are reported separately"},
    {"terminal_eos_finite_watermark",terminal_eos},{"dedup_identity","capture occurrence ID; content hashes only compared diagnostically"},
    {"allowed_lateness_s",a},{"accepted_unique_events",r.accepted},{"late_side_output",r.late},
    {"late_resumes_after_idle_promotion",r.idle_resume_late},{"feed_idle_watermark_promotions",r.idle_promotions},
    {"same_content_candidate_occurrences",candidates},{"duplicate_occurrences",delivery_rows.size()-trades.size()},
    {"duplicate_occurrence_rows_do_not_advance_watermark_policy_clock",true},
    {"finalized_windows_after_terminal_eos",r.complete},{"finalized_trade_contributions_after_terminal_eos",r.finalized_contributions},
    {"live_finalized_trade_contributions_before_terminal_eos",r.live_finalized_contributions},
    {"expected_finalized_contributions_before_terminal_eos",r.expected_finalized_contributions},
    {"right_censored_trade_contributions_before_terminal_eos",r.right_censored_trade_contributions},
    {"right_censored_windows_before_terminal_eos",r.right_censored_windows},
    {"eligible_window_completeness_before_terminal_eos_pct",eligible_pct},
    {"unique_occurrence_completeness_before_terminal_eos_pct",input_pct},
    {"unique_capture_occurrence_count",trades.size()},{"delivery_record_count",delivery_rows.size()},
    {"trace_finalization_delay_after_last_contributing_receive_before_terminal_eos_ns_p50",percentile_json(r.delay_before_terminal_eos,.50)},
    {"trace_finalization_delay_after_last_contributing_receive_before_terminal_eos_ns_p99",percentile_json(r.delay_before_terminal_eos,.99)},
    {"terminal_eos_trace_delay_after_last_contributing_receive_ns_p50",percentile_json(r.delay_after_terminal_eos,.50)},
    {"terminal_eos_trace_delay_after_last_contributing_receive_ns_p99",percentile_json(r.delay_after_terminal_eos,.99)}};
   out<<boost::json::serialize(row)<<"\n";
  }
  const auto r=aggregate(canonical_lag,false,watermark_policy,idle_timeout_ms,false,source_clock_domain);
  for(const auto&bar:r.bars)canonical<<bar<<"\n";
  for(const auto&bar:r.bars_5m)canonical_5m<<bar<<"\n";
 }
 else {auto r=aggregate(0,true);out<<"{\"kind\":\"explicit_watermark_oracle\","<<trace_meta<<"\"source_label\":\""<<source<<"\",\"input_sha256\":\""<<checksum_label(raw)<<"\",\"accepted_unique_events\":"<<r.accepted<<",\"late_side_output\":"<<r.late<<",\"same_content_candidate_occurrences\":"<<candidates<<",\"duplicate_occurrences\":"<<(delivery_rows.size()-trades.size())<<",\"finalized_windows\":"<<r.complete<<",\"finalized_trade_contributions\":"<<r.finalized_contributions<<",\"expected_finalized_contributions\":"<<r.expected_finalized_contributions<<",\"primary_completeness_pct\":"<<(r.expected_finalized_contributions?std::to_string(100.0*static_cast<double>(r.finalized_contributions)/static_cast<double>(r.expected_finalized_contributions)):"null")<<"}\n";for(const auto&bar:r.bars)canonical<<bar<<"\n";for(const auto&bar:r.bars_5m)canonical_5m<<bar<<"\n";}
 out.close(); dedup(raw,source,replay_factor,ttl_ms,bloom_bits_per_event,query_count,bloom_epochs); return 0;
 }catch(const std::exception&e){std::cerr<<"experiment failed: "<<e.what()<<"\n";return 1;}}
