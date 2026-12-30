#include "capture_replay.hpp"
#include "arrakis/capture/capture_recorder.hpp"
#include "arrakis/capture/bounded_async.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <chrono>
#include <algorithm>
#include <thread>
#include <exception>

namespace {
class TempDir {
public:
    TempDir() : path_(std::filesystem::temp_directory_path() /
        ("arrakis-capture-test-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(path_);
    }
    ~TempDir() { std::error_code ignored; std::filesystem::remove_all(path_, ignored); }
    const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

void write_jsonl(const std::filesystem::path& path) {
    std::ofstream out(path, std::ios::binary);
    out << R"({"frame_index":10,"receive_unix_ns":1000,"receive_monotonic_ns":5000000000,"raw_frame":"{\"p\":1}","annotations":[{"trade_index":0,"event_time_ns":9000,"derived_event_id":"same-hash"},{"trade_index":1,"event_time_ns":7000,"derived_event_id":"same-hash"}]})" << '\n';
    out << R"({"frame_index":11,"receive_unix_ns":1000,"receive_monotonic_ns":5000000000,"raw_frame":"{\"p\":1}","annotations":[{"trade_index":0,"event_time_ns":9000,"derived_event_id":"same-hash"},{"trade_index":1,"event_time_ns":7000,"derived_event_id":"same-hash"}]})" << '\n';
    out << R"({"frame_index":12,"receive_unix_ns":3000,"receive_monotonic_ns":7000000000,"raw_frame":"burst-frame","annotations":[{"trade_index":0,"event_time_ns":12000,"derived_event_id":"other"}]})" << '\n';
    out << R"({"frame_index":13,"receive_unix_ns":4000,"receive_monotonic_ns":12000000000,"raw_frame":"late-event","annotations":[{"trade_index":0,"event_time_ns":4000,"derived_event_id":"late"}]})" << '\n';
}
}

TEST(Capture, PreservesOccurrenceIdentityPayloadAndReceiveOrder) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto packed = dir.path() / "events.arrcap";
    write_jsonl(input);
    pack_jsonl(input, packed, "synthetic", "session-a");
    const auto capture = read_capture(packed);
    ASSERT_EQ(capture.records.size(), 4U);
    EXPECT_EQ(capture.source, "synthetic");
    EXPECT_EQ(capture.records[0].raw_frame, capture.records[1].raw_frame);
    EXPECT_NE(occurrence_id(capture.session_id, capture.records[0].record_index, capture.records[0].frame_index),
              occurrence_id(capture.session_id, capture.records[1].record_index, capture.records[1].frame_index));
    ASSERT_TRUE(capture.records[0].annotations.is_array());
    ASSERT_EQ(capture.records[0].annotations.as_array().size(), 2U);
    EXPECT_EQ(capture.records[0].annotations.as_array()[0].as_object().at("derived_event_id").as_string(),
              capture.records[0].annotations.as_array()[1].as_object().at("derived_event_id").as_string());
    EXPECT_GT(capture.records[2].annotations.as_array()[0].as_object().at("event_time_ns").as_int64(),
              capture.records[3].annotations.as_array()[0].as_object().at("event_time_ns").as_int64());
    EXPECT_LT(capture.records[2].receive_monotonic_ns, capture.records[3].receive_monotonic_ns);
}

