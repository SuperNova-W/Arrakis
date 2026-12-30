#include "core.hpp"
#ifdef ARRAKIS_BENCH_KAFKA
#include "arrakis/market/normalization.hpp"
#include "arrakis/serialization/serialization.hpp"
#include "arrakis/streaming/kafka.hpp"
#endif
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <exception>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <sys/utsname.h>
#include <unistd.h>

namespace {
using namespace arrakis::bench;
struct Options {
    std::size_t events{10000}, warmup{100}, capacity{1024}, stall_at{0}, fail_at{0}, partitions{6};
    std::uint64_t rate{10000}, stall_ms{0}, service_us{0}, timeout_s{60};
    std::string transport{"loopback"}, brokers{"localhost:9094"}, output, samples;
    bool verify_stall{false};
};
std::uint64_t number(std::string_view value) {
    std::uint64_t n{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), n);
    if (error != std::errc{} || end != value.data() + value.size()) throw std::invalid_argument("invalid integer");
    return n;
}
boost::json::value producer_override(const char* name) {
    const auto* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return nullptr;
    return boost::json::value(boost::json::string(value));
}
Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&]() -> std::string { if (++i >= argc) throw std::invalid_argument("missing " + arg); return argv[i]; };
        if (arg == "--events") o.events = number(value());
        else if (arg == "--warmup") o.warmup = number(value());
        else if (arg == "--rate") o.rate = number(value());
        else if (arg == "--queue-capacity") o.capacity = number(value());
        else if (arg == "--stall-at") o.stall_at = number(value());
        else if (arg == "--fail-at") o.fail_at = number(value());
        else if (arg == "--partitions") o.partitions = number(value());
        else if (arg == "--stall-ms") o.stall_ms = number(value());
        else if (arg == "--service-us") o.service_us = number(value());
        else if (arg == "--timeout-s") o.timeout_s = number(value());
        else if (arg == "--transport") o.transport = value();
        else if (arg == "--brokers") o.brokers = value();
        else if (arg == "--output") o.output = value();
        else if (arg == "--samples") o.samples = value();
        else if (arg == "--verify-stall") o.verify_stall = true;
        else throw std::invalid_argument("unknown argument: " + arg);
    }
    if (o.events == 0 || o.events > 10'000'000 || o.warmup > 100'000 || o.rate == 0 || o.rate > 1'000'000'000 ||
        o.capacity == 0 || o.capacity > 1'000'000 || o.partitions == 0 || o.partitions > 1024 ||
        o.stall_ms > 60000 || o.service_us > 1'000'000 ||
        o.timeout_s == 0 || o.timeout_s > 3600 || o.stall_at >= o.events || o.fail_at >= o.events ||
        (o.verify_stall && o.stall_ms == 0) || (o.transport != "kafka" && o.transport != "loopback"))
        throw std::invalid_argument("options outside supported bounds");
    if (static_cast<double>(o.events) / static_cast<double>(o.rate) >= static_cast<double>(o.timeout_s))
        throw std::invalid_argument("timeout must exceed offered schedule duration");
#ifndef ARRAKIS_BENCH_KAFKA
    if (o.transport == "kafka") throw std::invalid_argument("build through backend CMake for Kafka support");
#endif
    return o;
}
struct Message { std::size_t sequence; bool warmup; std::vector<std::byte> payload; };
class Queue {
public:
    explicit Queue(std::size_t capacity) : capacity_(capacity) {}
    void push(Message message, std::int64_t deadline) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_until(lock, Clock::time_point(std::chrono::nanoseconds(deadline)),
                                [&] { return closed_ || data_.size() < capacity_; }))
            throw std::runtime_error("queue backpressure timeout");
        if (closed_) throw std::runtime_error("queue closed");
        data_.push_back(std::move(message));
        changed_.notify_all();
    }
    std::optional<Message> pop(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, std::chrono::milliseconds(10), [&] { return closed_ || !data_.empty() || stop.stop_requested(); });
        if (data_.empty()) return std::nullopt;
        auto message = std::move(data_.front()); data_.pop_front(); changed_.notify_all(); return message;
    }
    void close() { std::lock_guard lock(mutex_); closed_ = true; changed_.notify_all(); }
