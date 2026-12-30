#include <librdkafka/rdkafka.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;
struct Options {
  std::string brokers{"localhost:9092"}, topic{"arrakis.logical.scale"}, group{"arrakis-scale-group"};
  std::string compression{"none"};
  std::size_t events{10000}, warmup{1000}, consumers{1}, record_bytes{512}, partitions{1};
  std::size_t batch_bytes{16384};
  std::uint64_t rate{};
  std::uint32_t linger_ms{0}, timeout_s{120};
};
std::uint64_t number(std::string_view value, const char* name) {
  std::uint64_t result{};
  const auto [end, error] = std::from_chars(value.data(), value.data()+value.size(), result);
  if (error != std::errc{} || end != value.data()+value.size()) throw std::invalid_argument(std::string("invalid ")+name);
  return result;
}
std::string arg_value(int& i, int argc, char** argv, const char* name) {
  if (++i >= argc) throw std::invalid_argument(std::string("missing value for ")+name);
  return argv[i];
}
Options parse(int argc, char** argv) {
  Options o;
  for (int i=1;i<argc;++i) {
    const std::string a=argv[i];
    if (a=="--brokers") o.brokers=arg_value(i,argc,argv,"--brokers");
    else if (a=="--topic") o.topic=arg_value(i,argc,argv,"--topic");
    else if (a=="--group") o.group=arg_value(i,argc,argv,"--group");
    else if (a=="--compression") o.compression=arg_value(i,argc,argv,"--compression");
    else if (a=="--events") o.events=number(arg_value(i,argc,argv,"--events"),"events");
    else if (a=="--warmup") o.warmup=number(arg_value(i,argc,argv,"--warmup"),"warmup");
    else if (a=="--consumers") o.consumers=number(arg_value(i,argc,argv,"--consumers"),"consumers");
    else if (a=="--record-bytes") o.record_bytes=number(arg_value(i,argc,argv,"--record-bytes"),"record-bytes");
    else if (a=="--partitions") o.partitions=number(arg_value(i,argc,argv,"--partitions"),"partitions");
    else if (a=="--batch-bytes") o.batch_bytes=number(arg_value(i,argc,argv,"--batch-bytes"),"batch-bytes");
    else if (a=="--rate") o.rate=number(arg_value(i,argc,argv,"--rate"),"rate");
    else if (a=="--linger-ms") { const auto n=number(arg_value(i,argc,argv,"--linger-ms"),"linger-ms"); if(n>60000)throw std::invalid_argument("linger exceeds 60000 ms"); o.linger_ms=static_cast<std::uint32_t>(n); }
    else if (a=="--timeout-s") { const auto n=number(arg_value(i,argc,argv,"--timeout-s"),"timeout-s"); if(n==0||n>1800)throw std::invalid_argument("timeout must be 1..1800 seconds"); o.timeout_s=static_cast<std::uint32_t>(n); }
    else throw std::invalid_argument("unknown argument: "+a);
  }
  if (o.events==0 || o.events>2'000'000 || o.warmup>200'000 || o.events>2'000'000-o.warmup || o.consumers==0 || o.consumers>64 || o.partitions==0 || o.partitions>4096 ||
      o.record_bytes<32 || o.record_bytes>1'048'576 || o.batch_bytes<1024 || o.batch_bytes>16*1024*1024 ||
      o.timeout_s==0 || o.timeout_s>1800 || o.linger_ms>60000) throw std::invalid_argument("parameter outside bounded limits");
  if (o.compression!="none"&&o.compression!="gzip"&&o.compression!="snappy"&&o.compression!="lz4"&&o.compression!="zstd")
    throw std::invalid_argument("unsupported compression type");
  if (o.brokers.empty()||o.topic.empty()||o.group.empty()) throw std::invalid_argument("brokers/topic/group must be non-empty");
  const auto safe_name=[](const std::string& value){return std::all_of(value.begin(),value.end(),[](unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-';});};
  if(!safe_name(o.topic)||!safe_name(o.group))throw std::invalid_argument("topic/group names must use ASCII letters, digits, dot, underscore or hyphen");
  if(o.rate!=0) {
    const long double planned=static_cast<long double>(o.events+o.warmup)/static_cast<long double>(o.rate);
    if(planned+2.0L>=static_cast<long double>(o.timeout_s))throw std::invalid_argument("scheduled workload duration must fit within timeout minus 2 seconds");
  }
  return o;
}
using ConfPtr=std::unique_ptr<rd_kafka_conf_t,decltype(&rd_kafka_conf_destroy)>;
void conf_set(rd_kafka_conf_t* conf, const char* key, const std::string& value) {
  if(conf==nullptr)throw std::runtime_error("Kafka config allocation failed");
  char err[512]{};
  if (rd_kafka_conf_set(conf,key,value.c_str(),err,sizeof(err))!=RD_KAFKA_CONF_OK)
    throw std::runtime_error(std::string("Kafka config ")+key+": "+err);
}
rd_kafka_t* create(rd_kafka_type_t type, ConfPtr& conf, const char* label) {
  char err[512]{}; auto* client=rd_kafka_new(type,conf.get(),err,sizeof(err));
  if (!client) throw std::runtime_error(std::string("create ")+label+": "+err);
  (void)conf.release();return client;
}
struct ConsumerDeleter { void operator()(rd_kafka_t* p)const noexcept{if(p){rd_kafka_consumer_close(p);rd_kafka_destroy(p);}} };
std::uint64_t steady_ns(Clock::time_point t) {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<Ns>(t.time_since_epoch()).count());
}
struct State {
  State(std::size_t event_count,std::size_t worker_count):seen(event_count,0),counts(worker_count,0),assigned(worker_count,0),assignment_versions(worker_count,0),assignment_changed_ns(worker_count),worker_partitions(worker_count){}
  std::mutex mutex;
  std::vector<std::uint8_t> seen;
  std::vector<std::uint64_t> counts,assigned,assignment_versions;
  std::vector<std::atomic_uint64_t> assignment_changed_ns;
  std::vector<std::vector<std::int32_t>> worker_partitions;
  std::vector<std::uint8_t> assigned_seen;
  std::vector<double> latencies_ms,ack_latencies_ms;
  std::uint64_t first_measured_consume_ns{},last_measured_consume_ns{},first_measured_ack_ns{},last_measured_ack_ns{};
  std::atomic_size_t assignment_ready{};
  std::atomic_bool stop{};
  std::atomic_size_t consumed{};
  std::atomic_size_t duplicates{},invalid{},delivery_failures{},delivered{},measured_delivered{};
  std::exception_ptr error;
};
struct DeliveryContext { State* state; };
void delivery_report(rd_kafka_t*,const rd_kafka_message_t* msg,void* opaque) {
  auto* context=static_cast<DeliveryContext*>(opaque);
  if (msg->err!=RD_KAFKA_RESP_ERR_NO_ERROR) ++context->state->delivery_failures;
  else {
    ++context->state->delivered;
    const std::string_view payload(static_cast<const char*>(msg->payload),msg->len);
    const auto a=payload.find(','),b=a==payload.npos?payload.npos:payload.find(',',a+1);
    if(a!=payload.npos&&b!=payload.npos&&payload.size()>b+1&&payload[b+1]=='0') {
      std::uint64_t scheduled{};const auto field=payload.substr(a+1,b-a-1);
      const auto [end,error]=std::from_chars(field.data(),field.data()+field.size(),scheduled);
      if(error!=std::errc{}||end!=field.data()+field.size()){++context->state->invalid;return;}
      const auto now=steady_ns(Clock::now());std::lock_guard lock(context->state->mutex);
      ++context->state->measured_delivered;
      if(context->state->first_measured_ack_ns==0)context->state->first_measured_ack_ns=now;
      context->state->last_measured_ack_ns=now;
      context->state->ack_latencies_ms.push_back(static_cast<double>(now-scheduled)/1e6);
    }
  }
}
std::vector<std::int32_t> assignments(rd_kafka_t* consumer) {
  rd_kafka_topic_partition_list_t* list=nullptr;
  if (rd_kafka_assignment(consumer,&list)!=RD_KAFKA_RESP_ERR_NO_ERROR || list==nullptr) return {};
  std::vector<std::int32_t> out; out.reserve(static_cast<std::size_t>(list->cnt));
  for (int i=0;i<list->cnt;++i) out.push_back(list->elems[i].partition);
  std::sort(out.begin(),out.end());
  rd_kafka_topic_partition_list_destroy(list); return out;
}
struct ConsumerHandle { rd_kafka_t* client{}; std::atomic_size_t* assigned_count{}; };
void consume_worker(const Options& o,std::size_t worker,State& s,Clock::time_point deadline,ConsumerHandle& handle) {
 std::unique_ptr<rd_kafka_t,ConsumerDeleter> client(nullptr);
 try {
  ConfPtr conf(rd_kafka_conf_new(),rd_kafka_conf_destroy); conf_set(conf.get(),"bootstrap.servers",o.brokers);conf_set(conf.get(),"group.id",o.group);
  conf_set(conf.get(),"client.id",o.group+"-consumer-"+std::to_string(worker));conf_set(conf.get(),"enable.auto.commit","false");
  conf_set(conf.get(),"auto.offset.reset","earliest");conf_set(conf.get(),"enable.partition.eof","false");
  client.reset(create(RD_KAFKA_CONSUMER,conf,"consumer"));handle.client=client.get();
  rd_kafka_poll_set_consumer(client.get());
  auto* topics=rd_kafka_topic_partition_list_new(1);rd_kafka_topic_partition_list_add(topics,o.topic.c_str(),RD_KAFKA_PARTITION_UA);
  if (rd_kafka_subscribe(client.get(),topics)!=RD_KAFKA_RESP_ERR_NO_ERROR) {rd_kafka_topic_partition_list_destroy(topics);throw std::runtime_error("consumer subscribe failed");}
  rd_kafka_topic_partition_list_destroy(topics);
  bool ready=false;std::vector<std::int32_t> old_assignment;auto last_assignment_change=Clock::now();
  auto next_probe=Clock::now();
  while(!s.stop.load() && Clock::now()<deadline && s.consumed.load()<o.warmup+o.events) {
    std::unique_ptr<rd_kafka_message_t,decltype(&rd_kafka_message_destroy)> msg(rd_kafka_consumer_poll(client.get(),100),rd_kafka_message_destroy);
    if(msg) {
      if(msg->err==RD_KAFKA_RESP_ERR_NO_ERROR) {
        const std::string_view payload(static_cast<const char*>(msg->payload),msg->len);
        const auto a=payload.find(',');const auto b=a==payload.npos?payload.npos:payload.find(',',a+1);
        if(a==payload.npos||b==payload.npos) ++s.invalid;
        else {
          std::uint64_t seq{},scheduled{};
          const auto seq_field=payload.substr(0,a),time_field=payload.substr(a+1,b-a-1);
          const auto [seq_end,seq_error]=std::from_chars(seq_field.data(),seq_field.data()+seq_field.size(),seq);
          const auto [time_end,time_error]=std::from_chars(time_field.data(),time_field.data()+time_field.size(),scheduled);
          if(seq_error!=std::errc{}||seq_end!=seq_field.data()+seq_field.size()||time_error!=std::errc{}||time_end!=time_field.data()+time_field.size()){++s.invalid;continue;}
          const auto warm=payload.size()>b+1 && payload[b+1]=='1';
          if(seq>=o.warmup+o.events) ++s.invalid;
          else {
            std::lock_guard lock(s.mutex);
            auto& seen=s.seen[static_cast<std::size_t>(seq)];
            if(seen!=0) ++s.duplicates;
            else {
              seen=1;
              ++s.counts[worker];++s.consumed;
              if(!warm) {
                const auto now=steady_ns(Clock::now());
                if(s.first_measured_consume_ns==0)s.first_measured_consume_ns=now;
                s.last_measured_consume_ns=now;
                s.latencies_ms.push_back(static_cast<double>(now-scheduled)/1e6);
              }
            }
          }
        }
      } else if(msg->err!=RD_KAFKA_RESP_ERR__PARTITION_EOF&&msg->err!=RD_KAFKA_RESP_ERR__TIMED_OUT) {
        std::lock_guard lock(s.mutex);++s.invalid;
      }
      
    }
    if(Clock::now()>=next_probe) {
      const auto current=assignments(client.get());
      if(current!=old_assignment) {old_assignment=current;last_assignment_change=Clock::now();s.assignment_changed_ns[worker].store(steady_ns(last_assignment_change));if(ready)++s.assignment_versions[worker];std::lock_guard lock(s.mutex);s.worker_partitions[worker]=current;}
      if(!ready&&!current.empty()) {ready=true;++s.assignment_ready;}
      handle.assigned_count->store(current.size());next_probe=Clock::now()+std::chrono::milliseconds(100);
    }
  }
  handle.client=nullptr;client.reset();
 } catch(...) {handle.client=nullptr;std::lock_guard lock(s.mutex);if(!s.error)s.error=std::current_exception();}
}
double percentile(std::vector<double>& values,double p) {
 if(values.empty())return std::numeric_limits<double>::quiet_NaN();std::sort(values.begin(),values.end());
 const auto index=static_cast<std::size_t>(std::ceil(p*static_cast<double>(values.size()))-1.0);
 return values[std::min(index,values.size()-1)];
}
void run(const Options& o) {
 const auto total=o.events+o.warmup;State s(total,o.consumers);std::vector<std::atomic_size_t> assigned(o.consumers);std::vector<ConsumerHandle> handles(o.consumers);
 std::vector<std::thread> workers;workers.reserve(o.consumers);
 struct WorkerGuard { State& state; std::vector<std::thread>& workers; ~WorkerGuard(){state.stop=true;for(auto& t:workers)if(t.joinable())t.join();} } worker_guard{s,workers};
 const auto deadline=Clock::now()+std::chrono::seconds(o.timeout_s);
 for(std::size_t i=0;i<o.consumers;++i){handles[i].assigned_count=&assigned[i];workers.emplace_back(consume_worker,std::cref(o),i,std::ref(s),deadline,std::ref(handles[i]));}
 const auto ready_deadline=Clock::now()+std::chrono::seconds(30);
 while(Clock::now()<ready_deadline) {
   if(s.assignment_ready.load()==o.consumers) {
     const auto now=steady_ns(Clock::now());std::uint64_t latest=0;for(auto& t:s.assignment_changed_ns)latest=std::max(latest,t.load());
     if(latest!=0&&now-latest>=1'000'000'000ULL)break;
   }
   std::this_thread::sleep_for(std::chrono::milliseconds(25));
 }
 if(s.assignment_ready.load()!=o.consumers){s.stop=true;for(auto& t:workers)if(t.joinable())t.join();if(s.error)std::rethrow_exception(s.error);throw std::runtime_error("consumer group failed to assign partitions to all worker clients");}
 {const auto now=steady_ns(Clock::now());std::uint64_t latest=0;for(auto& t:s.assignment_changed_ns)latest=std::max(latest,t.load());if(latest==0||now-latest<1'000'000'000ULL){s.stop=true;for(auto& t:workers)if(t.joinable())t.join();throw std::runtime_error("consumer group assignment did not remain stable for 1 second");}}
 std::vector<std::size_t> assigned_snapshot;std::size_t total_assigned=0;for(auto&a:assigned){auto n=a.load();assigned_snapshot.push_back(n);total_assigned+=n;}
 if(total_assigned!=o.partitions)throw std::runtime_error("consumer assignment count does not match configured topic partitions");
 std::vector<std::uint8_t> partition_seen(o.partitions,0);{
   std::lock_guard lock(s.mutex);
   for(const auto& owned:s.worker_partitions)for(const auto partition:owned){if(partition<0||static_cast<std::size_t>(partition)>=o.partitions||partition_seen[static_cast<std::size_t>(partition)]++)throw std::runtime_error("consumer group partition assignment is invalid or overlapping");}
 }
 if(std::any_of(partition_seen.begin(),partition_seen.end(),[](std::uint8_t n){return n!=1;}))throw std::runtime_error("consumer group partition assignment does not cover every configured partition");

 ConfPtr conf(rd_kafka_conf_new(),rd_kafka_conf_destroy);conf_set(conf.get(),"bootstrap.servers",o.brokers);conf_set(conf.get(),"client.id",o.group+"-producer");
 conf_set(conf.get(),"enable.idempotence","true");conf_set(conf.get(),"acks","all");conf_set(conf.get(),"linger.ms",std::to_string(o.linger_ms));
 conf_set(conf.get(),"batch.size",std::to_string(o.batch_bytes));conf_set(conf.get(),"compression.type",o.compression);
 DeliveryContext delivery{&s};rd_kafka_conf_set_dr_msg_cb(conf.get(),delivery_report);rd_kafka_conf_set_opaque(conf.get(),&delivery);
 std::unique_ptr<rd_kafka_t,decltype(&rd_kafka_destroy)> producer(create(RD_KAFKA_PRODUCER,conf,"producer"),rd_kafka_destroy);
 std::unique_ptr<rd_kafka_topic_t,decltype(&rd_kafka_topic_destroy)> topic(rd_kafka_topic_new(producer.get(),o.topic.c_str(),nullptr),rd_kafka_topic_destroy);
 if(!topic)throw std::runtime_error("failed to create producer topic handle");
 const auto planned_start=Clock::now()+std::chrono::seconds(1);const auto first_send=Clock::now();const auto measurement_start=o.rate?planned_start+Ns(static_cast<std::int64_t>((static_cast<long double>(o.warmup)*1'000'000'000.0L)/static_cast<long double>(o.rate))):first_send;
 for(std::size_t seq=0;seq<total;++seq) {
  const auto due=o.rate?planned_start+Ns(static_cast<std::int64_t>((static_cast<long double>(seq)*1'000'000'000.0L)/static_cast<long double>(o.rate))):Clock::now();
  if(o.rate){std::this_thread::sleep_until(due);if(Clock::now()>=deadline)throw std::runtime_error("scheduled producer exceeded run deadline");}
  const auto target=o.rate?due:Clock::now();
  const std::string payload=std::to_string(seq)+","+std::to_string(steady_ns(target))+","+(seq<o.warmup?"1":"0");
  std::string padded=payload;if(padded.size()<o.record_bytes)padded.append(o.record_bytes-padded.size(),'x');
  const std::string key=std::to_string(seq);
  while(rd_kafka_produce(topic.get(),RD_KAFKA_PARTITION_UA,RD_KAFKA_MSG_F_COPY,const_cast<char*>(padded.data()),padded.size(),key.data(),key.size(),nullptr)==-1) {
    if(rd_kafka_last_error()!=RD_KAFKA_RESP_ERR__QUEUE_FULL)throw std::runtime_error(std::string("produce failed: ")+rd_kafka_err2str(rd_kafka_last_error()));
    if(Clock::now()>=deadline)throw std::runtime_error("producer queue remained full until run deadline");
    rd_kafka_poll(producer.get(),10);
  }
  rd_kafka_poll(producer.get(),0);
 }
 const auto producer_done=Clock::now();const auto flush_pending=rd_kafka_flush(producer.get(),static_cast<int>(std::max<std::int64_t>(0,std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count())));topic.reset();producer.reset();if(flush_pending!=0)throw std::runtime_error("producer flush timed out with pending messages");
 for(auto&worker:workers)if(worker.joinable())worker.join();
 if(s.error)std::rethrow_exception(s.error);
 std::size_t unique=0,missing=0;for(const auto seen:s.seen){if(seen==0)++missing;else ++unique;}
 const auto consumed_done=Clock::now();const double measured_duration=std::chrono::duration<double>(producer_done-measurement_start).count();
 const double rate=measured_duration>0?static_cast<double>(o.events)/measured_duration:0;
 const auto p50=percentile(s.latencies_ms,.50),p95=percentile(s.latencies_ms,.95),p99=percentile(s.latencies_ms,.99),p999=percentile(s.latencies_ms,.999);
 const auto a50=percentile(s.ack_latencies_ms,.50),a95=percentile(s.ack_latencies_ms,.95),a99=percentile(s.ack_latencies_ms,.99),a999=percentile(s.ack_latencies_ms,.999);
 const bool measurement_valid=unique==total&&missing==0&&s.duplicates.load()==0&&s.invalid.load()==0&&s.delivery_failures.load()==0&&s.delivered.load()==total&&s.latencies_ms.size()==o.events&&s.ack_latencies_ms.size()==o.events;
 const double consumer_span=s.last_measured_consume_ns>s.first_measured_consume_ns?static_cast<double>(s.last_measured_consume_ns-s.first_measured_consume_ns)/1e9:0.0;
 const double ack_span=s.last_measured_ack_ns>s.first_measured_ack_ns?static_cast<double>(s.last_measured_ack_ns-s.first_measured_ack_ns)/1e9:0.0;
 std::cout<<std::fixed<<std::setprecision(3)<<"{\"kind\":\"arrakis_kafka_scale\",\"input_source\":\"synthetic sequence payloads\",\"measurement_valid\":"<<(measurement_valid?"true":"false")<<",\"percentile_method\":\"nearest-rank ceil(p*n)\",\"librdkafka_version\":\""<<rd_kafka_version_str()<<"\",\"producer_client\":\"librdkafka C API\",\"delivery_semantics\":\"idempotent producer acks=all; consumed unique sequence IDs\","
  <<"\"topic\":\""<<o.topic<<"\",\"group\":\""<<o.group<<"\",\"consumers\":"<<o.consumers<<",\"consumer_assigned_partitions\":[";
 for(std::size_t i=0;i<assigned_snapshot.size();++i){if(i)std::cout<<',';std::cout<<assigned_snapshot[i];}
 std::cout<<"],\"consumer_assignment_changes_after_initial\":[";for(std::size_t i=0;i<s.assignment_versions.size();++i){if(i)std::cout<<',';std::cout<<s.assignment_versions[i];}std::cout<<"],\"consumer_partition_sets\":[";{std::lock_guard lock(s.mutex);for(std::size_t i=0;i<s.worker_partitions.size();++i){if(i)std::cout<<',';std::cout<<'[';for(std::size_t j=0;j<s.worker_partitions[i].size();++j){if(j)std::cout<<',';std::cout<<s.worker_partitions[i][j];}std::cout<<']';}}std::cout<<"],\"configured_topic_partitions\":"<<o.partitions<<",\"events_requested\":"<<o.events<<",\"warmup_events\":"<<o.warmup<<",\"configured_record_bytes_minimum\":"<<o.record_bytes<<",\"offered_rate_per_sec\":"<<o.rate<<",\"linger_ms\":"<<o.linger_ms<<",\"batch_size_bytes\":"<<o.batch_bytes<<",\"compression\":\""<<o.compression<<"\",\"unique_consumed\":"<<unique<<",\"missing_sequence_ids\":"<<missing<<",\"duplicate_sequence_ids\":"<<s.duplicates.load()<<",\"invalid_records\":"<<s.invalid.load()<<",\"producer_delivery_failures\":"<<s.delivery_failures.load()<<",\"producer_acked_records\":"<<s.delivered.load()<<",\"measured_source_timeline_s\":"<<measured_duration<<",\"scheduled_send_events_per_second\":"<<rate<<",\"ack_measured_events_per_second\":"<<(ack_span>0?static_cast<double>(s.measured_delivered.load())/ack_span:0.0)<<",\"consumer_measured_events_per_second\":"<<(consumer_span>0?static_cast<double>(s.latencies_ms.size())/consumer_span:0.0)<<",\"latency_basis\":\"scheduled local monotonic target to consuming worker receive; local same-process clock\",\"latency_sample_count\":"<<s.latencies_ms.size()<<",\"p50_latency_ms\":"<<(std::isfinite(p50)?std::to_string(p50):"null")<<",\"p95_latency_ms\":"<<(std::isfinite(p95)?std::to_string(p95):"null")<<",\"p99_latency_ms\":"<<(std::isfinite(p99)?std::to_string(p99):"null")<<",\"p99_9_latency_ms\":"<<(std::isfinite(p999)?std::to_string(p999):"null")<<",\"ack_latency_basis\":\"scheduled local monotonic target to producer delivery report\",\"ack_latency_p50_ms\":"<<(std::isfinite(a50)?std::to_string(a50):"null")<<",\"ack_latency_p95_ms\":"<<(std::isfinite(a95)?std::to_string(a95):"null")<<",\"ack_latency_p99_ms\":"<<(std::isfinite(a99)?std::to_string(a99):"null")<<",\"ack_latency_p99_9_ms\":"<<(std::isfinite(a999)?std::to_string(a999):"null")<<",\"wall_elapsed_to_consumption_s\":"<<std::chrono::duration<double>(consumed_done-first_send).count()<<"}\n";
 if(!measurement_valid)
  throw std::runtime_error("delivery/consumption invariant failed; retain emitted JSON as failed trial evidence");
}
}
void self_test(){
  State one_event_three_workers(1,3);
  if(one_event_three_workers.seen.size()!=1||one_event_three_workers.counts.size()!=3||one_event_three_workers.worker_partitions.size()!=3)
    throw std::runtime_error("event/worker cardinality test failed");
  std::vector<double> sample{9.0,1.0,3.0,2.0};
  if(percentile(sample,.50)!=2.0||percentile(sample,.99)!=9.0)throw std::runtime_error("nearest-rank percentile test failed");
  if(one_event_three_workers.seen[0]!=0)throw std::runtime_error("initial seen bit test failed");
  one_event_three_workers.seen[0]=1;if(one_event_three_workers.seen[0]!=1)throw std::runtime_error("boolean occurrence latch test failed");
}
int main(int argc,char**argv){try{if(argc==2&&std::string_view(argv[1])=="--self-test"){self_test();std::cout<<"self-test: PASS\n";return 0;}run(parse(argc,argv));return 0;}catch(const std::exception&e){std::cerr<<"kafka-scale-error: "<<e.what()<<'\n';return 1;}}