TEST(Capture, ReplayUsesPerCaptureMonotonicOriginAndNeverSortsByEventTime) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto packed_a = dir.path() / "a.arrcap";
    const auto packed_b = dir.path() / "b.arrcap";
    write_jsonl(input);
    pack_jsonl(input, packed_a, "synthetic", "session-a");
    pack_jsonl(input, packed_b, "synthetic", "session-b");
    const auto a = read_capture(packed_a);
    const auto b = read_capture(packed_b);
    ASSERT_EQ(schedule(a, 2.0).size(), 4U);
    const auto replay = schedule(a, 2.0);
    EXPECT_EQ(replay[0].scheduled_offset_ns, 0);
    EXPECT_EQ(replay[1].scheduled_offset_ns, 0);
    EXPECT_EQ(replay[2].scheduled_offset_ns, 1'000'000'000);
    EXPECT_EQ(replay[3].scheduled_offset_ns, 3'500'000'000);
    EXPECT_EQ(schedule(b, 1.0).front().scheduled_offset_ns, 0);
    EXPECT_NE(occurrence_id(a.session_id, 0, 10), occurrence_id(b.session_id, 0, 10));
}

TEST(Capture, ReplayScalesBurstsAndPreservesDuplicatePayloadsAtHighRates) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto packed = dir.path() / "events.arrcap";
    write_jsonl(input);
    pack_jsonl(input, packed, "synthetic", "session-a");
    const auto capture = read_capture(packed);

    const auto one_x = schedule(capture, 1.0);
    const auto ten_x = schedule(capture, 10.0);
    const auto hundred_x = schedule(capture, 100.0);
    const auto max_rate = schedule(capture, std::numeric_limits<double>::max());
    ASSERT_EQ(one_x.size(), capture.records.size());
    ASSERT_EQ(ten_x.size(), capture.records.size());
    ASSERT_EQ(hundred_x.size(), capture.records.size());
    ASSERT_EQ(max_rate.size(), capture.records.size());
    EXPECT_EQ(one_x[2].scheduled_offset_ns, 2'000'000'000);
    EXPECT_EQ(ten_x[2].scheduled_offset_ns, 200'000'000);
    EXPECT_EQ(ten_x[3].scheduled_offset_ns - ten_x[2].scheduled_offset_ns, 500'000'000);
    EXPECT_EQ(hundred_x[2].scheduled_offset_ns, 20'000'000);
    EXPECT_EQ(hundred_x[3].scheduled_offset_ns - hundred_x[2].scheduled_offset_ns, 50'000'000);
    EXPECT_EQ(max_rate[0].scheduled_offset_ns, 0);
    EXPECT_EQ(max_rate[3].scheduled_offset_ns, 0);
    for (std::size_t index = 0; index < capture.records.size(); ++index) {
        EXPECT_EQ(one_x[index].record, &capture.records[index]);
        EXPECT_EQ(ten_x[index].record->raw_frame, capture.records[index].raw_frame);
        EXPECT_EQ(hundred_x[index].record->raw_frame, capture.records[index].raw_frame);
        EXPECT_EQ(max_rate[index].record->raw_frame, capture.records[index].raw_frame);
    }
    EXPECT_EQ(ten_x[0].record->raw_frame, ten_x[1].record->raw_frame);
}

TEST(Capture, RecorderPreservesMalformedRawFramesAndHonorsLimitsBeforeAtomicFinalize) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto output = dir.path() / "provider.arrcap";
    Recorder recorder(output, "test-session", 1024U * 1024U, 2U);
    const std::string malformed{"{\"data\":[oops]}"};
    recorder.append(malformed, 1000, 10);
    recorder.append("not-json", 2000, 20);
    EXPECT_THROW(recorder.append("third", 3000, 30), std::length_error);
    EXPECT_FALSE(std::filesystem::exists(output));
    recorder.finalize();
    EXPECT_TRUE(std::filesystem::exists(output));
    const auto capture = read_capture(output);
    ASSERT_EQ(capture.records.size(), 2U);
    EXPECT_EQ(capture.source, "live");
    EXPECT_EQ(capture.records[0].raw_frame, malformed);
    EXPECT_EQ(capture.records[1].raw_frame, "not-json");
    EXPECT_EQ(capture.records[0].receive_monotonic_ns, 10);
    EXPECT_EQ(capture.records[1].receive_monotonic_ns, 20);
    EXPECT_THROW((Recorder{output, "other-session", 1024U, 2U}), std::invalid_argument);
}

TEST(Capture, RecorderRejectsOversizedAndNonmonotonicFrames) {
    using namespace arrakis::capture;
    TempDir dir;
    Recorder recorder(dir.path() / "bounded.arrcap", "session", 1024U * 1024U, 3U);
    EXPECT_THROW(recorder.append(std::string(kMaxRawFrameBytes + 1U, 'x'), 1, 1), std::length_error);
    recorder.append("valid", 2, 2);
    EXPECT_THROW(recorder.append("later wall time but earlier monotonic", 3, 1), std::invalid_argument);
}

TEST(Capture, BoundedAsyncReadCancelsAStalledLocalWebSocket) {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;
    asio::io_context server_context;
    tcp::acceptor acceptor(server_context, {asio::ip::make_address("127.0.0.1"), 0});
    const auto endpoint = acceptor.local_endpoint();
    std::exception_ptr server_error;
    std::thread server([&] {
        try {
            tcp::socket socket(server_context);
            acceptor.accept(socket);
            websocket::stream<tcp::socket> peer(std::move(socket));
            peer.accept();
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            boost::system::error_code ignored;
            peer.next_layer().close(ignored);
        } catch (...) {
            server_error = std::current_exception();
        }
    });

    asio::io_context client_context;
    websocket::stream<tcp::socket> client(client_context);
    client.next_layer().connect(endpoint);
    client.handshake("localhost", "/");
    beast::flat_buffer buffer;
    const auto start = std::chrono::steady_clock::now();
    bool timed_out = false;
    try {
        arrakis::capture::run_bounded_async(client_context, std::chrono::milliseconds(75),
            [&](auto completion) { client.async_read(buffer, completion); }, [&] {
                boost::system::error_code ignored;
                client.next_layer().cancel(ignored);
                client.next_layer().close(ignored);
            });
    } catch (const boost::system::system_error& error) {
        timed_out = error.code() == asio::error::timed_out;
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    server.join();
    if (server_error) std::rethrow_exception(server_error);
    EXPECT_TRUE(timed_out);
    EXPECT_GE(elapsed, std::chrono::milliseconds(50));
    EXPECT_LT(elapsed, std::chrono::milliseconds(1000));
}

TEST(Capture, PacingKeepsAbsoluteDeadlinesAfterSinkStallAndEmitsOneFrameOnce) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto packed = dir.path() / "events.arrcap";
    write_jsonl(input);
    pack_jsonl(input, packed, "synthetic", "session-a");
    const auto capture = read_capture(packed);
    const auto origin = std::chrono::steady_clock::time_point{};
    auto fake_now = origin;
    std::vector<std::chrono::steady_clock::time_point> deadlines;
    std::vector<std::string> emitted;
    replay_paced(capture, 1.0, origin,
        [&](auto deadline) { deadlines.push_back(deadline); fake_now = std::max(fake_now, deadline); },
        [&](const Record& record, std::int64_t) {
            emitted.push_back(record.raw_frame);
            if (emitted.size() == 1U) fake_now += std::chrono::seconds(10);
        });
    ASSERT_EQ(emitted.size(), 4U);
    EXPECT_EQ(std::count(emitted.begin(), emitted.end(), R"({"p":1})"), 2);
    EXPECT_EQ(deadlines[2] - origin, std::chrono::seconds(2));
    EXPECT_EQ(deadlines[3] - origin, std::chrono::seconds(7));
    EXPECT_GE(fake_now, deadlines.back());
}

