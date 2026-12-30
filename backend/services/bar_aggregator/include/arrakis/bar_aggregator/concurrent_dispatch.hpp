#pragma once

#include <chrono>
#include <charconv>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace arrakis::bar_aggregator {

struct HybridWorkerConfig final {
  std::size_t worker_count{1U};
  std::size_t queue_capacity{64U};
};

[[nodiscard]] inline std::size_t parse_hybrid_worker_setting(
    const std::string_view value, const std::string_view variable) {
  if (value.empty())
    throw std::invalid_argument(std::string(variable) +
                                " must be a positive integer");
  std::size_t parsed{};
  const auto result = std::from_chars(value.data(), value.data() + value.size(),
                                      parsed);
  if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
    throw std::invalid_argument(std::string(variable) +
                                " must be a positive integer");
  if (parsed == 0U)
    throw std::invalid_argument(std::string(variable) +
                                " must be a positive integer");
  return parsed;
}

[[nodiscard]] inline HybridWorkerConfig parse_hybrid_worker_config(
    const std::optional<std::string_view> workers,
    const std::optional<std::string_view> queue_capacity) {
  HybridWorkerConfig config;
  if (workers)
    config.worker_count = parse_hybrid_worker_setting(
        *workers, "ARRAKIS_HYBRID_WORKERS");
  if (config.worker_count != 1U &&
      (config.worker_count < 2U || config.worker_count > 6U))
    throw std::invalid_argument(
        "ARRAKIS_HYBRID_WORKERS must be unset, 1, or an integer from 2 through 6");
  if (queue_capacity)
    config.queue_capacity = parse_hybrid_worker_setting(
        *queue_capacity, "ARRAKIS_HYBRID_WORKER_QUEUE_CAPACITY");
  return config;
}

template <typename T> class BoundedQueue final {
public:
  explicit BoundedQueue(const std::size_t capacity) : capacity_(capacity) {
    if (capacity_ == 0U)
      throw std::invalid_argument("bounded queue capacity must be positive");
  }

  BoundedQueue(const BoundedQueue &) = delete;
  BoundedQueue &operator=(const BoundedQueue &) = delete;

  [[nodiscard]] bool try_push(T &&value) {
    {
      std::lock_guard lock(mutex_);
      if (closed_ || values_.size() == capacity_)
        return false;
      values_.push_back(std::move(value));
    }
    ready_.notify_one();
    return true;
  }

  [[nodiscard]] bool push_wait(T &&value) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return closed_ || values_.size() < capacity_; });
    if (closed_)
      return false;
    values_.push_back(std::move(value));
    lock.unlock();
    ready_.notify_one();
    return true;
  }

  [[nodiscard]] std::optional<T>
  pop_for(const std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    ready_.wait_for(lock, timeout,
                    [&] { return closed_ || !values_.empty(); });
    if (values_.empty())
      return std::nullopt;
    T value = std::move(values_.front());
    values_.pop_front();
    changed_.notify_one();
    return value;
  }

  // Worker threads use this form so an idle interval does not look like a
  // shutdown signal. close() wakes waiters; already queued values are drained
  // before an empty, closed queue returns nullopt.
  [[nodiscard]] std::optional<T> wait_pop() {
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [&] { return closed_ || !values_.empty(); });
    if (values_.empty())
      return std::nullopt;
    T value = std::move(values_.front());
    values_.pop_front();
    changed_.notify_one();
    return value;
  }

  void close() {
    {
      std::lock_guard lock(mutex_);
      closed_ = true;
    }
    ready_.notify_all();
    changed_.notify_all();
  }

  void fail_close() {
    {
      std::lock_guard lock(mutex_);
      closed_ = true;
      values_.clear();
    }
    ready_.notify_all();
    changed_.notify_all();
  }

  [[nodiscard]] std::size_t size() const {
    std::lock_guard lock(mutex_);
    return values_.size();
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

private:
  const std::size_t capacity_;
  mutable std::mutex mutex_;
  std::condition_variable ready_;
  std::condition_variable changed_;
  std::deque<T> values_;
  bool closed_{};
};

