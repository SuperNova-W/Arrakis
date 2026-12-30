#pragma once

#include "arrakis/capture/capture_replay.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <cstddef>
#include <cstdint>

namespace arrakis::capture {

class Recorder final {
public:
    Recorder(std::filesystem::path output, std::string session_id,
             std::size_t maximum_bytes, std::size_t maximum_records);
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    Recorder(Recorder&&) = delete;
    Recorder& operator=(Recorder&&) = delete;

    void append(std::string_view raw_frame, std::int64_t receive_unix_ns,
                std::int64_t receive_monotonic_ns);
    void finalize();
    [[nodiscard]] const std::filesystem::path& partial_path() const noexcept { return input_spool_; }
    [[nodiscard]] std::size_t record_count() const noexcept { return record_count_; }
    [[nodiscard]] std::size_t encoded_input_bytes() const noexcept { return encoded_bytes_; }
    [[nodiscard]] bool is_open() const noexcept { return descriptor_ >= 0; }

private:
    std::filesystem::path output_;
    std::filesystem::path input_spool_;
    std::string session_id_;
    std::size_t maximum_bytes_{};
    std::size_t maximum_records_{};
    std::size_t record_count_{};
    std::size_t encoded_bytes_{};
    std::int64_t previous_monotonic_ns_{};
    int descriptor_{-1};
    bool finalized_{};
};

}  // namespace arrakis::capture