TEST(Capture, RejectsInvalidSpeedAndScheduleOverflow) {
    using namespace arrakis::capture;
    Capture capture;
    EXPECT_THROW(static_cast<void>(schedule(capture, 0.0)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(schedule(capture, std::numeric_limits<double>::infinity())), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(schedule(capture, -1.0)), std::invalid_argument);
    capture.records.push_back({0, 0, 1, 0, {}, {}});
    capture.records.push_back({1, 1, 1, std::numeric_limits<std::int64_t>::max(), {}, {}});
    EXPECT_THROW(static_cast<void>(schedule(capture, std::numeric_limits<double>::min())), std::overflow_error);
    Capture near_deadline;
    near_deadline.records.push_back({0, 0, 1, 0, {}, {}});
    near_deadline.records.push_back({1, 1, 1, 1, {}, {}});
    const auto near_max = std::chrono::steady_clock::time_point::max() - std::chrono::nanoseconds(1);
    EXPECT_THROW(replay_paced(near_deadline, 0.5, near_max, [](auto) {}, [](const Record&, auto) {}), std::overflow_error);
}

TEST(Capture, RejectsTruncationCorruptionAndConfiguredBounds) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto packed = dir.path() / "events.arrcap";
    write_jsonl(input);
    pack_jsonl(input, packed, "synthetic", "session-a");
    EXPECT_THROW(static_cast<void>(read_capture(packed, 10)), std::length_error);
    EXPECT_THROW(pack_jsonl(input, dir.path() / "too-many.arrcap", "synthetic", "session-a", 4096, 2), std::length_error);
    auto bytes = [&] {
        std::ifstream in(packed, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }();
    bytes.pop_back();
    const auto truncated = dir.path() / "truncated.arrcap";
    { std::ofstream out(truncated, std::ios::binary); out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); }
    EXPECT_THROW(static_cast<void>(read_capture(truncated)), std::invalid_argument);
    bytes = [&] {
        std::ifstream in(packed, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }();
    const auto changed = bytes.find("burst-frame");
    ASSERT_NE(changed, std::string::npos);
    bytes[changed] = 'B';
    const auto corrupted = dir.path() / "corrupted.arrcap";
    { std::ofstream out(corrupted, std::ios::binary); out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); }
    EXPECT_THROW(static_cast<void>(read_capture(corrupted)), std::invalid_argument);
}

TEST(Capture, RejectsReceiveClockRegressionButAllowsEventTimeRegression) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto output = dir.path() / "events.arrcap";
    write_jsonl(input);
    auto content = [&] {
        std::ifstream in(input);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }();
    const auto pos = content.rfind("12000000000");
    ASSERT_NE(pos, std::string::npos);
    content.replace(pos, 11, "6000000000");
    { std::ofstream out(input); out << content; }
    EXPECT_THROW(pack_jsonl(input, output, "synthetic", "session-a"), std::invalid_argument);
}

TEST(Capture, RefusesOverwriteAndSameInputOutput) {
    using namespace arrakis::capture;
    TempDir dir;
    const auto input = dir.path() / "events.jsonl";
    const auto packed = dir.path() / "events.arrcap";
    write_jsonl(input);
    EXPECT_THROW(pack_jsonl(input, input, "synthetic", "session-a"), std::invalid_argument);
    pack_jsonl(input, packed, "synthetic", "session-a");
    EXPECT_THROW(pack_jsonl(input, packed, "synthetic", "session-a"), std::invalid_argument);
}
