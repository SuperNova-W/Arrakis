#include "arrakis/capture/capture_replay.hpp"

#include <openssl/evp.h>

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <fcntl.h>
#include <unistd.h>
#include <random>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace arrakis::capture {
namespace {
constexpr std::string_view kMagic{"ARRCAP01"};

std::int64_t integer(const boost::json::object& object, std::string_view key) {
    const auto* value = object.if_contains(key);
    if (value == nullptr || !value->is_int64()) throw std::invalid_argument("missing integer field: " + std::string(key));
    return value->as_int64();
}

std::uint64_t unsigned_integer(const boost::json::object& object, std::string_view key) {
    const auto* value = object.if_contains(key);
    if (value == nullptr) throw std::invalid_argument("missing integer field: " + std::string(key));
    if (value->is_uint64()) return value->as_uint64();
    if (value->is_int64() && value->as_int64() >= 0) return static_cast<std::uint64_t>(value->as_int64());
    throw std::invalid_argument("invalid non-negative integer field: " + std::string(key));
}

std::string string_field(const boost::json::object& object, std::string_view key, bool required = true) {
    const auto* value = object.if_contains(key);
    if (value == nullptr && !required) return {};
    if (value == nullptr || !value->is_string()) throw std::invalid_argument("missing string field: " + std::string(key));
    return std::string(value->as_string());
}

std::string sha256(std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length{};
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (context == nullptr) throw std::runtime_error("could not allocate SHA-256 context");
    const bool ok = EVP_DigestInit_ex(context, EVP_sha256(), nullptr) == 1 &&
                    EVP_DigestUpdate(context, bytes.data(), bytes.size()) == 1 &&
                    EVP_DigestFinal_ex(context, digest.data(), &digest_length) == 1;
    EVP_MD_CTX_free(context);
    if (!ok || digest_length != 32U) throw std::runtime_error("SHA-256 calculation failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (unsigned int i = 0; i < digest_length; ++i) {
        result.push_back(digits[digest[i] >> 4U]);
        result.push_back(digits[digest[i] & 0x0fU]);
    }
    return result;
}

boost::json::object record_json(const Record& record, std::string_view session_id) {
    boost::json::object value{
        {"record_index", record.record_index},
        {"frame_index", record.frame_index},
        {"occurrence_id", occurrence_id(session_id, record.record_index, record.frame_index)},
        {"receive_unix_ns", record.receive_unix_ns},
        {"receive_monotonic_ns", record.receive_monotonic_ns},
        {"raw_frame", record.raw_frame}};
    if (!record.annotations.is_null()) value["annotations"] = record.annotations;
    return value;
}

Record parse_record(const boost::json::object& value, std::uint64_t expected_index,
                    std::string_view session_id) {
    Record record;
    record.record_index = expected_index;
    if (const auto* saved_index = value.if_contains("record_index")) {
        if (!saved_index->is_int64() && !saved_index->is_uint64()) throw std::invalid_argument("record_index must be an integer");
        const auto supplied_index = unsigned_integer(value, "record_index");
        if (supplied_index != expected_index) throw std::invalid_argument("capture record indexes are not contiguous");
    }
    if (value.if_contains("frame_index") == nullptr) throw std::invalid_argument("missing integer field: frame_index");
    record.frame_index = unsigned_integer(value, "frame_index");
    record.receive_unix_ns = integer(value, "receive_unix_ns");
    record.receive_monotonic_ns = integer(value, "receive_monotonic_ns");
    if (record.receive_unix_ns < 0 || record.receive_monotonic_ns < 0) throw std::invalid_argument("receive timestamps must be non-negative");
    record.raw_frame = string_field(value, "raw_frame");
    if (record.raw_frame.size() > kMaxRawFrameBytes) throw std::invalid_argument("raw_frame exceeds configured maximum");
    if (const auto* annotations = value.if_contains("annotations")) record.annotations = *annotations;
    const auto occurrence = string_field(value, "occurrence_id", false);
    if (!occurrence.empty() && occurrence != occurrence_id(session_id, record.record_index, record.frame_index))
        throw std::invalid_argument("occurrence_id does not match session/frame/trade coordinates");
    return record;
}

std::string read_all(const std::filesystem::path& path, std::size_t maximum) {
    const auto size = std::filesystem::file_size(path);
    if (size > maximum) throw std::length_error("capture input exceeds configured byte limit");
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("could not open capture input");
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(bytes.size())) throw std::runtime_error("capture input read was incomplete");
    char extra{};
    input.get(extra);
    if (input) throw std::runtime_error("capture input changed while it was being read");
    return bytes;
}