template <typename T> class PartitionDispatcher final {
public:
  using PauseCallback = void (*)(void *, std::int32_t, bool);

  PartitionDispatcher(const std::size_t worker_count,
                      const std::size_t queue_capacity,
                      const std::size_t pending_per_partition = 1U)
      : pending_per_partition_(pending_per_partition) {
    if (worker_count == 0U || pending_per_partition_ == 0U)
      throw std::invalid_argument(
          "worker count and pending capacity must be positive");
    queues_.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i)
      queues_.push_back(std::make_unique<BoundedQueue<T>>(queue_capacity));
  }

  [[nodiscard]] std::size_t worker_for(const std::int32_t partition) const {
    if (partition < 0)
      throw std::invalid_argument("Kafka partition must be non-negative");
    return static_cast<std::size_t>(partition) % queues_.size();
  }

  // Called only by the poll thread. A false result means the bounded pending
  // allowance was exhausted; the caller must fail closed so Kafka replays it.
  [[nodiscard]] bool dispatch(const std::int32_t partition, T &&value,
                              PauseCallback pause_callback = nullptr,
                              void *callback_context = nullptr) {
    if (partition < 0)
      throw std::invalid_argument("Kafka partition must be non-negative");
    auto &queue = *queues_[worker_for(partition)];
    std::lock_guard lock(pending_mutex_);
    auto found = pending_.find(partition);
    if (found != pending_.end()) {
      if (found->second.size() >= pending_per_partition_)
        return false;
      found->second.push_back(std::move(value));
      return true;
    }
    if (queue.try_push(std::move(value)))
      return true;
    auto &pending = pending_[partition];
    pending.push_back(std::move(value));
    if (pause_callback != nullptr)
      pause_callback(callback_context, partition, true);
    return true;
  }

  // Called by the poll thread after it has continued polling/servicing events.
  // A partition is resumed only after its retained record is enqueued.
  void drain_pending(PauseCallback pause_callback = nullptr,
                     void *callback_context = nullptr) {
    std::lock_guard lock(pending_mutex_);
    for (auto it = pending_.begin(); it != pending_.end();) {
      auto &queue = *queues_[worker_for(it->first)];
      while (!it->second.empty() && queue.try_push(std::move(it->second.front())))
        it->second.pop_front();
      if (it->second.empty()) {
        if (pause_callback != nullptr)
          pause_callback(callback_context, it->first, false);
        it = pending_.erase(it);
      } else {
        ++it;
      }
    }
  }

  [[nodiscard]] BoundedQueue<T> &queue(const std::size_t worker) {
    return *queues_.at(worker);
  }
  [[nodiscard]] const BoundedQueue<T> &queue(const std::size_t worker) const {
    return *queues_.at(worker);
  }

  void close() {
    for (auto &queue : queues_)
      queue->close();
  }

  void fail_close() {
    for (auto &queue : queues_)
      queue->fail_close();
    std::lock_guard lock(pending_mutex_);
    pending_.clear();
  }

  [[nodiscard]] std::size_t pending_count() const {
    std::lock_guard lock(pending_mutex_);
    std::size_t count = 0U;
    for (const auto &[partition, records] : pending_) {
      static_cast<void>(partition);
      count += records.size();
    }
    return count;
  }

private:
  const std::size_t pending_per_partition_;
  std::vector<std::unique_ptr<BoundedQueue<T>>> queues_;
  mutable std::mutex pending_mutex_;
  std::map<std::int32_t, std::deque<T>> pending_;
};

class PartitionWorkerPool final {
public:
  using Work = std::function<void()>;
  using PauseCallback = void (*)(void *, std::int32_t, bool);

  PartitionWorkerPool(const std::size_t worker_count,
                      const std::size_t queue_capacity,
                      const std::size_t pending_per_partition = 1U)
      : dispatcher_(worker_count, queue_capacity, pending_per_partition) {
    workers_.reserve(worker_count);
    try {
      for (std::size_t index = 0; index < worker_count; ++index) {
        workers_.emplace_back([this, index] {
          while (auto work = dispatcher_.queue(index).wait_pop()) {
            try {
              (*work)();
            } catch (...) {
              {
                std::lock_guard lock(failure_mutex_);
                if (!failure_)
                  failure_ = std::current_exception();
              }
              // Keep draining this worker's already accepted FIFO. The
              // poller observes the stored failure and shuts the process
              // down after all accepted tasks are released for replay.
              dispatcher_.close();
            }
          }
        });
      }
    } catch (...) {
      dispatcher_.close();
      join();
      throw;
    }
  }

  ~PartitionWorkerPool() { shutdown(); }
  PartitionWorkerPool(const PartitionWorkerPool &) = delete;
  PartitionWorkerPool &operator=(const PartitionWorkerPool &) = delete;

  template <typename Callable>
  [[nodiscard]] bool dispatch(const std::int32_t partition, Callable &&work,
                              PauseCallback pause_callback = nullptr,
                              void *callback_context = nullptr) {
    rethrow_failure();
    Work task(std::forward<Callable>(work));
    return dispatcher_.dispatch(partition, std::move(task), pause_callback,
                                callback_context);
  }

