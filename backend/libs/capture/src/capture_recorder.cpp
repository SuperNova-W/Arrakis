#include "arrakis/capture/capture_recorder.hpp"

#include <boost/json.hpp>

#include <cerrno>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>
#include <fcntl.h>

namespace arrakis::capture {
namespace {

void write_all(int descriptor, std::string_view bytes) {
    std::size_t written = 0;
    while (written < bytes.size()) {
        const auto count = ::write(descriptor, bytes.data() + written, bytes.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::runtime_error("capture spool write failed");
        written += static_cast<std::size_t>(count);
    }
}

}  // namespace

Recorder::Recorder(std::filesystem::path output, std::string session_id,
                   const std::size_t maximum_bytes, const std::size_t maximum_records)
    : output_(std::move(output)),
      input_spool_(output_.string() + ".frames.partial." + std::to_string(::getpid())),
      session_id_(std::move(session_id)), maximum_bytes_(maximum_bytes),
      maximum_records_(maximum_records) {
    if (output_.empty() || session_id_.empty() || session_id_.size() > 128U)
        throw std::invalid_argument("capture output and bounded session ID are required");
    if (maximum_bytes_ < 256U || maximum_bytes_ > kDefaultMaxFileBytes ||
        maximum_records_ == 0U || maximum_records_ > kDefaultMaxRecords)
        throw std::invalid_argument("capture byte/record limits are outside the supported bounds");
    if (std::filesystem::exists(output_))
        throw std::invalid_argument("capture output already exists; refusing to overwrite");
    if (!output_.parent_path().empty()) std::filesystem::create_directories(output_.parent_path());
    descriptor_ = ::open(input_spool_.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (descriptor_ < 0) throw std::runtime_error("could not create private capture spool");
    encoded_bytes_ = 8U + encode_header_line("live", session_id_).size();
}

Recorder::~Recorder() {
    if (descriptor_ >= 0) ::close(descriptor_);
    if (!finalized_ && record_count_ == 0U) {
        std::error_code ignored;
        std::filesystem::remove(input_spool_, ignored);
    }
}

void Recorder::append(const std::string_view raw_frame, const std::int64_t receive_unix_ns,
                      const std::int64_t receive_monotonic_ns) {
    if (descriptor_ < 0 || finalized_) throw std::logic_error("capture recorder is already closed");
    if (raw_frame.empty() || raw_frame.size() > kMaxRawFrameBytes)
        throw std::length_error("raw provider frame is empty or exceeds 1 MiB");
    if (receive_unix_ns < 0 || receive_monotonic_ns < 0 ||
        (record_count_ > 0U && receive_monotonic_ns < previous_monotonic_ns_))
        throw std::invalid_argument("capture receive timestamps must be non-negative and monotonic");
    if (record_count_ >= maximum_records_) throw std::length_error("capture record limit reached");

    const auto frame_index = static_cast<std::uint64_t>(record_count_);
    Record record;
    record.record_index = frame_index;
    record.frame_index = frame_index;
    record.receive_unix_ns = receive_unix_ns;
    record.receive_monotonic_ns = receive_monotonic_ns;
    record.raw_frame = std::string(raw_frame);
    const auto finalized_record_line = encode_record_line(record, session_id_);
    const auto footer_reserve = encode_footer_line(
        static_cast<std::uint64_t>(record_count_ + 1U), std::string(64U, '0')).size();
    if (finalized_record_line.size() > maximum_bytes_ ||
        encoded_bytes_ > maximum_bytes_ - finalized_record_line.size() ||
        footer_reserve > maximum_bytes_ - encoded_bytes_ - finalized_record_line.size())
        throw std::length_error("capture finalized byte limit reached");
    const boost::json::object input_record{
        {"frame_index", frame_index}, {"receive_unix_ns", receive_unix_ns},
        {"receive_monotonic_ns", receive_monotonic_ns}, {"raw_frame", raw_frame}};
    auto line = boost::json::serialize(input_record);
    line.push_back('\n');
    write_all(descriptor_, line);
    encoded_bytes_ += finalized_record_line.size();
    previous_monotonic_ns_ = receive_monotonic_ns;
    ++record_count_;
}

void Recorder::finalize() {
    if (descriptor_ < 0 || finalized_) throw std::logic_error("capture recorder is already finalized");
    if (record_count_ == 0U) throw std::logic_error("cannot finalize an empty capture");
    if (::fsync(descriptor_) != 0) throw std::runtime_error("could not sync capture spool");
    if (::close(descriptor_) != 0) {
        descriptor_ = -1;
        throw std::runtime_error("could not close capture spool");
    }
    descriptor_ = -1;
    pack_jsonl(input_spool_, output_, "live", session_id_, maximum_bytes_, maximum_records_);
    encoded_bytes_ += encode_footer_line(static_cast<std::uint64_t>(record_count_), std::string(64U, '0')).size();
    std::error_code error;
    std::filesystem::remove(input_spool_, error);
    if (error) throw std::runtime_error("capture finalized but temporary spool cleanup failed: " + error.message());
    finalized_ = true;
}

}  // namespace arrakis::capture