std::string json_line(const boost::json::value& value) { return boost::json::serialize(value) + "\n"; }

} // namespace

std::string occurrence_id(std::string_view session_id, std::uint64_t record_index,
                          std::uint64_t frame_index) {
    return std::string(session_id) + ":" + std::to_string(record_index) + ":" + std::to_string(frame_index);
}

std::string encode_header_line(std::string_view source, std::string_view session_id) {
    return json_line(boost::json::object{{"type", "header"}, {"version", 1},
                                         {"source", source}, {"session_id", session_id}});
}

std::string encode_record_line(const Record& record, std::string_view session_id) {
    return json_line(record_json(record, session_id));
}

std::string encode_footer_line(const std::uint64_t record_count, const std::string_view checksum) {
    return json_line(boost::json::object{{"type", "footer"}, {"record_count", record_count},
                                          {"sha256", checksum}});
}

void pack_jsonl(const std::filesystem::path& input, const std::filesystem::path& output,
                std::string source, std::string session_id, std::size_t max_file_bytes,
                std::size_t max_records) {
    if (source != "synthetic" && source != "real_captured_replay" && source != "live")
        throw std::invalid_argument("source must be synthetic, real_captured_replay, or live");
    if (session_id.empty() || session_id.size() > 128U) throw std::invalid_argument("session_id must contain 1 to 128 bytes");
    const auto input_absolute = std::filesystem::weakly_canonical(input);
    const auto output_absolute = std::filesystem::absolute(output).lexically_normal();
    if (input_absolute == output_absolute) throw std::invalid_argument("input and output paths must differ");
    if (std::filesystem::exists(output)) throw std::invalid_argument("output already exists; refusing to overwrite capture");
    const std::string input_bytes = read_all(input, max_file_bytes);
    std::string encoded(kMagic);
    encoded += encode_header_line(source, session_id);

    std::size_t start{};
    std::uint64_t record_index{};
    std::int64_t previous_receive{};
    std::uint64_t previous_frame{};
    while (start < input_bytes.size()) {
        const auto end = input_bytes.find('\n', start);
        const auto line_end = end == std::string::npos ? input_bytes.size() : end;
        const std::string_view line(input_bytes.data() + start, line_end - start);
        start = end == std::string::npos ? input_bytes.size() : end + 1U;
        if (line.empty()) continue;
        if (record_index >= max_records) throw std::length_error("capture exceeds configured record limit");
        const auto value = boost::json::parse(line);
        if (!value.is_object()) throw std::invalid_argument("input record must be a JSON object");
        auto record = parse_record(value.as_object(), record_index, session_id);
        if (record.receive_monotonic_ns < previous_receive) throw std::invalid_argument("receive monotonic timestamps must be nondecreasing");
        if (record_index > 0U && record.frame_index <= previous_frame) throw std::invalid_argument("frame indexes must be strictly increasing");
        previous_receive = record.receive_monotonic_ns;
        previous_frame = record.frame_index;
        encoded += encode_record_line(record, session_id);
        ++record_index;
        if (encoded.size() > max_file_bytes) throw std::length_error("encoded capture exceeds configured byte limit");
    }
    if (record_index == 0U) throw std::invalid_argument("capture input contains no records");
    const auto checksum = sha256(encoded);
    const auto footer_line = encode_footer_line(record_index, checksum);
    if (encoded.size() + footer_line.size() > max_file_bytes) throw std::length_error("finalized capture exceeds configured byte limit");
    encoded += footer_line;

    std::random_device random;
    std::filesystem::path temporary;
    int descriptor = -1;
    for (int attempt = 0; attempt < 16 && descriptor < 0; ++attempt) {
        temporary = output.string() + ".partial." + std::to_string(::getpid()) + "." + std::to_string(random());
        descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (descriptor < 0 && errno != EEXIST) throw std::runtime_error("could not create exclusive temporary capture");
    }
    if (descriptor < 0) throw std::runtime_error("could not allocate unique temporary capture path");
    std::size_t written{};
    while (written < encoded.size()) {
        const auto count = ::write(descriptor, encoded.data() + written, encoded.size() - written);
        if (count <= 0) {
            ::close(descriptor);
            std::filesystem::remove(temporary);
            throw std::runtime_error("could not write complete capture");
        }
        written += static_cast<std::size_t>(count);
    }
    if (::fsync(descriptor) != 0) {
        ::close(descriptor);
        std::filesystem::remove(temporary);
        throw std::runtime_error("could not sync completed capture");
    }
    if (::close(descriptor) != 0) {
        std::filesystem::remove(temporary);
        throw std::runtime_error("could not close capture file");
    }
    std::error_code error;
    std::filesystem::create_hard_link(temporary, output, error);
    std::filesystem::remove(temporary);
    if (error) throw std::runtime_error("could not atomically finalize capture without overwrite: " + error.message());
    const auto parent = output.has_parent_path() ? output.parent_path() : std::filesystem::current_path();
    const int directory = ::open(parent.c_str(), O_RDONLY);
    if (directory < 0 || ::fsync(directory) != 0) {
        if (directory >= 0) ::close(directory);
        throw std::runtime_error("capture created but parent directory durability could not be confirmed");
    }
    ::close(directory);
}