  void drain_pending(PauseCallback pause_callback = nullptr,
                     void *callback_context = nullptr) {
    dispatcher_.drain_pending(pause_callback, callback_context);
  }

  [[nodiscard]] std::vector<std::size_t> queue_depths() const {
    std::vector<std::size_t> depths;
    depths.reserve(workers_.size());
    for (std::size_t index = 0; index < workers_.size(); ++index)
      depths.push_back(dispatcher_.queue(index).size());
    return depths;
  }

  [[nodiscard]] std::size_t pending_count() const {
    return dispatcher_.pending_count();
  }

  void rethrow_failure() const {
    std::lock_guard lock(failure_mutex_);
    if (failure_)
      std::rethrow_exception(failure_);
  }

  void shutdown() noexcept {
    if (shutdown_)
      return;
    shutdown_ = true;
    dispatcher_.close();
    join();
  }

private:
  void join() noexcept {
    for (auto &worker : workers_)
      if (worker.joinable())
        worker.join();
  }

  PartitionDispatcher<Work> dispatcher_;
  std::vector<std::thread> workers_;
  mutable std::mutex failure_mutex_;
  std::exception_ptr failure_;
  bool shutdown_{};
};

class SerialCommitter final {
public:
  using Work = std::function<void()>;

  explicit SerialCommitter(const std::size_t queue_capacity)
      : queue_(queue_capacity), worker_([this] { run(); }) {}
  ~SerialCommitter() { shutdown(); }
  SerialCommitter(const SerialCommitter &) = delete;
  SerialCommitter &operator=(const SerialCommitter &) = delete;

  [[nodiscard]] bool submit(Work &&work) {
    rethrow_failure();
    return queue_.push_wait(std::move(work));
  }

  [[nodiscard]] std::size_t queue_depth() const { return queue_.size(); }

  void rethrow_failure() const {
    std::lock_guard lock(failure_mutex_);
    if (failure_)
      std::rethrow_exception(failure_);
  }

  void shutdown() noexcept {
    if (shutdown_)
      return;
    shutdown_ = true;
    queue_.close();
    if (worker_.joinable())
      worker_.join();
  }

private:
  void run() noexcept {
    try {
      while (auto work = queue_.wait_pop())
        (*work)();
    } catch (...) {
      std::lock_guard lock(failure_mutex_);
      failure_ = std::current_exception();
      queue_.fail_close();
    }
  }

  BoundedQueue<Work> queue_;
  std::thread worker_;
  mutable std::mutex failure_mutex_;
  std::exception_ptr failure_;
  bool shutdown_{};
};

class PartitionQuiescence final {
public:
  [[nodiscard]] bool admit(const std::int32_t partition) {
    if (partition < 0)
      throw std::invalid_argument("Kafka partition must be non-negative");
    std::lock_guard lock(mutex_);
    if (revoked_.contains(partition))
      return false;
    ++in_flight_[partition];
    return true;
  }

  void complete(const std::int32_t partition) {
    std::lock_guard lock(mutex_);
    const auto found = in_flight_.find(partition);
    if (found == in_flight_.end() || found->second == 0U)
      throw std::logic_error("partition completion has no matching admission");
    --found->second;
    if (found->second == 0U)
      in_flight_.erase(found);
    changed_.notify_all();
  }

  // The rebalance owner prevents new admissions before waiting for accepted
  // records to finish their durable checkpoint/commit handshake.
  void quiesce(const std::set<std::int32_t> &partitions,
               const std::function<void()> &poll_thread_service = {}) {
    std::unique_lock lock(mutex_);
    revoked_.insert(partitions.begin(), partitions.end());
    const auto drained = [&] {
      for (const auto partition : partitions) {
        if (in_flight_.contains(partition))
          return false;
      }
      return true;
    };
    if (!poll_thread_service) {
      changed_.wait(lock, drained);
      return;
    }
    while (!drained()) {
      lock.unlock();
      poll_thread_service();
      lock.lock();
      if (!drained())
        changed_.wait_for(lock, std::chrono::milliseconds(10));
    }
  }

  void assign(const std::set<std::int32_t> &partitions) {
    std::lock_guard lock(mutex_);
    for (const auto partition : partitions) {
      if (in_flight_.contains(partition))
        throw std::logic_error("cannot reassign a partition before quiescence");
      revoked_.erase(partition);
    }
  }

private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::map<std::int32_t, std::size_t> in_flight_;
  std::set<std::int32_t> revoked_;
};

} // namespace arrakis::bar_aggregator
