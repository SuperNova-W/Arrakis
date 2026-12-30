#include "arrakis/capture/bounded_async.hpp"
#include "arrakis/capture/capture_recorder.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <gtest/gtest.h>

#include <chrono>
#include <exception>
#include <filesystem>
#include <string>
#include <thread>

namespace {

class TempDir {
public:
    TempDir() : path_(std::filesystem::temp_directory_path() /
        ("arrakis-capture-recorder-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(path_);
    }
    ~TempDir() { std::error_code ignored; std::filesystem::remove_all(path_, ignored); }
    const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

}  // namespace

TEST(CaptureRecorder, PreservesMalformedFramesAndEnforcesLimitsBeforeAtomicFinalize) {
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
    ASSERT_TRUE(std::filesystem::exists(output));
    const auto capture = read_capture(output);
    ASSERT_EQ(capture.records.size(), 2U);
    EXPECT_EQ(capture.source, "live");
    EXPECT_EQ(capture.records[0].raw_frame, malformed);
    EXPECT_EQ(capture.records[1].raw_frame, "not-json");
    EXPECT_EQ(capture.records[0].receive_monotonic_ns, 10);
    EXPECT_EQ(capture.records[1].receive_monotonic_ns, 20);
    EXPECT_THROW((Recorder{output, "other-session", 1024U, 2U}), std::invalid_argument);
}

TEST(CaptureRecorder, RejectsOversizedFramesByteLimitAndRegressingReceiveTime) {
    using namespace arrakis::capture;
    TempDir dir;
    Recorder recorder(dir.path() / "bounded.arrcap", "session", 1024U, 3U);
    EXPECT_THROW(recorder.append(std::string(kMaxRawFrameBytes + 1U, 'x'), 1, 1), std::length_error);
    recorder.append("valid", 2, 2);
    EXPECT_THROW(recorder.append("later wall time but earlier monotonic", 3, 1), std::invalid_argument);
    EXPECT_THROW(recorder.append(std::string(900U, 'x'), 3, 3), std::length_error);
    recorder.finalize();
    const auto finalized = read_capture(dir.path() / "bounded.arrcap");
    ASSERT_EQ(finalized.records.size(), 1U);
    EXPECT_EQ(finalized.records.front().raw_frame, "valid");
}

TEST(CaptureRecorder, CancelsAStalledLoopbackWebSocketReadAtTheDeadline) {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;
    asio::io_context server_context;
    tcp::acceptor acceptor(server_context, {asio::ip::make_address("127.0.0.1"), 0});
    const auto endpoint = acceptor.local_endpoint();
    std::exception_ptr server_error;
    std::jthread server([&] {
        try {
            tcp::socket socket(server_context);
            acceptor.non_blocking(true);
            const auto accept_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!socket.is_open() && std::chrono::steady_clock::now() < accept_deadline) {
                boost::system::error_code error;
                acceptor.accept(socket, error);
                if (!error) break;
                if (error != asio::error::would_block && error != asio::error::try_again)
                    throw boost::system::system_error(error);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (!socket.is_open()) throw std::runtime_error("timed out accepting local test websocket");
            websocket::stream<tcp::socket> peer(std::move(socket));
            websocket::stream_base::timeout peer_timeout;
            peer_timeout.handshake_timeout = std::chrono::seconds(1);
            peer_timeout.idle_timeout = std::chrono::seconds(1);
            peer.set_option(peer_timeout);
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
    try {
        client.next_layer().connect(endpoint);
        client.handshake("localhost", "/");
    } catch (...) {
        server.join();
        if (server_error) std::rethrow_exception(server_error);
        throw;
    }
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

TEST(CaptureRecorder, HealthyLoopbackFrameCancelsTimerAndReturnsPromptly) {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;
    asio::io_context server_context;
    tcp::acceptor acceptor(server_context, {asio::ip::make_address("127.0.0.1"), 0});
    const auto endpoint = acceptor.local_endpoint();
    std::exception_ptr server_error;
    std::jthread server([&] {
        try {
            tcp::socket socket(server_context);
            acceptor.non_blocking(true);
            const auto accept_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!socket.is_open() && std::chrono::steady_clock::now() < accept_deadline) {
                boost::system::error_code error;
                acceptor.accept(socket, error);
                if (!error) break;
                if (error != asio::error::would_block && error != asio::error::try_again)
                    throw boost::system::system_error(error);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (!socket.is_open()) throw std::runtime_error("timed out accepting local test websocket");
            websocket::stream<tcp::socket> peer(std::move(socket));
            websocket::stream_base::timeout peer_timeout;
            peer_timeout.handshake_timeout = std::chrono::seconds(1);
            peer_timeout.idle_timeout = std::chrono::seconds(1);
            peer.set_option(peer_timeout);
            peer.accept();
            const std::string payload = "synthetic-local-frame";
            peer.write(asio::buffer(payload));
            boost::system::error_code ignored;
            peer.next_layer().close(ignored);
        } catch (...) {
            server_error = std::current_exception();
        }
    });

    asio::io_context client_context;
    websocket::stream<tcp::socket> client(client_context);
    try {
        client.next_layer().connect(endpoint);
        client.handshake("localhost", "/");
    } catch (...) {
        server.join();
        if (server_error) std::rethrow_exception(server_error);
        throw;
    }
    beast::flat_buffer buffer;
    const auto start = std::chrono::steady_clock::now();
    arrakis::capture::run_bounded_async(client_context, std::chrono::seconds(2),
        [&](auto completion) { client.async_read(buffer, completion); }, [&] {
            boost::system::error_code ignored;
            client.next_layer().cancel(ignored);
            client.next_layer().close(ignored);
        });
    const auto elapsed = std::chrono::steady_clock::now() - start;
    server.join();
    if (server_error) std::rethrow_exception(server_error);
    EXPECT_EQ(beast::buffers_to_string(buffer.data()), "synthetic-local-frame");
    EXPECT_LT(elapsed, std::chrono::seconds(1));
}

TEST(CaptureRecorder, HealthyLoopbackMessageReturnsWithoutWaitingForCancelledTimer) {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;
    asio::io_context server_context;
    tcp::acceptor acceptor(server_context, {asio::ip::make_address("127.0.0.1"), 0});
    const auto endpoint = acceptor.local_endpoint();
    std::exception_ptr server_error;
    std::jthread server([&] {
        try {
            tcp::socket socket(server_context);
            acceptor.accept(socket);
            websocket::stream<tcp::socket> peer(std::move(socket));
            peer.accept();
            peer.text(true);
            peer.write(boost::asio::buffer(std::string("synthetic-finnhub-frame")));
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
    arrakis::capture::run_bounded_async(client_context, std::chrono::seconds(2),
        [&](auto completion) { client.async_read(buffer, completion); }, [&] {
            boost::system::error_code ignored;
            client.next_layer().cancel(ignored);
            client.next_layer().close(ignored);
        });
    const auto elapsed = std::chrono::steady_clock::now() - start;
    server.join();
    if (server_error) std::rethrow_exception(server_error);
    EXPECT_EQ(beast::buffers_to_string(buffer.data()), "synthetic-finnhub-frame");
    EXPECT_LT(elapsed, std::chrono::seconds(1));
}
