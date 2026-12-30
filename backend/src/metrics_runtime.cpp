#include "arrakis/runtime/metrics.hpp"
#include <boost/asio.hpp>
#include <map>
#include <mutex>
#include <thread>
#include <chrono>
#include <array>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace arrakis::runtime {
namespace {
constexpr std::array<double, 21> kHistogramBounds{
    0.0001, 0.0005, 0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1,
    0.25, 0.5, 1.0, 2.5, 5.0, 10.0, 15.0, 20.0, 25.0, 30.0, 45.0, 60.0};
std::pair<std::string, std::string> split_series(const std::string& series) {
    const auto brace = series.find('{');
    if (brace == std::string::npos) return {series, {}};
    return {series.substr(0, brace), series.substr(brace)};
}
std::string help_text(const std::string& family) {
    if (family == "arrakis_event_time_lag_seconds") return "Wall clock minus trade event time at aggregator consume; excludes future timestamps.";
    if (family == "arrakis_watermark_lag_seconds") return "Maximum accepted event time minus current watermark for a configured symbol.";
    if (family == "arrakis_late_events_total") return "Unique valid trade events routed to the late-event side output.";
    if (family == "arrakis_market_events_processed_total") return "Unique valid supported trade events processed by bar aggregation.";
    if (family == "arrakis_dedup_exact_duplicates_total") return "Exact duplicate occurrences found by the durable occurrence check.";
    if (family == "arrakis_dedup_exact_ledger_checkpoint_checks_total") return "Exact identity insert checks attempted in the PostgreSQL per-record checkpoint transaction.";
    if (family == "arrakis_dedup_total") return "Valid supported occurrence-ledger lookup attempts used as dedup denominator.";
    if (family == "arrakis_checkpoint_duration_seconds") return "Duration of a PostgreSQL checkpoint transaction or Kafka transaction.";
    if (family == "kafka_consumer_partition_lag_messages") return "Broker high watermark minus current consumer position by assigned partition.";
    if (family == "arrakis_stage_duration_seconds") return "Monotonic duration of one bounded streaming pipeline stage.";
    return family;
}
struct Histogram {
    std::array<std::uint64_t, kHistogramBounds.size()> cumulative_buckets{};
    std::uint64_t count{};
    double sum{};
};
}
struct Metrics::Impl {
    mutable std::mutex mutex;
    std::map<std::string, double> values;
    std::map<std::string, Histogram> histograms;
    std::map<std::string, std::string> types;
};
Metrics::Metrics():impl_(std::make_unique<Impl>()) {}
Metrics::~Metrics() = default;
void Metrics::increment(const std::string& name, std::uint64_t value) { std::lock_guard lock(impl_->mutex); impl_->values[name] += static_cast<double>(static_cast<std::int64_t>(value)); impl_->types[split_series(name).first] = "counter"; }
void Metrics::set(const std::string& name, std::int64_t value) { std::lock_guard lock(impl_->mutex); impl_->values[name] = static_cast<double>(value); impl_->types[split_series(name).first] = "gauge"; }
void Metrics::set_seconds(const std::string& name, double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) return;
    std::lock_guard lock(impl_->mutex);
    impl_->values[name] = seconds;
    impl_->types[split_series(name).first] = "gauge";
}
void Metrics::observe_seconds(const std::string& name, double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) return;
    std::lock_guard lock(impl_->mutex);
    auto& histogram = impl_->histograms[name];
    impl_->types[split_series(name).first] = "histogram";
    ++histogram.count;
    histogram.sum += seconds;
    for (std::size_t index = 0; index < kHistogramBounds.size(); ++index) {
        if (seconds <= kHistogramBounds[index]) ++histogram.cumulative_buckets[index];
    }
}
std::string Metrics::render() const {
    std::lock_guard lock(impl_->mutex);
    std::ostringstream output;
    for (const auto& [name, type] : impl_->types) output << "# HELP " << name << ' ' << help_text(name)
        << '\n' << "# TYPE " << name << ' ' << type << '\n';
    for (const auto& [series, value] : impl_->values) {
        const auto [name, labels] = split_series(series);
        static_cast<void>(name);
        output << name << labels << ' ' << std::setprecision(17) << value << '\n';
    }
    for (const auto& [name, histogram] : impl_->histograms) {
        const auto [family, labels] = split_series(name);
        for (std::size_t index = 0; index < kHistogramBounds.size(); ++index) {
            output << family << "_bucket{le=\"" << std::fixed << std::setprecision(4)
                   << kHistogramBounds[index] << "\"";
            if (!labels.empty()) output << ',' << labels.substr(1, labels.size() - 2);
            output << "} " << histogram.cumulative_buckets[index] << '\n';
        }
        output << family << "_bucket{le=\"+Inf\"";
        if (!labels.empty()) output << ',' << labels.substr(1, labels.size() - 2);
        output << "} " << histogram.count << '\n'
               << family << "_sum" << labels << ' ' << std::setprecision(17) << histogram.sum << '\n'
               << family << "_count" << labels << ' ' << histogram.count << '\n';
    }
    return output.str();
}
struct MetricsServer::Impl { Metrics& metrics; boost::asio::io_context io; boost::asio::ip::tcp::acceptor acceptor; std::atomic_bool running{true}; std::thread thread; Impl(Metrics& m,std::uint16_t port):metrics(m),acceptor(io,{boost::asio::ip::tcp::v4(),port}) { acceptor.non_blocking(true); thread=std::thread([this]{ while(running){ boost::system::error_code error; boost::asio::ip::tcp::socket socket(io); acceptor.accept(socket,error); if (!error) { const std::string body=metrics.render(); const std::string response="HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4\r\nContent-Length: "+std::to_string(body.size())+"\r\nConnection: close\r\n\r\n"+body; boost::asio::write(socket,boost::asio::buffer(response),error); } std::this_thread::sleep_for(std::chrono::milliseconds(10)); } }); } };
MetricsServer::MetricsServer(Metrics& metrics,std::uint16_t port):impl_(std::make_unique<Impl>(metrics,port)) {}
MetricsServer::~MetricsServer() { impl_->running=false; boost::system::error_code error; impl_->acceptor.close(error); if (impl_->thread.joinable()) impl_->thread.join(); }
}
