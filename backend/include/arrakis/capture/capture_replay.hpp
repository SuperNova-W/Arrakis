#pragma once

#include <boost/json.hpp>

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <stdexcept>

namespace arrakis::capture {

inline constexpr std::size_t kDefaultMaxFileBytes = 256U * 1024U * 1024U;
inline constexpr std::size_t kDefaultMaxRecords = 5'000'000U;
inline constexpr std::size_t kMaxRawFrameBytes = 1U * 1024U * 1024U;

struct Record {
    std::uint64_t record_index{};
    std::uint64_t frame_index{};
    std::int64_t receive_unix_ns{};
    std::int64_t receive_monotonic_ns{};
    std::string raw_frame;
    boost::json::value annotations;
};

struct Capture {
    std::uint32_t version{1};
    std::string source;
    std::string session_id;
    std::vector<Record> records;
    std::string sha256;
    std::size_t encoded_bytes{};
};

struct ReplayItem {
    const Record* record{};
    std::int64_t scheduled_offset_ns{};
};

// Input is JSONL. Each row describes one received frame and must contain frame_index,
// receive_unix_ns, receive_monotonic_ns and raw_frame. Optional annotations can carry parsed trade
// IDs/times, but are not schema-validated by this container. raw_frame is preserved as a JSON
// string; this tool does not claim to parse/validate provider payloads.
void pack_jsonl(const std::filesystem::path& input, const std::filesystem::path& output,
                std::string source, std::string session_id,
                std::size_t max_file_bytes = kDefaultMaxFileBytes,
                std::size_t max_records = kDefaultMaxRecords);

[[nodiscard]] Capture read_capture(const std::filesystem::path& path,
                                   std::size_t max_file_bytes = kDefaultMaxFileBytes,
                                   std::size_t max_records = kDefaultMaxRecords);

[[nodiscard]] std::vector<ReplayItem> schedule(const Capture& capture, double speed);
template <typename WaitUntil, typename Emit>
void replay_paced(const Capture& capture, double speed,
                  std::chrono::steady_clock::time_point origin,
                  WaitUntil&& wait_until, Emit&& emit) {
    for (const auto& item : schedule(capture, speed)) {
        const auto offset = std::chrono::nanoseconds(item.scheduled_offset_ns);
        if (origin > std::chrono::steady_clock::time_point::max() - offset)
            throw std::overflow_error("absolute steady-clock replay deadline overflows");
        const auto deadline = origin + offset;
        wait_until(deadline);
        emit(*item.record, item.scheduled_offset_ns);
    }
}
[[nodiscard]] std::string occurrence_id(std::string_view session_id,
                                        std::uint64_t record_index,
                                        std::uint64_t frame_index);
[[nodiscard]] std::string encode_header_line(std::string_view source, std::string_view session_id);
[[nodiscard]] std::string encode_record_line(const Record& record, std::string_view session_id);
[[nodiscard]] std::string encode_footer_line(std::uint64_t record_count, std::string_view sha256);

} // namespace arrakis::capture
