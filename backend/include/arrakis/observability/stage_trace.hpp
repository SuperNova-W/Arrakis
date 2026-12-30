#pragma once
#include <boost/json.hpp>
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <ctime>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <sstream>
#include <sys/stat.h>
#include <time.h>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace arrakis::observability {
struct StageStamp { std::int64_t unix_ns{}, monotonic_ns{}; };
inline std::int64_t unix_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
struct MonotonicClockMetadata {
    std::string domain;
    std::string source{"CLOCK_MONOTONIC"};
    std::int64_t uncertainty_ns{};
    bool cross_process_verified{};
};
inline const MonotonicClockMetadata& monotonic_clock_metadata() {
    static const MonotonicClockMetadata metadata = [] {
        MonotonicClockMetadata value;
        timespec resolution{};
        std::int64_t resolution_ns = 1;
        if (::clock_getres(CLOCK_MONOTONIC, &resolution) == 0) {
            resolution_ns = std::max<std::int64_t>(1,
                static_cast<std::int64_t>(resolution.tv_sec) * 1'000'000'000LL + resolution.tv_nsec);
        }
        // A duration uses two timestamps. This is the quantization component only;
        // the record does not claim a bound on scheduling or processing delays.
        value.uncertainty_ns = resolution_ns > std::numeric_limits<std::int64_t>::max() / 2
            ? std::numeric_limits<std::int64_t>::max() : 2 * resolution_ns;
#if defined(__linux__)
        std::ifstream boot_file("/proc/sys/kernel/random/boot_id");
        std::string boot_id;
        struct stat time_namespace {};
        if (boot_file && std::getline(boot_file, boot_id) && !boot_id.empty() &&
            ::stat("/proc/self/ns/time", &time_namespace) == 0) {
            value.domain = "linux-boot=" + boot_id + "/time-ns=" +
                std::to_string(static_cast<std::uint64_t>(time_namespace.st_ino)) + "/clock=CLOCK_MONOTONIC";
            value.cross_process_verified = true;
        } else {
            value.domain = "linux-unverified-process=" + std::to_string(::getpid()) + "/clock=CLOCK_MONOTONIC";
        }
#else
        value.domain = "process=" + std::to_string(::getpid()) + "/clock=CLOCK_MONOTONIC";
#endif
        return value;
    }();
    return metadata;
}
inline StageStamp stage_stamp() {
    timespec timestamp{};
    if (::clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0)
        throw std::system_error(errno, std::generic_category(), "clock_gettime(CLOCK_MONOTONIC) failed");
    return {unix_ns(), static_cast<std::int64_t>(timestamp.tv_sec) * 1'000'000'000LL + timestamp.tv_nsec};
}

// Diagnostic only: bounded synchronous output, disabled without ARRAKIS_STAGE_TRACE.
// This is neither a WAL nor a durability boundary. Each process needs a unique file path.
class StageTrace {
public:
    StageTrace() {
        const auto* path = std::getenv("ARRAKIS_STAGE_TRACE");
        if (!path || *path == '\0') return;
        if (const auto* source = std::getenv("ARRAKIS_TRACE_SOURCE")) {
            source_ = source;
            if (source_ != "synthetic" && source_ != "live" && source_ != "real_captured_replay")
                throw std::invalid_argument("ARRAKIS_TRACE_SOURCE must be synthetic, live, or real_captured_replay");
        }
        if (const auto* limit = std::getenv("ARRAKIS_STAGE_TRACE_LIMIT")) {
            std::size_t parsed{};
            limit_ = std::stoull(limit, &parsed);
            if (parsed != std::string_view(limit).size() || limit_ == 0 || limit_ > 10'000'000)
                throw std::invalid_argument("ARRAKIS_STAGE_TRACE_LIMIT must be 1..10000000");
        }
        descriptor_ = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (descriptor_ < 0)
            throw std::system_error(errno, std::generic_category(), "cannot exclusively create ARRAKIS_STAGE_TRACE");
        session_ = std::to_string(::getpid()) + "-" + std::to_string(unix_ns());
    }

    StageTrace(const StageTrace&) = delete;
    StageTrace& operator=(const StageTrace&) = delete;

    bool enabled() const noexcept { return descriptor_ >= 0; }

    void note_suppressed(std::uint64_t count = 1) {
        if (descriptor_ < 0 || count == 0) return;
        std::lock_guard lock(mutex_);
        suppressed_ += count;
    }

    void mark(std::string_view id, std::string_view stage, std::string_view parent = {},
              std::int64_t observed_unix_ns = 0, std::int64_t observed_monotonic_ns = 0) {
        if (descriptor_ < 0) return;
        const auto wall = observed_unix_ns == 0 ? unix_ns() : observed_unix_ns;
        const auto stamp = observed_monotonic_ns == 0 ? stage_stamp() : StageStamp{wall, observed_monotonic_ns};
        const auto& clock = monotonic_clock_metadata();
        std::lock_guard lock(mutex_);
        if (written_ >= limit_) { ++suppressed_; return; }
        write_line(boost::json::serialize(boost::json::object{
            {"event_id", id}, {"parent_id", parent}, {"stage", stage}, {"session", session_},
            {"load_source", source_}, {"unix_ns", wall}, {"monotonic_ns", stamp.monotonic_ns},
            {"clock_domain", clock.domain}, {"clock_source", clock.source},
            {"clock_uncertainty_ns", clock.uncertainty_ns},
            {"clock_domain_verified", clock.cross_process_verified},
            {"external_time", observed_unix_ns != 0 && observed_monotonic_ns == 0}}));
        ++written_;
    }

    // Provider event time belongs to a different, unsynchronized clock. Keep it
    // as a labeled observation with no host-monotonic value so duration code
    // cannot accidentally subtract it from a host timestamp.
    void mark_external(std::string_view id, std::string_view stage,
                       std::string_view source_clock_domain,
                       std::int64_t source_timestamp_ns) {
        if (descriptor_ < 0) return;
        if (source_clock_domain.empty() || source_clock_domain.size() > 256U ||
            source_timestamp_ns <= 0)
            throw std::invalid_argument("external stage timestamp requires a bounded clock domain and positive timestamp");
        const auto& host_clock = monotonic_clock_metadata();
        std::lock_guard lock(mutex_);
        if (written_ >= limit_) { ++suppressed_; return; }
        write_line(boost::json::serialize(boost::json::object{
            {"event_id", id}, {"parent_id", ""}, {"stage", stage}, {"session", session_},
            {"load_source", source_}, {"unix_ns", source_timestamp_ns}, {"monotonic_ns", 0},
            {"clock_domain", source_clock_domain}, {"clock_source", "provider_event_timestamp"},
            {"clock_uncertainty_ns", 0}, {"clock_domain_verified", false},
            {"host_clock_domain", host_clock.domain}, {"external_time", true}}));
        ++written_;
    }

    void mark_watermark_passed(std::string_view id, std::uint64_t window_end_ms,
                               std::uint64_t watermark_ms) {
        if (descriptor_ < 0) return;
        if (watermark_ms < window_end_ms)
            throw std::invalid_argument("watermark trace cannot precede its event window end");
        const auto stamp = stage_stamp();
        const auto& clock = monotonic_clock_metadata();
        std::lock_guard lock(mutex_);
        if (written_ >= limit_) { ++suppressed_; return; }
        write_line(boost::json::serialize(boost::json::object{
            {"event_id", id}, {"parent_id", ""}, {"stage", "watermark_passed"},
            {"session", session_}, {"load_source", source_}, {"unix_ns", stamp.unix_ns},
            {"monotonic_ns", stamp.monotonic_ns}, {"clock_domain", clock.domain},
            {"clock_source", clock.source}, {"clock_uncertainty_ns", clock.uncertainty_ns},
            {"clock_domain_verified", clock.cross_process_verified}, {"external_time", false},
            {"event_window_end_ms", window_end_ms}, {"watermark_event_time_ms", watermark_ms}}));
        ++written_;
    }

    // Explicit many-to-many causal edge. This is a diagnostic identity link only;
    // receive bounds are wall-clock annotations and are not used as cross-process durations.
    void link(std::string_view child_id, std::string_view parent_id, std::string_view relation,
              std::uint64_t source_first_receive_unix_ms = 0,
              std::uint64_t source_last_receive_unix_ms = 0) {
        if (descriptor_ < 0) return;
        if (child_id.empty() || parent_id.empty() || relation.empty())
            throw std::invalid_argument("stage trace lineage edge requires child, parent and relation");
        if (source_first_receive_unix_ms != 0 && source_last_receive_unix_ms != 0 &&
            source_first_receive_unix_ms > source_last_receive_unix_ms)
            throw std::invalid_argument("stage trace receive bounds are reversed");
        const auto stamp = stage_stamp();
        const auto& clock = monotonic_clock_metadata();
        std::lock_guard lock(mutex_);
        if (written_ >= limit_) { ++suppressed_; return; }
        write_line(boost::json::serialize(boost::json::object{
            {"event_id", child_id}, {"parent_id", parent_id}, {"relation", relation},
            {"stage", "lineage_edge"}, {"session", session_}, {"load_source", source_},
            {"unix_ns", stamp.unix_ns}, {"monotonic_ns", stamp.monotonic_ns},
            {"clock_domain", clock.domain}, {"clock_source", clock.source},
            {"clock_uncertainty_ns", clock.uncertainty_ns},
            {"clock_domain_verified", clock.cross_process_verified},
            {"external_time", false},
            {"source_first_receive_unix_ms", source_first_receive_unix_ms},
            {"source_last_receive_unix_ms", source_last_receive_unix_ms}}));
        ++written_;
    }

    ~StageTrace() {
        if (descriptor_ < 0) return;
        try {
            std::lock_guard lock(mutex_);
            write_line(boost::json::serialize(boost::json::object{
                {"stage", "trace_summary"}, {"session", session_}, {"written", written_},
                {"suppressed", suppressed_}}));
        } catch (...) {
            // Destructors must not throw during process shutdown. The trace file remains useful
            // up to its last complete JSONL line; consumers reject a truncated final line.
        }
        ::close(descriptor_);
    }

private:
    void write_line(const std::string& record) {
        std::string_view bytes(record);
        while (!bytes.empty()) {
            const auto count = ::write(descriptor_, bytes.data(), bytes.size());
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::system_error(errno, std::generic_category(), "stage trace write failed");
            bytes.remove_prefix(static_cast<std::size_t>(count));
        }
        constexpr std::string_view newline = "\n";
        if (::write(descriptor_, newline.data(), newline.size()) != 1)
            throw std::system_error(errno, std::generic_category(), "stage trace newline write failed");
    }

    int descriptor_{-1};
    std::mutex mutex_;
    std::string session_;
    std::string source_{"unspecified"};
    std::uint64_t written_{}, suppressed_{}, limit_{100'000};
};

inline StageTrace& stage_trace() { static StageTrace trace; return trace; }
} // namespace arrakis::observability
