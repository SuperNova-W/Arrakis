#include "arrakis/bar_aggregator/concurrent_dispatch.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
std::uint64_t parse_count(const char *text) {
  std::uint64_t result{};
  const auto length = std::char_traits<char>::length(text);
  const auto [end, error] = std::from_chars(text, text + length, result);
  if (error != std::errc{} || end != text + length || result == 0U)
    throw std::invalid_argument("record count must be a positive integer");
  return result;
}

std::uint64_t percentile(const std::vector<std::uint64_t> &sorted,
                         const double quantile) {
  const auto index = static_cast<std::size_t>(
      quantile * static_cast<double>(sorted.size() - 1U));
  return sorted[index];
}
} // namespace

int main(int argc, char **argv) {
  try {
    const std::uint64_t count = argc > 1 ? parse_count(argv[1]) : 1'000'000U;
    arrakis::bar_aggregator::BoundedQueue<std::uint64_t> queue(4096U);
    std::vector<std::uint64_t> latency_ns;
    latency_ns.reserve(static_cast<std::size_t>(count));
    const auto started = std::chrono::steady_clock::now();
    std::thread consumer([&] {
      for (std::uint64_t index = 0; index < count; ++index) {
        while (true) {
          auto sent_at = queue.pop_for(std::chrono::milliseconds(100));
          if (!sent_at)
            continue;
          const auto received_at = std::chrono::steady_clock::now();
          latency_ns.push_back(static_cast<std::uint64_t>(
              std::chrono::duration_cast<std::chrono::nanoseconds>(
                  received_at.time_since_epoch())
                  .count()) - *sent_at);
          break;
        }
      }
    });
    for (std::uint64_t index = 0; index < count; ++index) {
      const auto now = std::chrono::steady_clock::now();
      auto sent_at = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              now.time_since_epoch())
              .count());
      while (!queue.try_push(std::move(sent_at)))
        std::this_thread::yield();
    }
    consumer.join();
    const auto elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - started).count();
    std::sort(latency_ns.begin(), latency_ns.end());
    std::cout << "queue=mutex_condition_variable\n"
              << "records=" << count << '\n'
              << "capacity=" << queue.capacity() << '\n'
              << "elapsed_seconds=" << elapsed << '\n'
              << "throughput_records_per_second="
              << static_cast<double>(count) / elapsed << '\n'
              << "enqueue_to_dequeue_p50_ns=" << percentile(latency_ns, 0.50)
              << '\n'
              << "enqueue_to_dequeue_p95_ns=" << percentile(latency_ns, 0.95)
              << '\n'
              << "enqueue_to_dequeue_p99_ns=" << percentile(latency_ns, 0.99)
              << '\n';
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "queue microbenchmark failed: " << error.what() << '\n';
    return 2;
  }
}