Capture read_capture(const std::filesystem::path& path, std::size_t max_file_bytes,
                     std::size_t max_records) {
    const auto bytes = read_all(path, max_file_bytes);
    if (!bytes.starts_with(kMagic)) throw std::invalid_argument("capture magic/version is invalid");
    std::vector<std::string_view> lines;
    std::size_t cursor = kMagic.size();
    while (cursor < bytes.size()) {
        const auto end = bytes.find('\n', cursor);
        if (end == std::string::npos) throw std::invalid_argument("capture has a truncated final line");
        lines.emplace_back(bytes.data() + cursor, end - cursor);
        if (lines.size() > 2U && lines.size() - 2U > max_records)
            throw std::length_error("capture line count exceeds configured record limit");
        cursor = end + 1U;
    }
    if (lines.size() < 2U) throw std::invalid_argument("capture is missing header or footer");
    auto header_value = boost::json::parse(lines.front());
    if (!header_value.is_object()) throw std::invalid_argument("capture header is invalid");
    const auto& header = header_value.as_object();
    if (string_field(header, "type") != "header" || integer(header, "version") != 1)
        throw std::invalid_argument("unsupported capture header/version");
    Capture capture;
    capture.source = string_field(header, "source");
    capture.session_id = string_field(header, "session_id");
    if (capture.source != "synthetic" && capture.source != "real_captured_replay" && capture.source != "live")
        throw std::invalid_argument("capture source label is invalid");
    if (capture.session_id.empty()) throw std::invalid_argument("capture session_id is empty");

    const auto footer_start = bytes.size() - lines.back().size() - 1U;
    const auto body = std::string_view(bytes).substr(0, footer_start);
    auto footer_value = boost::json::parse(lines.back());
    if (!footer_value.is_object()) throw std::invalid_argument("capture footer is invalid");
    const auto& footer = footer_value.as_object();
    if (string_field(footer, "type") != "footer") throw std::invalid_argument("capture footer marker is missing");
    const auto expected_count = unsigned_integer(footer, "record_count");
    if (expected_count == 0U || expected_count > max_records) throw std::length_error("capture record count exceeds configured limit");
    capture.sha256 = string_field(footer, "sha256");
    if (capture.sha256 != sha256(body)) throw std::invalid_argument("capture checksum mismatch");
    if (lines.size() - 2U != expected_count) throw std::invalid_argument("capture record count mismatch");

    capture.records.reserve(static_cast<std::size_t>(expected_count));
    std::int64_t previous_receive{};
    std::uint64_t previous_frame{};
    for (std::size_t i = 1; i + 1U < lines.size(); ++i) {
        auto value = boost::json::parse(lines[i]);
        if (!value.is_object()) throw std::invalid_argument("capture record is not an object");
        auto record = parse_record(value.as_object(), static_cast<std::uint64_t>(i - 1U), capture.session_id);
        if (i > 1U && record.receive_monotonic_ns < previous_receive)
            throw std::invalid_argument("capture receive timestamps regress");
        if (i > 1U && record.frame_index <= previous_frame) throw std::invalid_argument("capture frame indexes regress or repeat");
        previous_receive = record.receive_monotonic_ns;
        previous_frame = record.frame_index;
        capture.records.push_back(std::move(record));
    }
    capture.encoded_bytes = bytes.size();
    return capture;
}