private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Message> data_;
    std::size_t capacity_;
    bool closed_{};
};
void write_file(const std::string& path, std::string_view text) {
    std::ofstream file(path);
    if (!file) throw std::runtime_error("cannot open " + path);
    file << text;
    file.close();
    if (!file) throw std::runtime_error("cannot write " + path);
}
}
int main(int argc, char** argv) {
    try {
        const auto o = parse(argc, argv);
        const auto run = std::to_string(::getpid()) + "-" + std::to_string(now_ns());
        const auto topic = "arrakis.v2.bench." + run;
        Queue queue(o.capacity);
        std::vector<Sample> samples(o.events);
        std::atomic_size_t warmed{}, received{}, duplicates{}, foreign{};
        std::atomic_bool failed{};
        std::vector<bool> warmup_seen(o.warmup);
        std::exception_ptr consumer_error;
        std::int64_t origin{}, finish{};
        std::size_t payload_bytes{};
        std::uint64_t failures{}, queue_full_retries{};
        const auto deadline = now_ns() + static_cast<std::int64_t>(o.timeout_s) * 1'000'000'000;
#ifdef ARRAKIS_BENCH_KAFKA
        std::unique_ptr<arrakis::streaming::KafkaProducer> producer;
        std::unique_ptr<arrakis::streaming::KafkaConsumer> consumer;
        if (o.transport == "kafka") {
            producer = std::make_unique<arrakis::streaming::KafkaProducer>(o.brokers, "arrakis-v2-benchmark");
            producer->ensure_topic(topic, static_cast<int>(o.partitions), 1);
            consumer = std::make_unique<arrakis::streaming::KafkaConsumer>(o.brokers, "arrakis-v2-" + run, topic);
        }
#endif
        std::jthread worker([&](std::stop_token stop) {
            try {
                while (!stop.stop_requested()) {
                    if (now_ns() >= deadline) throw std::runtime_error("consumer deadline exceeded");
                    std::optional<Message> message;
                    std::int64_t consumed{};
#ifdef ARRAKIS_BENCH_KAFKA
                    if (consumer) {
                        const auto record = consumer->poll(std::chrono::milliseconds(10));
                        consumed = now_ns();
                        if (!record) continue;
                        const auto trade = arrakis::streaming::deserialize_trade(record->payload);
                        const auto prefix = "v2:" + run + ":";
                        if (!trade.event_id.starts_with(prefix)) { ++foreign; continue; }
                        const auto suffix = trade.event_id.substr(prefix.size());
                        const auto warm = suffix.starts_with("w:");
                        const auto sequence = number(warm ? suffix.substr(2) : suffix);
                        message = Message{static_cast<std::size_t>(sequence), warm, {}};
                    } else
#endif
                    {
                        message = queue.pop(stop);
                        consumed = now_ns();
                        if (!message) continue;
                        const auto text = std::string_view(reinterpret_cast<const char*>(message->payload.data()), message->payload.size());
                        const auto decoded = boost::json::parse(text).as_object();
                        if (number(decoded.at("sequence").as_string()) != message->sequence)
                            throw std::runtime_error("loopback payload identity mismatch");
                    }
                    if (message->warmup) {
                        if (message->sequence >= warmup_seen.size()) throw std::runtime_error("unexpected warmup sequence");
                        if (!warmup_seen[message->sequence]) { warmup_seen[message->sequence] = true; ++warmed; }
                        continue;
                    }
                    if (message->sequence >= samples.size()) throw std::runtime_error("unexpected sequence");
                    auto& sample = samples[message->sequence];
                    if (sample.seen) { ++duplicates; continue; }
                    sample.seen = true; sample.consumed = consumed;
                    if (o.service_us) std::this_thread::sleep_for(std::chrono::microseconds(o.service_us));
                    sample.completed = now_ns();
                    finish = sample.completed;
                    ++received;
                }
            } catch (...) { consumer_error = std::current_exception(); failed = true; queue.close(); }
        });
        const auto send = [&](std::size_t sequence, bool warm) {
            const auto id = "v2:" + run + ":" + (warm ? "w:" : "") + std::to_string(sequence);
            if (!warm) samples[sequence].actual = now_ns();
            std::vector<std::byte> payload;
#ifdef ARRAKIS_BENCH_KAFKA
            if (producer) {
                arrakis::market::NormalizedTrade trade;
                static constexpr const char* symbols[]{"XLK", "XLF", "XLE", "XLV", "XLI", "SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO", "XLB", "XLC", "XLP", "XLRE", "XLU", "XLY"};
                trade.symbol = symbols[sequence % std::size(symbols)];
                trade.event_id = id; trade.source = "synthetic-v2-benchmark";
                trade.price = 100.0; trade.volume = 10.0;
                trade.source_timestamp_unix_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
                trade.received_timestamp_unix_ms = trade.source_timestamp_unix_ms;
                payload = arrakis::streaming::serialize_trade(trade);
                if (!warm) {
                    samples[sequence].serialized = now_ns();
                    payload_bytes += payload.size();
                    samples[sequence].enqueue_begin = now_ns();
                }
                producer->publish_observed(topic, trade.symbol, payload, [&, sequence, warm](bool success) {
                    if (!warm && success) samples[sequence].ack = now_ns();
                });
                if (!warm) samples[sequence].enqueued = now_ns();
                producer->poll_events(std::chrono::milliseconds(0));
            } else
#endif
            {
                const auto encoded = boost::json::serialize(boost::json::object{{"event_id", id}, {"sequence", std::to_string(sequence)}});
                payload.assign(reinterpret_cast<const std::byte*>(encoded.data()), reinterpret_cast<const std::byte*>(encoded.data() + encoded.size()));
                if (!warm) { samples[sequence].serialized = now_ns(); samples[sequence].enqueue_begin = now_ns(); payload_bytes += payload.size(); }
                queue.push({sequence, warm, std::move(payload)}, deadline);
                if (!warm) samples[sequence].enqueued = now_ns();
            }
        };
        try {
            for (std::size_t i = 0; i < o.warmup; ++i) send(i, true);
#ifdef ARRAKIS_BENCH_KAFKA
            if (producer) producer->flush(std::chrono::seconds(30));
#endif
            while (warmed < o.warmup) {
                if (failed || now_ns() >= deadline) throw std::runtime_error("warmup failed or timed out");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            origin = now_ns() + 10'000'000;
            for (std::size_t i = 0; i < o.events; ++i) {
                if (failed || now_ns() >= deadline) throw std::runtime_error("publisher failed or timed out");
                samples[i].scheduled = scheduled_ns(origin, i, o.rate);
                std::this_thread::sleep_until(Clock::time_point(std::chrono::nanoseconds(samples[i].scheduled)));
                if (o.fail_at && i == o.fail_at) throw std::runtime_error("injected publisher failure");
                if (o.stall_ms && i == o.stall_at) std::this_thread::sleep_for(std::chrono::milliseconds(o.stall_ms));
                send(i, false);
            }
#ifdef ARRAKIS_BENCH_KAFKA
            if (producer) {
                producer->flush(std::chrono::seconds(30));
                failures = producer->delivery_failures();
                queue_full_retries = producer->queue_full_retries();
            }
#endif
            while (received < o.events && !failed && now_ns() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            // Bounded observation of duplicates arriving after the final unique ID.
            if (received == o.events) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } catch (...) {
            worker.request_stop(); queue.close(); worker.join();
            if (consumer_error) std::rethrow_exception(consumer_error);
            throw;
        }
        worker.request_stop(); queue.close(); worker.join();
        if (consumer_error) std::rethrow_exception(consumer_error);
        Histogram scheduled, actual, scheduler, serialization, enqueue, transport, decode, ack;
        std::size_t missing{}, missing_ack{};
        boost::json::array raw;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto& s = samples[i];
            if (!s.seen) { ++missing; continue; }
            scheduled.record_ns(s.completed - s.scheduled);
            actual.record_ns(s.completed - s.actual);
            scheduler.record_ns(s.actual - s.scheduled);
            serialization.record_ns(s.serialized - s.actual);
            enqueue.record_ns(s.enqueued - s.enqueue_begin);
            // consumer may run before publish returns; begin is the causal boundary.
            transport.record_ns(s.consumed - s.enqueue_begin);
            decode.record_ns(s.completed - s.consumed);
            if (s.ack) ack.record_ns(s.ack - s.enqueue_begin); else ++missing_ack;
            if (!o.samples.empty()) raw.push_back(boost::json::object{
                {"sequence", i}, {"scheduled_ns", s.scheduled}, {"actual_ns", s.actual},
                {"serialized_ns", s.serialized}, {"enqueue_begin_ns", s.enqueue_begin},
                {"enqueue_return_ns", s.enqueued}, {"delivery_callback_ns", s.ack},
                {"consumed_ns", s.consumed}, {"completed_ns", s.completed}});
        }
        const auto duration = static_cast<double>(finish - origin) / 1e9;
        struct utsname machine{};
        if (::uname(&machine) != 0) throw std::runtime_error("uname failed");
        boost::json::object report{
            {"schema_version", 1}, {"load_source", "synthetic"}, {"transport", o.transport}, {"run_id", run},
            {"scope", o.transport == "kafka" ? "production Protobuf serialization, Kafka enqueue, broker transport, consume and deserialization; no model, DB, watermark or WebSocket" : "in-process bounded mutex queue and JSON encode/decode; instrumentation validation only"},
            {"environment", boost::json::object{{"os", machine.sysname}, {"release", machine.release},
                {"architecture", machine.machine}, {"logical_cpus", std::thread::hardware_concurrency()}, {"compiler", __VERSION__}}},
            {"events", o.events}, {"warmup_events", o.warmup}, {"offered_rate_per_second", o.rate},
            {"duration_seconds", duration}, {"throughput_events_per_second", duration > 0 ? static_cast<double>(received) / duration : 0.0},
            {"average_payload_bytes", static_cast<double>(payload_bytes) / static_cast<double>(o.events)},
            {"partitions", o.transport == "kafka" ? o.partitions : 0}, {"producer_count", 1}, {"consumer_count", 1},
            {"topic", o.transport == "kafka" ? topic : ""}, {"brokers", o.transport == "kafka" ? o.brokers : ""},
            {"offset_commits", false}, {"queue_capacity", o.capacity}, {"queue_capacity_scope", "loopback only; Kafka uses production wrapper bounds"},
            {"stall_at", o.stall_at}, {"stall_ms", o.stall_ms}, {"service_us", o.service_us},
            {"missing", missing}, {"duplicates", duplicates.load()}, {"foreign", foreign.load()},
            {"duplicate_observation", "through final unique completion plus 100ms drain; no unbounded-delivery guarantee"},
            {"delivery_failures", failures}, {"queue_full_retries", queue_full_retries},
            {"producer_invariants", boost::json::object{{"acks", "all"}, {"idempotence", true},
                {"compression_default", "zstd"}}},
            {"producer_overrides", boost::json::object{
                {"linger_ms", producer_override("ARRAKIS_KAFKA_LINGER_MS")},
                {"batch_size_bytes", producer_override("ARRAKIS_KAFKA_BATCH_SIZE_BYTES")},
                {"compression", producer_override("ARRAKIS_KAFKA_COMPRESSION")},
                {"absent_override_behavior", "preserve librdkafka defaults except existing zstd compression default"}}},
            {"missing_delivery_callbacks", o.transport == "kafka" ? boost::json::value(missing_ack) : boost::json::value(nullptr)},
            {"histogram", "HdrHistogram_c 0.12.1; microseconds rounded up; 3 significant figures; 1us to 1h; p99.9 may lack statistical support in short runs"},
            {"coordinated_omission", "fixed absolute schedule; every offered event retained; completion minus intended arrival; no synthetic HDR correction added"},
            {"stages", boost::json::object{{"scheduled_to_complete", scheduled.json()}, {"actual_to_complete", actual.json()},
                {"generator_schedule_delay", scheduler.json()}, {"generation_and_serialization", serialization.json()},
                {"enqueue_call", enqueue.json()}, {"enqueue_begin_to_consume", transport.json()},
                {"consume_decode_and_handler", decode.json()}, {"enqueue_begin_to_delivery_callback", ack.json()}}}};
        if (!o.samples.empty()) write_file(o.samples, boost::json::serialize(raw) + "\n");
        const auto encoded = boost::json::serialize(report) + "\n";
        if (!o.output.empty()) write_file(o.output, encoded);
        std::cout << encoded;
        bool invalid_histograms = false;
        for (const auto& stage : report.at("stages").as_object()) {
            const auto& h = stage.value().as_object();
            invalid_histograms = invalid_histograms || h.at("invalid").as_uint64() != 0 || h.at("overflow").as_uint64() != 0;
        }
        if (missing || duplicates || foreign || failures || invalid_histograms || (o.transport == "kafka" && missing_ack)) return 2;
        if (o.verify_stall && scheduled.percentile_us(99) < static_cast<double>(o.stall_ms) * 500.0)
            throw std::runtime_error("stall was hidden from scheduled-arrival latency");
        return 0;
    } catch (const std::exception& error) { std::cerr << "arrakis-stream-benchmark: " << error.what() << '\n'; return 1; }
}
