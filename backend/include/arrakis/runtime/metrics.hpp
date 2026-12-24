#pragma once

#include <atomic>
#include <cstdint>
#include <chrono>
#include <memory>
#include <string>
#include <utility>

namespace arrakis::runtime {
class Metrics {
public:
    Metrics();
    ~Metrics();
    Metrics(const Metrics&) = delete;
    Metrics& operator=(const Metrics&) = delete;
    void increment(const std::string& name, std::uint64_t value = 1);
    void set(const std::string& name, std::int64_t value);
    void set_seconds(const std::string& name, double seconds);
    void observe_seconds(const std::string& name, double seconds);
    [[nodiscard]] std::string render() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class ScopedMetricsTimer {
public:
    ScopedMetricsTimer(Metrics& metrics, std::string name)
        : metrics_(metrics), name_(std::move(name)), start_(std::chrono::steady_clock::now()) {}
    ~ScopedMetricsTimer() noexcept {
        try {
            metrics_.observe_seconds(name_, std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start_).count());
        } catch (...) {
        }
    }
    ScopedMetricsTimer(const ScopedMetricsTimer&) = delete;
    ScopedMetricsTimer& operator=(const ScopedMetricsTimer&) = delete;
private:
    Metrics& metrics_;
    std::string name_;
    std::chrono::steady_clock::time_point start_;
};
class MetricsServer {
public:
    MetricsServer(Metrics& metrics, std::uint16_t port);
    ~MetricsServer();
    MetricsServer(const MetricsServer&) = delete;
    MetricsServer& operator=(const MetricsServer&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace arrakis::runtime
