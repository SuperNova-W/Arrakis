#include "arrakis/streaming/kafka.hpp"

#include <librdkafka/rdkafka.h>

#include <stdexcept>
#include <string>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <atomic>
#include <cstdlib>
#include <memory>

namespace arrakis::streaming {
namespace {
struct DeliveryObserver { std::function<void(bool)> callback; };
struct DeliveryStatus {
    std::atomic<std::uint64_t> broker_failures{};
    std::atomic<std::uint64_t> observer_errors{};
};
struct ConsumerStatus {
    std::atomic<std::uint64_t> transient_errors{};
    std::atomic<std::uint64_t> assignment_epoch{};
    std::string assignment_error;
};
void delivery_report(rd_kafka_t*, const rd_kafka_message_t* message, void* opaque) {
    std::unique_ptr<DeliveryObserver> observer(static_cast<DeliveryObserver*>(message->_private));
    if (observer) {
        try { observer->callback(message->err == RD_KAFKA_RESP_ERR_NO_ERROR); }
        catch (...) {
            // Exceptions must not cross librdkafka's C callback boundary.
            if (opaque != nullptr) ++static_cast<DeliveryStatus*>(opaque)->observer_errors;
        }
    }
    if (message->err != RD_KAFKA_RESP_ERR_NO_ERROR) {
        if (opaque != nullptr) ++static_cast<DeliveryStatus*>(opaque)->broker_failures;
        std::fprintf(stderr, "{\"service\":\"kafka-producer\",\"event\":\"delivery_failure\",\"error\":\"%s\"}\n", rd_kafka_err2str(message->err));
    }
}
void check(rd_kafka_resp_err_t error, const char* action) {
    if (error != RD_KAFKA_RESP_ERR_NO_ERROR) throw std::runtime_error(std::string(action) + ": " + rd_kafka_err2str(error));
}
bool transient_consumer_error(rd_kafka_resp_err_t error) noexcept {
    return error == RD_KAFKA_RESP_ERR__ALL_BROKERS_DOWN ||
        error == RD_KAFKA_RESP_ERR__TRANSPORT || error == RD_KAFKA_RESP_ERR__RESOLVE ||
        error == RD_KAFKA_RESP_ERR_REBALANCE_IN_PROGRESS;
}
bool deferred_commit_error(rd_kafka_resp_err_t error) noexcept {
    switch (error) {
        case RD_KAFKA_RESP_ERR__ALL_BROKERS_DOWN:
        case RD_KAFKA_RESP_ERR__TRANSPORT:
        case RD_KAFKA_RESP_ERR__RESOLVE:
        case RD_KAFKA_RESP_ERR__TIMED_OUT:
        case RD_KAFKA_RESP_ERR_REBALANCE_IN_PROGRESS:
        case RD_KAFKA_RESP_ERR__ASSIGNMENT_LOST:
        case RD_KAFKA_RESP_ERR_REQUEST_TIMED_OUT:
        case RD_KAFKA_RESP_ERR_COORDINATOR_LOAD_IN_PROGRESS:
        case RD_KAFKA_RESP_ERR_COORDINATOR_NOT_AVAILABLE:
        case RD_KAFKA_RESP_ERR_NOT_COORDINATOR:
        case RD_KAFKA_RESP_ERR_ILLEGAL_GENERATION:
        case RD_KAFKA_RESP_ERR_UNKNOWN_MEMBER_ID:
            return true;
        default:
            return false;
    }
}
void handle_auto_offset_reset(rd_kafka_t* handle, const std::string_view topic,
                              const std::int32_t partition) {
    if (partition < 0) throw std::runtime_error("Kafka auto-offset-reset error omitted its partition");
    const std::string topic_name(topic);
    using PartitionList = std::unique_ptr<rd_kafka_topic_partition_list_t,
                                         decltype(&rd_kafka_topic_partition_list_destroy)>;
    PartitionList committed{rd_kafka_topic_partition_list_new(1), &rd_kafka_topic_partition_list_destroy};
    if (!committed) throw std::runtime_error("Could not allocate Kafka committed-offset query");
    auto* committed_partition = rd_kafka_topic_partition_list_add(
        committed.get(), topic_name.c_str(), partition);
    if (committed_partition == nullptr) throw std::runtime_error("Could not add Kafka committed-offset query");
    const auto committed_error = rd_kafka_committed(handle, committed.get(), 5000);
    check(committed_error, "Kafka committed-offset lookup after auto-offset-reset error");

    const auto committed_offset = committed_partition->offset;
    if (committed_partition->err != RD_KAFKA_RESP_ERR_NO_ERROR &&
        committed_partition->err != RD_KAFKA_RESP_ERR__NO_OFFSET)
        check(committed_partition->err, "Kafka partition committed-offset lookup");
    if (committed_partition->err == RD_KAFKA_RESP_ERR__NO_OFFSET ||
        committed_offset == RD_KAFKA_OFFSET_INVALID) {
        throw std::runtime_error("Kafka missing offset after assignment initialization; refusing implicit reset");
    }
    if (committed_partition->err != RD_KAFKA_RESP_ERR_NO_ERROR) {
        check(committed_partition->err, "Kafka partition committed-offset lookup");
    }

    std::int64_t low = RD_KAFKA_OFFSET_INVALID;
    std::int64_t high = RD_KAFKA_OFFSET_INVALID;
    const auto watermark_error = rd_kafka_query_watermark_offsets(
        handle, topic_name.c_str(), partition, &low, &high, 5000);
    check(watermark_error, "Kafka retained-offset range lookup");
    if (committed_offset < low || committed_offset > high) {
        throw std::runtime_error(
            "Kafka committed offset " + std::to_string(committed_offset) + " for " + topic_name + ":" +
            std::to_string(partition) + " is outside retained offset range [" + std::to_string(low) + "," +
            std::to_string(high) + "]; refusing automatic reset to prevent silent data loss");
    }
    throw std::runtime_error(
        "Kafka requested an offset reset for " + topic_name + ":" + std::to_string(partition) +
        " although the committed offset remains within the broker's retained range");
}
void consumer_error_callback(rd_kafka_t*, int error, const char*, void* opaque) {
    if (opaque != nullptr && transient_consumer_error(static_cast<rd_kafka_resp_err_t>(error))) {
        static_cast<ConsumerStatus*>(opaque)->transient_errors.fetch_add(1, std::memory_order_relaxed);
    }
}
// A partition stopped by auto.offset.reset=error cannot be initialized with seek
// on all librdkafka versions. Supply missing offsets before assignment starts it.
void consumer_rebalance_callback(rd_kafka_t* handle, rd_kafka_resp_err_t reason,
                                 rd_kafka_topic_partition_list_t* partitions, void* opaque) noexcept {
    auto& status = *static_cast<ConsumerStatus*>(opaque);
    status.assignment_epoch.fetch_add(1, std::memory_order_relaxed);
    try {
        if (reason == RD_KAFKA_RESP_ERR__ASSIGN_PARTITIONS) {
            if (partitions->cnt > 0)
                check(rd_kafka_committed(handle, partitions, 5000), "Kafka assignment committed-offset lookup");
            for (int i = 0; i < partitions->cnt; ++i) {
                auto& p = partitions->elems[i];
                if (p.err != RD_KAFKA_RESP_ERR_NO_ERROR && p.err != RD_KAFKA_RESP_ERR__NO_OFFSET)
                    check(p.err, "Kafka assignment partition offset lookup");
                if (p.err == RD_KAFKA_RESP_ERR__NO_OFFSET || p.offset == RD_KAFKA_OFFSET_INVALID) {
                    p.offset = RD_KAFKA_OFFSET_BEGINNING;
                    p.err = RD_KAFKA_RESP_ERR_NO_ERROR;
                } else {
                    check(p.err, "Kafka assignment partition offset lookup");
                    std::int64_t low{}, high{};
                    check(rd_kafka_query_watermark_offsets(handle, p.topic, p.partition, &low, &high, 5000),
                          "Kafka assignment retained-offset lookup");
                    if (p.offset < low || p.offset > high)
                        throw std::runtime_error("Kafka committed offset " + std::to_string(p.offset) + " for " +
                            p.topic + ":" + std::to_string(p.partition) + " is outside retained offset range [" +
                            std::to_string(low) + "," + std::to_string(high) + "]; refusing automatic reset to prevent silent data loss");
                }
            }
            check(rd_kafka_assign(handle, partitions), "Kafka assignment");
        } else if (reason == RD_KAFKA_RESP_ERR__REVOKE_PARTITIONS) {
            // Eager range assignment; no auto commits during revocation.
            check(rd_kafka_assign(handle, nullptr), "Kafka revocation");
        } else {
            check(reason, "Kafka rebalance");
        }
    } catch (const std::exception& error) {
        status.assignment_error = error.what();
        static_cast<void>(rd_kafka_assign(handle, nullptr));
    }
}
rd_kafka_conf_t* config(std::string_view brokers, std::string_view client, bool producer,
                         std::string_view transactional_id = {}, bool read_committed = false) {
    auto* raw_conf = rd_kafka_conf_new();
    if (raw_conf == nullptr) throw std::bad_alloc();
    std::unique_ptr<rd_kafka_conf_t, decltype(&rd_kafka_conf_destroy)> conf(raw_conf, &rd_kafka_conf_destroy);
    char error[512]{};
    auto set = [&](const char* key, const char* value) { if (rd_kafka_conf_set(conf.get(), key, value, error, sizeof(error)) != RD_KAFKA_CONF_OK) throw std::runtime_error(std::string("Kafka config ") + key + ": " + error); };
    const auto environment_or = [](const char* name, const char* fallback) {
        const auto* value = std::getenv(name);
        return value == nullptr || *value == '\0' ? fallback : value;
    };
    set("bootstrap.servers", std::string(brokers).c_str()); set("client.id", std::string(client).c_str());
    if (producer) {
        set("acks", "all");
        set("enable.idempotence", "true");
        if (!transactional_id.empty()) set("transactional.id", std::string(transactional_id).c_str());
        set("compression.type", "zstd");
        if (const auto* value = std::getenv("ARRAKIS_KAFKA_LINGER_MS"); value != nullptr && *value != '\0')
            set("linger.ms", value);
        if (const auto* value = std::getenv("ARRAKIS_KAFKA_BATCH_SIZE_BYTES"); value != nullptr && *value != '\0')
            set("batch.size", value);
        if (const auto* value = std::getenv("ARRAKIS_KAFKA_COMPRESSION"); value != nullptr && *value != '\0')
            set("compression.type", value);
        set("delivery.timeout.ms", "30000");
        set("retries", "10");
        set("queue.buffering.max.messages",
            environment_or("ARRAKIS_KAFKA_PRODUCER_MAX_MESSAGES", "50000"));
        set("queue.buffering.max.kbytes",
            environment_or("ARRAKIS_KAFKA_PRODUCER_MAX_KBYTES", "262144"));
        rd_kafka_conf_set_dr_msg_cb(conf.get(), delivery_report);
    }
    else {
        set("enable.auto.commit", "false");
        set("partition.assignment.strategy", "range");
        // Missing offsets are initialized before assignment. Stale committed
        // offsets must fail closed instead of silently skipping expired data.
        set("auto.offset.reset", "error");
        // Synchronous manual commits must have a finite outage bound. A failed
        // commit is deferred for replay, so waiting past the member session
        // timeout only stalls this consumer without improving durability.
        set("socket.timeout.ms", "5000");
        set("session.timeout.ms", "10000");
        set("heartbeat.interval.ms", "3000");
        // A scheduled batch can legitimately have no eligible news. Allow the
        // consumer to subscribe to the broker-created raw topic in that case;
        // the enricher's one-shot mode will persist an empty feature vector.
        set("allow.auto.create.topics", "true");
        if (read_committed) set("isolation.level", "read_committed");
    }
    // Capture librdkafka's resolved values (including library defaults) at
    // runtime so latency artifacts can distinguish configured behavior from
    // assumptions based on this source file.
    const char* const observed[] = {"acks", "linger.ms", "batch.size", "compression.type",
        "enable.idempotence", "fetch.wait.max.ms", "fetch.min.bytes", "isolation.level",
        "auto.offset.reset"};
    std::fprintf(stderr, "{\"component\":\"librdkafka\",\"client_kind\":\"%s\",\"effective_config\":{",
                 producer ? "producer" : "consumer");
    bool first = true;
    for (const auto* name : observed) {
        char value[256]{};
        std::size_t size = sizeof(value);
        if (rd_kafka_conf_get(conf.get(), name, value, &size) != RD_KAFKA_CONF_OK) continue;
        std::fprintf(stderr, "%s\"%s\":\"%s\"", first ? "" : ",", name, value);
        first = false;
    }
    std::fprintf(stderr, "}}\n");
    return conf.release();
}

void check_transaction_error(rd_kafka_error_t* error, std::string_view operation) {
    if (error == nullptr) return;
    const KafkaTransactionErrorFlags flags{
        rd_kafka_error_is_retriable(error) != 0,
        rd_kafka_error_txn_requires_abort(error) != 0,
        rd_kafka_error_is_fatal(error) != 0};
    const std::string message = std::string(operation) + ": " + rd_kafka_error_string(error) +
        " (retriable=" + (flags.retriable ? "true" : "false") +
        ", abort_required=" + (flags.abort_required ? "true" : "false") +
        ", fatal=" + (flags.fatal ? "true" : "false") + ")";
    rd_kafka_error_destroy(error);
    throw KafkaTransactionException(message, flags);
}

std::chrono::milliseconds producer_queue_full_timeout() {
    constexpr long long kDefaultTimeoutMs = 30000;
    constexpr long long kMaximumTimeoutMs = 300000;
    const auto* configured = std::getenv("ARRAKIS_KAFKA_PRODUCER_QUEUE_FULL_TIMEOUT_MS");
    if (configured == nullptr || *configured == '\0') {
        return std::chrono::milliseconds{kDefaultTimeoutMs};
    }

    try {
        std::size_t parsed = 0;
        const auto timeout_ms = std::stoll(configured, &parsed);
        if (parsed != std::string_view{configured}.size() || timeout_ms <= 0 ||
            timeout_ms > kMaximumTimeoutMs) {
            throw std::invalid_argument("outside supported range");
        }
        return std::chrono::milliseconds{timeout_ms};
    } catch (const std::exception&) {
        throw std::invalid_argument(
            "ARRAKIS_KAFKA_PRODUCER_QUEUE_FULL_TIMEOUT_MS must be an integer from 1 to 300000");
    }
}
}

struct KafkaProducer::Impl {
    rd_kafka_t* handle{};
    DeliveryStatus delivery_status;
    std::atomic<std::uint64_t> queue_full_retries{};
    bool transactional{};
    bool transaction_active{};
    bool poisoned{};
};
KafkaProducer::KafkaProducer(std::string_view brokers, std::string_view client_id,
                             std::string_view transactional_id) : impl_(std::make_unique<Impl>()) {
    char error[512]{};
    std::unique_ptr<rd_kafka_conf_t, decltype(&rd_kafka_conf_destroy)> conf(
        config(brokers, client_id, true, transactional_id), &rd_kafka_conf_destroy);
    rd_kafka_conf_set_opaque(conf.get(), &impl_->delivery_status);
    auto* raw_handle = rd_kafka_new(RD_KAFKA_PRODUCER, conf.get(), error, sizeof(error));
    conf.release();
    impl_->handle = raw_handle;
    if (impl_->handle == nullptr) throw std::runtime_error(std::string("Kafka producer: ") + error);
    impl_->transactional = !transactional_id.empty();
    if (impl_->transactional) {
        try {
            check_transaction_error(rd_kafka_init_transactions(impl_->handle, 30000), "Kafka init transactions");
        } catch (...) {
            rd_kafka_destroy(impl_->handle);
            impl_->handle = nullptr;
            throw;
        }
    }
}
KafkaProducer::~KafkaProducer() { if (impl_ && impl_->handle) { if (impl_->transaction_active) { if (auto* error = rd_kafka_abort_transaction(impl_->handle, 5000)) rd_kafka_error_destroy(error); impl_->transaction_active = false; } rd_kafka_flush(impl_->handle, 5000); rd_kafka_destroy(impl_->handle); } }
void KafkaProducer::publish(std::string_view topic, std::string_view key, std::span<const std::byte> payload) {
    publish_observed(topic, key, payload, {});
}
void KafkaProducer::publish_observed(std::string_view topic, std::string_view key,
                                    std::span<const std::byte> payload, std::function<void(bool)> callback) {
    if (impl_ == nullptr || impl_->handle == nullptr || impl_->poisoned)
        throw std::runtime_error("Kafka producer is unavailable or transaction state is uncertain");
    auto observer = callback ? std::make_unique<DeliveryObserver>(DeliveryObserver{std::move(callback)}) : nullptr;
    const std::string topic_name(topic);
    std::unique_ptr<rd_kafka_topic_t, decltype(&rd_kafka_topic_destroy)> kafka_topic{
        rd_kafka_topic_new(impl_->handle, topic_name.c_str(), nullptr), &rd_kafka_topic_destroy};
    if (kafka_topic == nullptr) throw std::runtime_error("Kafka topic creation failed");
    const auto enqueue_timeout = producer_queue_full_timeout();
    const auto enqueue_deadline = std::chrono::steady_clock::now() + enqueue_timeout;
    while (true) {
        const auto enqueue_result = rd_kafka_produce(kafka_topic.get(), RD_KAFKA_PARTITION_UA,
            RD_KAFKA_MSG_F_COPY, const_cast<void*>(static_cast<const void*>(payload.data())), payload.size(),
            key.data(), key.size(), observer.get());
        if (enqueue_result == 0) {
            static_cast<void>(observer.release());
            return;
        }

        const auto enqueue_error = rd_kafka_last_error();
        if (enqueue_error != RD_KAFKA_RESP_ERR__QUEUE_FULL) {
            throw std::runtime_error(std::string("Kafka publish: ") + rd_kafka_err2str(enqueue_error));
        }
        impl_->queue_full_retries.fetch_add(1, std::memory_order_relaxed);
        if (std::chrono::steady_clock::now() >= enqueue_deadline) {
            throw std::runtime_error("Kafka producer queue remained full for " +
                                     std::to_string(enqueue_timeout.count()) +
                                     " ms; refusing to drop the record");
        }

        // Poll delivery callbacks to release queued memory before retrying the
        // same record. Queue capacity is finite in config(); sustained overload
        // remains an explicit failure after the bounded backpressure period.
        rd_kafka_poll(impl_->handle, 50);
    }
}
void KafkaProducer::ensure_topic(std::string_view topic, int partitions, int replication_factor) {
    char error[512]{};
    const std::string topic_name(topic);
    std::unique_ptr<rd_kafka_NewTopic_t, decltype(&rd_kafka_NewTopic_destroy)> new_topic(
        rd_kafka_NewTopic_new(topic_name.c_str(), partitions, replication_factor, error, sizeof(error)),
        &rd_kafka_NewTopic_destroy);
    if (!new_topic) throw std::runtime_error(std::string("Kafka topic definition: ") + error);

    std::unique_ptr<rd_kafka_AdminOptions_t, decltype(&rd_kafka_AdminOptions_destroy)> options(
        rd_kafka_AdminOptions_new(impl_->handle, RD_KAFKA_ADMIN_OP_CREATETOPICS),
        &rd_kafka_AdminOptions_destroy);
    if (!options) throw std::runtime_error("Kafka admin options allocation failed");
    check(rd_kafka_AdminOptions_set_request_timeout(options.get(), 45000, error, sizeof(error)), "Kafka admin request timeout");
    check(rd_kafka_AdminOptions_set_operation_timeout(options.get(), 30000, error, sizeof(error)), "Kafka admin operation timeout");

    std::unique_ptr<rd_kafka_queue_t, decltype(&rd_kafka_queue_destroy)> queue(rd_kafka_queue_new(impl_->handle), &rd_kafka_queue_destroy);
    if (!queue) throw std::runtime_error("Kafka admin queue allocation failed");
    rd_kafka_NewTopic_t* topics[] = {new_topic.get()};
    rd_kafka_CreateTopics(impl_->handle, topics, 1, options.get(), queue.get());
    std::unique_ptr<rd_kafka_event_t, decltype(&rd_kafka_event_destroy)> event(rd_kafka_queue_poll(queue.get(), 45000), &rd_kafka_event_destroy);
    if (!event) throw std::runtime_error("Kafka topic creation timed out");
    check(rd_kafka_event_error(event.get()), "Kafka topic creation request");
    if (rd_kafka_event_type(event.get()) != RD_KAFKA_EVENT_CREATETOPICS_RESULT) throw std::runtime_error("Kafka topic creation returned an unexpected event");
    size_t result_count = 0;
    const auto* results = rd_kafka_CreateTopics_result_topics(rd_kafka_event_CreateTopics_result(event.get()), &result_count);
    if (results == nullptr || result_count != 1) throw std::runtime_error("Kafka topic creation returned no topic result");
    const auto result_error = rd_kafka_topic_result_error(results[0]);
    if (result_error != RD_KAFKA_RESP_ERR_NO_ERROR && result_error != RD_KAFKA_RESP_ERR_TOPIC_ALREADY_EXISTS) {
        throw std::runtime_error(std::string("Kafka topic creation: ") + rd_kafka_err2str(result_error));
    }
}
void KafkaProducer::poll_events(std::chrono::milliseconds timeout) { rd_kafka_poll(impl_->handle, static_cast<int>(timeout.count())); }
void KafkaProducer::flush(std::chrono::milliseconds timeout) {
    if (impl_ == nullptr || impl_->handle == nullptr || impl_->poisoned)
        throw std::runtime_error("Kafka producer is unavailable or transaction state is uncertain");
    check(rd_kafka_flush(impl_->handle, static_cast<int>(timeout.count())), "Kafka flush");
    const auto observer_errors = impl_->delivery_status.observer_errors.load();
    if (observer_errors != 0U) {
        std::fprintf(stderr,
            "{\"service\":\"kafka-producer\",\"event\":\"delivery_observer_error\",\"count\":%llu}\n",
            static_cast<unsigned long long>(observer_errors));
    }
    if (impl_->delivery_status.broker_failures.load() != 0U) {
        if (impl_->transactional) impl_->poisoned = true;
        throw std::runtime_error("Kafka flush observed one or more message delivery failures");
    }
}
bool KafkaProducer::transactional() const noexcept { return impl_ && impl_->transactional && !impl_->poisoned; }
void KafkaProducer::begin_transaction() {
    if (!transactional() || impl_->transaction_active) throw std::logic_error("Kafka producer is not ready to begin a transaction");
    try { check_transaction_error(rd_kafka_begin_transaction(impl_->handle), "Kafka begin transaction"); }
    catch (const KafkaTransactionException& error) {
        if (error.action() != KafkaTransactionRecoveryAction::retry)
            impl_->poisoned = true;
        throw;
    }
    impl_->transaction_active = true;
}
void KafkaProducer::commit_transaction(const std::chrono::milliseconds timeout) {
    if (!transactional() || !impl_->transaction_active || timeout.count() <= 0 ||
        timeout.count() > std::numeric_limits<int>::max()) throw std::logic_error("no active bounded Kafka transaction to commit");
    auto* error = rd_kafka_commit_transaction(impl_->handle, static_cast<int>(timeout.count()));
    if (error != nullptr) {
        const KafkaTransactionErrorFlags flags{
            rd_kafka_error_is_retriable(error) != 0,
            rd_kafka_error_txn_requires_abort(error) != 0,
            rd_kafka_error_is_fatal(error) != 0};
        if (classify_kafka_transaction_error(flags) == KafkaTransactionRecoveryAction::fail_closed) {
            impl_->transaction_active = false;
            impl_->poisoned = true;
        }
        check_transaction_error(error, "Kafka commit transaction");
    } else impl_->transaction_active = false;
    if (delivery_failures() != 0U) {
        impl_->poisoned = true;
        throw std::runtime_error("Kafka transactional commit observed a delivery failure");
    }
}
void KafkaProducer::abort_transaction(const std::chrono::milliseconds timeout) {
    if (!transactional() || !impl_->transaction_active || timeout.count() <= 0 ||
        timeout.count() > std::numeric_limits<int>::max()) throw std::logic_error("no active bounded Kafka transaction to abort");
    auto* error = rd_kafka_abort_transaction(impl_->handle, static_cast<int>(timeout.count()));
    impl_->transaction_active = false;
    if (error != nullptr) impl_->poisoned = true;
    check_transaction_error(error, "Kafka abort transaction");
}
bool KafkaProducer::usable() const noexcept { return impl_ && impl_->handle && !impl_->poisoned; }
std::uint64_t KafkaProducer::delivery_failures() const noexcept {
    return impl_ == nullptr ? 0U : impl_->delivery_status.broker_failures.load();
}
std::uint64_t KafkaProducer::delivery_observer_errors() const noexcept {
    return impl_ == nullptr ? 0U : impl_->delivery_status.observer_errors.load();
}
std::uint64_t KafkaProducer::queue_full_retries() const noexcept {
    return impl_ == nullptr ? 0U : impl_->queue_full_retries.load(std::memory_order_relaxed);
}

struct KafkaConsumer::Impl : ConsumerStatus {
    rd_kafka_t* handle{};
    std::string topic;
    std::atomic<std::uint64_t> commit_deferrals{};
};

struct KafkaConsumerGroupMetadata::Impl {
    explicit Impl(rd_kafka_consumer_group_metadata_t* metadata) : value(metadata) {}
    ~Impl() {
        if (value != nullptr)
            rd_kafka_consumer_group_metadata_destroy(value);
    }
    rd_kafka_consumer_group_metadata_t* value{};
};

KafkaConsumerGroupMetadata::KafkaConsumerGroupMetadata() = default;
KafkaConsumerGroupMetadata::~KafkaConsumerGroupMetadata() = default;
KafkaConsumerGroupMetadata::KafkaConsumerGroupMetadata(
    KafkaConsumerGroupMetadata&&) noexcept = default;
KafkaConsumerGroupMetadata& KafkaConsumerGroupMetadata::operator=(
    KafkaConsumerGroupMetadata&&) noexcept = default;
KafkaConsumerGroupMetadata::KafkaConsumerGroupMetadata(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

void KafkaProducer::send_offsets_to_transaction(const KafkaConsumer& consumer,
    const std::vector<KafkaOffset>& offsets, const std::chrono::milliseconds timeout) {
    send_offsets_to_transaction(consumer.capture_group_metadata(), offsets, timeout);
}

void KafkaProducer::send_offsets_to_transaction(
    const KafkaConsumerGroupMetadata& metadata,
    const std::vector<KafkaOffset>& offsets,
    const std::chrono::milliseconds timeout) {
    if (!transactional() || !impl_->transaction_active || offsets.empty())
        throw std::logic_error("Kafka transaction offset commit requires an active transaction and offsets");
    if (offsets.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) || timeout.count() <= 0 ||
        timeout.count() > std::numeric_limits<int>::max()) throw std::invalid_argument("Kafka transaction bounds are invalid");
    if (metadata.impl_ == nullptr || metadata.impl_->value == nullptr)
        throw std::invalid_argument("Kafka consumer group metadata snapshot is empty");
    auto* partitions = rd_kafka_topic_partition_list_new(static_cast<int>(offsets.size()));
    if (partitions == nullptr) throw std::bad_alloc();
    std::unique_ptr<rd_kafka_topic_partition_list_t, decltype(&rd_kafka_topic_partition_list_destroy)> partition_guard(
        partitions, &rd_kafka_topic_partition_list_destroy);
    for (const auto& offset : offsets) {
        if (offset.topic.empty() || offset.partition < 0 || offset.next_offset < 0)
            throw std::invalid_argument("invalid Kafka transaction offset");
        auto* part = rd_kafka_topic_partition_list_add(partitions, offset.topic.c_str(), offset.partition);
        if (part == nullptr) throw std::bad_alloc();
        part->offset = offset.next_offset;
    }
    try { check_transaction_error(rd_kafka_send_offsets_to_transaction(impl_->handle, partitions, metadata.impl_->value,
        static_cast<int>(timeout.count())), "Kafka send offsets to transaction"); }
    catch (const KafkaTransactionException& error) {
        if (error.action() == KafkaTransactionRecoveryAction::fail_closed)
            impl_->poisoned = true;
        throw;
    }
}
KafkaConsumer::KafkaConsumer(std::string_view brokers, std::string_view group, std::string_view topic,
                             const bool read_committed) : impl_(std::make_unique<Impl>()) {
    std::unique_ptr<rd_kafka_conf_t, decltype(&rd_kafka_conf_destroy)> conf(
        config(brokers, group, false, {}, read_committed), &rd_kafka_conf_destroy);
    char error[512]{};
    if (rd_kafka_conf_set(conf.get(), "group.id", std::string(group).c_str(), error, sizeof(error)) != RD_KAFKA_CONF_OK) throw std::runtime_error(error);
    rd_kafka_conf_set_opaque(conf.get(), static_cast<ConsumerStatus*>(impl_.get()));
    rd_kafka_conf_set_error_cb(conf.get(), consumer_error_callback);
    rd_kafka_conf_set_rebalance_cb(conf.get(), consumer_rebalance_callback);
    impl_->handle = rd_kafka_new(RD_KAFKA_CONSUMER, conf.get(), error, sizeof(error));
    conf.release();
    if (!impl_->handle) throw std::runtime_error(error);
    try {
        rd_kafka_poll_set_consumer(impl_->handle); impl_->topic = topic;
        auto* raw_topics = rd_kafka_topic_partition_list_new(1);
        if (raw_topics == nullptr) throw std::bad_alloc();
        std::unique_ptr<rd_kafka_topic_partition_list_t, decltype(&rd_kafka_topic_partition_list_destroy)> topics(
            raw_topics, &rd_kafka_topic_partition_list_destroy);
        if (rd_kafka_topic_partition_list_add(topics.get(), impl_->topic.c_str(), RD_KAFKA_PARTITION_UA) == nullptr)
            throw std::bad_alloc();
        check(rd_kafka_subscribe(impl_->handle, topics.get()), "Kafka subscribe");
    } catch (...) {
        static_cast<void>(rd_kafka_consumer_close(impl_->handle));
        rd_kafka_destroy(impl_->handle);
        impl_->handle = nullptr;
        throw;
    }
}
KafkaConsumer::~KafkaConsumer() { if (impl_ && impl_->handle) { rd_kafka_consumer_close(impl_->handle); rd_kafka_destroy(impl_->handle); } }
std::optional<KafkaRecord> KafkaConsumer::poll(std::chrono::milliseconds timeout) {
    rd_kafka_message_t* message = rd_kafka_consumer_poll(impl_->handle, static_cast<int>(timeout.count()));
    if (!impl_->assignment_error.empty()) {
        if (message) rd_kafka_message_destroy(message);
        throw std::runtime_error(impl_->assignment_error);
    }
    if (!message) return std::nullopt;
    if (message->err) {
        const std::string error = rd_kafka_message_errstr(message);
        const auto code = message->err;
        const auto partition = message->partition;
        rd_kafka_message_destroy(message);
        if (code == RD_KAFKA_RESP_ERR__TIMED_OUT || code == RD_KAFKA_RESP_ERR__PARTITION_EOF) return std::nullopt;
        if (transient_consumer_error(code)) return std::nullopt;
        if (code == RD_KAFKA_RESP_ERR__AUTO_OFFSET_RESET) {
            handle_auto_offset_reset(impl_->handle, impl_->topic, partition);
            return std::nullopt;
        }
        throw std::runtime_error(error);
    }
    const std::string key = message->key == nullptr ? std::string{} : std::string(static_cast<const char*>(message->key), message->key_len);
    KafkaRecord result{impl_->topic, key, {}, message->partition, message->offset};
    result.payload.resize(message->len); std::memcpy(result.payload.data(), message->payload, message->len); rd_kafka_message_destroy(message); return result;
}
bool KafkaConsumer::commit(const KafkaRecord& record) {
    return commit_position(record.topic, record.partition, checked_next_offset(record.offset));
}
bool KafkaConsumer::commit_position(std::string_view topic, std::int32_t partition, std::int64_t next_offset) {
    if (topic.empty() || partition < 0 || next_offset < 0) {
        throw std::invalid_argument("invalid Kafka commit position");
    }
    if (topic != impl_->topic) {
        throw std::invalid_argument("Kafka consumer cannot commit a topic it is not subscribed to");
    }
    const auto assignment = assigned_partitions();
    if (std::find(assignment.begin(), assignment.end(), partition) == assignment.end()) {
        impl_->commit_deferrals.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const std::string topic_name(topic);
    auto* list = rd_kafka_topic_partition_list_new(1);
    auto* item = rd_kafka_topic_partition_list_add(list, topic_name.c_str(), partition);
    item->offset = next_offset;
    const auto error = rd_kafka_commit(impl_->handle, list, 0);
    const auto partition_error = item->err;
    rd_kafka_topic_partition_list_destroy(list);
    if (error != RD_KAFKA_RESP_ERR_NO_ERROR) {
        if (deferred_commit_error(error)) {
            impl_->commit_deferrals.fetch_add(1, std::memory_order_relaxed);
            if (transient_consumer_error(error)) {
                impl_->transient_errors.fetch_add(1, std::memory_order_relaxed);
            }
            return false;
        }
        check(error, "Kafka commit");
    }
    if (partition_error != RD_KAFKA_RESP_ERR_NO_ERROR) {
        if (deferred_commit_error(partition_error)) {
            impl_->commit_deferrals.fetch_add(1, std::memory_order_relaxed);
            if (transient_consumer_error(partition_error)) {
                impl_->transient_errors.fetch_add(1, std::memory_order_relaxed);
            }
            return false;
        }
        check(partition_error, "Kafka partition offset commit");
    }
    return true;
}
KafkaOffsetState KafkaConsumer::offset_state(std::string_view topic, std::int32_t partition) const {
    if (topic.empty() || topic != impl_->topic || partition < 0)
        throw std::invalid_argument("invalid Kafka offset-state request");
    auto* raw = rd_kafka_topic_partition_list_new(1);
    if (raw == nullptr) throw std::bad_alloc();
    std::unique_ptr<rd_kafka_topic_partition_list_t, decltype(&rd_kafka_topic_partition_list_destroy)> list(
        raw, &rd_kafka_topic_partition_list_destroy);
    auto* item = rd_kafka_topic_partition_list_add(list.get(), std::string(topic).c_str(), partition);
    if (item == nullptr) throw std::bad_alloc();
    check(rd_kafka_committed(impl_->handle, list.get(), 5000), "Kafka committed offset query");
    KafkaOffsetState state;
    if (item->err != RD_KAFKA_RESP_ERR_NO_ERROR && item->err != RD_KAFKA_RESP_ERR__NO_OFFSET)
        check(item->err, "Kafka partition committed offset query");
    if (item->err == RD_KAFKA_RESP_ERR_NO_ERROR && item->offset >= 0) {
        state.has_committed_offset = true;
        state.committed_offset = item->offset;
    }
    check(rd_kafka_query_watermark_offsets(impl_->handle, std::string(topic).c_str(), partition,
                                           &state.retained_low_offset, &state.retained_high_offset, 5000),
          "Kafka retained offset range query");
    return state;
}
std::int32_t KafkaConsumer::topic_partition_count(std::string_view topic) const {
    if (topic.empty() || topic != impl_->topic) throw std::invalid_argument("invalid Kafka topic metadata request");
    const rd_kafka_metadata_t* raw_metadata = nullptr;
    check(rd_kafka_metadata(impl_->handle, 1, nullptr, &raw_metadata, 5000), "Kafka topic metadata lookup");
    std::unique_ptr<const rd_kafka_metadata_t, decltype(&rd_kafka_metadata_destroy)> metadata(
        raw_metadata, &rd_kafka_metadata_destroy);
    for (int topic_index = 0; topic_index < metadata->topic_cnt; ++topic_index) {
        const auto& candidate = metadata->topics[topic_index];
        if (topic != candidate.topic) continue;
        if (candidate.err != RD_KAFKA_RESP_ERR_NO_ERROR)
            check(candidate.err, "Kafka topic metadata result");
        if (candidate.partition_cnt <= 0) throw std::runtime_error("Kafka input topic has no partitions");
        return candidate.partition_cnt;
    }
    throw std::runtime_error("Kafka input topic is absent from broker metadata");
}
void KafkaConsumer::seek(std::string_view topic, std::int32_t partition, std::int64_t offset) {
    if (topic.empty() || topic != impl_->topic || partition < 0 || offset < 0)
        throw std::invalid_argument("invalid Kafka seek request");
    const auto assignment = assigned_partitions();
    if (std::find(assignment.begin(), assignment.end(), partition) == assignment.end())
        throw std::runtime_error("cannot seek a Kafka partition that is not assigned");
    auto* raw = rd_kafka_topic_partition_list_new(1);
    if (raw == nullptr) throw std::bad_alloc();
    std::unique_ptr<rd_kafka_topic_partition_list_t, decltype(&rd_kafka_topic_partition_list_destroy)> list(
        raw, &rd_kafka_topic_partition_list_destroy);
    auto* item = rd_kafka_topic_partition_list_add(list.get(), std::string(topic).c_str(), partition);
    if (item == nullptr) throw std::bad_alloc();
    item->offset = offset;
    check_transaction_error(rd_kafka_seek_partitions(impl_->handle, list.get(), 5000), "Kafka partition seek");
    if (item->err != RD_KAFKA_RESP_ERR_NO_ERROR) check(item->err, "Kafka partition seek");
}
bool KafkaConsumer::assigned() const noexcept {
    return !assigned_partitions().empty();
}

std::vector<std::int32_t> KafkaConsumer::assigned_partitions() const {
    if (impl_ == nullptr || impl_->handle == nullptr) return {};
    rd_kafka_topic_partition_list_t* assignment = nullptr;
    if (rd_kafka_assignment(impl_->handle, &assignment) != RD_KAFKA_RESP_ERR_NO_ERROR || assignment == nullptr) return {};
    std::vector<std::int32_t> partitions;
    partitions.reserve(static_cast<std::size_t>(assignment->cnt));
    for (int index = 0; index < assignment->cnt; ++index) {
        partitions.push_back(assignment->elems[index].partition);
    }
    rd_kafka_topic_partition_list_destroy(assignment);
    return partitions;
}

std::uint64_t KafkaConsumer::assignment_epoch() const noexcept {
    return impl_ == nullptr ? 0U : impl_->assignment_epoch.load(std::memory_order_relaxed);
}

namespace {
bool set_partition_paused(rd_kafka_t *handle,
                          const std::string_view assigned_topic,
                          const std::string_view topic,
                          const std::int32_t partition,
                          const bool paused) {
    if (handle == nullptr || topic.empty() || topic != assigned_topic ||
        partition < 0)
        throw std::invalid_argument("invalid Kafka partition pause request");
    const auto assignment = [&] {
        rd_kafka_topic_partition_list_t *raw = nullptr;
        check(rd_kafka_assignment(handle, &raw),
              "Kafka assignment lookup before pause/resume");
        std::unique_ptr<rd_kafka_topic_partition_list_t,
                        decltype(&rd_kafka_topic_partition_list_destroy)>
            list(raw, &rd_kafka_topic_partition_list_destroy);
        std::vector<std::int32_t> result;
        if (list != nullptr) {
            result.reserve(static_cast<std::size_t>(list->cnt));
            for (int index = 0; index < list->cnt; ++index)
                result.push_back(list->elems[index].partition);
        }
        return result;
    }();
    if (std::find(assignment.begin(), assignment.end(), partition) ==
        assignment.end())
        return false;

    auto *raw = rd_kafka_topic_partition_list_new(1);
    if (raw == nullptr)
        throw std::bad_alloc();
    std::unique_ptr<rd_kafka_topic_partition_list_t,
                    decltype(&rd_kafka_topic_partition_list_destroy)>
        list(raw, &rd_kafka_topic_partition_list_destroy);
    auto *item = rd_kafka_topic_partition_list_add(
        list.get(), std::string(topic).c_str(), partition);
    if (item == nullptr)
        throw std::bad_alloc();
    const auto error = paused
        ? rd_kafka_pause_partitions(handle, list.get())
        : rd_kafka_resume_partitions(handle, list.get());
    check(error, paused ? "Kafka partition pause" : "Kafka partition resume");
    if (item->err != RD_KAFKA_RESP_ERR_NO_ERROR)
        check(item->err, paused ? "Kafka partition pause result"
                                : "Kafka partition resume result");
    return true;
}
} // namespace

bool KafkaConsumer::pause_partition(const std::string_view topic,
                                    const std::int32_t partition) {
    return set_partition_paused(impl_->handle, impl_->topic, topic, partition,
                                true);
}

bool KafkaConsumer::resume_partition(const std::string_view topic,
                                     const std::int32_t partition) {
    return set_partition_paused(impl_->handle, impl_->topic, topic, partition,
                                false);
}

KafkaConsumerGroupMetadata KafkaConsumer::capture_group_metadata() const {
    if (impl_ == nullptr || impl_->handle == nullptr)
        throw std::runtime_error("Kafka consumer is unavailable for metadata capture");
    auto *metadata = rd_kafka_consumer_group_metadata(impl_->handle);
    if (metadata == nullptr)
        throw std::runtime_error("Kafka consumer group metadata is unavailable");
    return KafkaConsumerGroupMetadata(
        std::make_unique<KafkaConsumerGroupMetadata::Impl>(metadata));
}

std::uint64_t KafkaConsumer::transient_errors() const noexcept {
    return impl_ == nullptr ? 0U : impl_->transient_errors.load(std::memory_order_relaxed);
}

std::uint64_t KafkaConsumer::commit_deferrals() const noexcept {
    return impl_ == nullptr ? 0U : impl_->commit_deferrals.load(std::memory_order_relaxed);
}

std::optional<KafkaConsumerLag> KafkaConsumer::estimated_lag() {
    if (impl_ == nullptr || impl_->handle == nullptr) return std::nullopt;
    rd_kafka_topic_partition_list_t* assignment = nullptr;
    const auto assignment_error = rd_kafka_assignment(impl_->handle, &assignment);
    std::unique_ptr<rd_kafka_topic_partition_list_t, decltype(&rd_kafka_topic_partition_list_destroy)>
        partitions(assignment, &rd_kafka_topic_partition_list_destroy);
    if (assignment_error != RD_KAFKA_RESP_ERR_NO_ERROR || !partitions || partitions->cnt == 0) {
        return std::nullopt;
    }

    const auto position_error = rd_kafka_position(impl_->handle, partitions.get());
    if (position_error != RD_KAFKA_RESP_ERR_NO_ERROR) return std::nullopt;

    KafkaConsumerLag result{};
    result.assigned_partitions = static_cast<std::uint32_t>(partitions->cnt);
    for (int index = 0; index < partitions->cnt; ++index) {
        const auto& partition = partitions->elems[index];
        if (partition.err != RD_KAFKA_RESP_ERR_NO_ERROR || partition.offset < 0 ||
            partition.offset == RD_KAFKA_OFFSET_INVALID) continue;
        std::int64_t low = RD_KAFKA_OFFSET_INVALID;
        std::int64_t high = RD_KAFKA_OFFSET_INVALID;
        if (rd_kafka_get_watermark_offsets(
                impl_->handle, partition.topic, partition.partition, &low, &high) != RD_KAFKA_RESP_ERR_NO_ERROR ||
            high < 0) {
            continue;
        }
        const auto lag = std::max<std::int64_t>(0, high - partition.offset);
        result.by_partition[partition.partition] = static_cast<std::uint64_t>(lag);
        result.messages += static_cast<std::uint64_t>(lag);
        ++result.partitions;
    }
    return result.partitions == 0 ? std::nullopt : std::optional<KafkaConsumerLag>(result);
}
}