std::vector<ReplayItem> schedule(const Capture& capture, double speed) {
    if (!std::isfinite(speed) || speed <= 0.0) throw std::invalid_argument("replay speed must be finite and positive");
    std::vector<ReplayItem> result;
    result.reserve(capture.records.size());
    if (capture.records.empty()) return result;
    const auto origin = capture.records.front().receive_monotonic_ns;
    if (origin < 0) throw std::invalid_argument("replay origin must be non-negative");
    std::int64_t previous = origin;
    for (const auto& record : capture.records) {
        if (record.receive_monotonic_ns < previous || record.receive_monotonic_ns < origin)
            throw std::invalid_argument("capture receive timestamps must be nondecreasing and share an origin");
        previous = record.receive_monotonic_ns;
        const auto delta = record.receive_monotonic_ns - origin;
        const long double scaled = static_cast<long double>(delta) / static_cast<long double>(speed);
        if (!std::isfinite(scaled) || scaled >= static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
            throw std::overflow_error("scaled replay schedule overflows int64 nanoseconds");
        result.push_back({&record, static_cast<std::int64_t>(scaled + 0.5L)});
    }
    return result;
}

} // namespace arrakis::capture

#ifndef ARRAKIS_CAPTURE_NO_MAIN
namespace {
void usage() {
    std::cerr << "Usage:\n  arrakis-capture-replay pack INPUT.jsonl OUTPUT.arrcap SOURCE SESSION_ID\n"
                 "  arrakis-capture-replay replay INPUT.arrcap SPEED\n";
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--help") {
            usage();
            return 0;
        }
        if (argc == 6 && std::string_view(argv[1]) == "pack") {
            arrakis::capture::pack_jsonl(argv[2], argv[3], argv[4], argv[5]);
            const auto capture = arrakis::capture::read_capture(argv[3]);
            std::cout << boost::json::serialize(boost::json::object{
                {"source", capture.source}, {"session_id", capture.session_id},
                {"record_count", capture.records.size()}, {"encoded_bytes", capture.encoded_bytes},
                {"sha256", capture.sha256}}) << '\n';
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "replay") {
            const auto capture = arrakis::capture::read_capture(argv[2]);
            double speed{};
            const std::string_view argument(argv[3]);
            const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), speed);
            if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size())
                throw std::invalid_argument("replay speed is not a number");
            const auto origin = std::chrono::steady_clock::now();
            arrakis::capture::replay_paced(capture, speed, origin,
                [](std::chrono::steady_clock::time_point deadline) { std::this_thread::sleep_until(deadline); },
                [&capture, speed, origin](const arrakis::capture::Record& record, std::int64_t scheduled_offset_ns) {
                    auto value = arrakis::capture::record_json(record, capture.session_id);
                    const auto load_source = capture.source == "synthetic" ? "synthetic" : "real_captured_replay";
                    value["capture_source"] = capture.source;
                    value["load_source"] = load_source;
                    value["replay_factor"] = speed;
                    value["scheduled_offset_ns"] = scheduled_offset_ns;
                    const auto actual_offset = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - origin).count();
                    value["emission_attempt_offset_ns"] = actual_offset;
                    value["schedule_delay_ns"] = actual_offset - scheduled_offset_ns;
                    std::cout << boost::json::serialize(value) << '\n';
                    std::cout.flush();
                    if (!std::cout) throw std::runtime_error("capture replay output sink failed");
                });
            return 0;
        }
        usage();
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "capture-error: " << error.what() << '\n';
        return 1;
    }
}
#endif
