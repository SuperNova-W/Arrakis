#include "arrakis/capture/capture_replay.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <sys/wait.h>
#include <spawn.h>
#include <unistd.h>

extern char** environ;

#ifndef ARRAKIS_MARKET_INGESTION_PATH
#error ARRAKIS_MARKET_INGESTION_PATH must name the market-ingestion executable
#endif

namespace {
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;

class TempDir {
public:
    TempDir() : path_(std::filesystem::temp_directory_path() /
        ("arrakis-capture-cli-" + std::to_string(::getpid()))) {
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }
    ~TempDir() { std::error_code ignored; std::filesystem::remove_all(path_, ignored); }
    const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, const std::string& content) {
    std::ofstream output(path, std::ios::binary);
    output << content;
    if (!output) throw std::runtime_error("cannot write local CLI fixture file");
}

TEST(CaptureRecorderCli, CapturesMalformedAndValidFramesOverTrustedLoopbackTlsWithoutKafka) {
    TempDir dir;
    const auto cert = dir.path() / "localhost.crt";
    const auto key = dir.path() / "localhost.key";
    const auto cert_command = "openssl req -x509 -newkey rsa:2048 -nodes -keyout " + key.string() +
        " -out " + cert.string() + " -subj /CN=localhost -addext subjectAltName=DNS:localhost -days 1 >/dev/null 2>&1";
    ASSERT_EQ(std::system(cert_command.c_str()), 0);

    const auto config = dir.path() / "ingestion.json";
    asio::io_context server_context;
    tcp::acceptor acceptor(server_context, {asio::ip::make_address("127.0.0.1"), 0});
    write_file(config, "{\"websocket_host\":\"localhost\",\"websocket_port\":\"" +
        std::to_string(acceptor.local_endpoint().port()) + "\",\"websocket_path\":\"/\",\"symbols\":[\"XLK\"]}");

    std::exception_ptr server_error;
    std::jthread provider([&] {
        try {
            ssl::context tls(ssl::context::tls_server);
            tls.use_certificate_chain_file(cert.string());
            tls.use_private_key_file(key.string(), ssl::context::pem);
            tcp::socket socket(server_context);
            acceptor.accept(socket);
            beast::ssl_stream<tcp::socket> tls_stream(std::move(socket), tls);
            tls_stream.handshake(ssl::stream_base::server);
            websocket::stream<beast::ssl_stream<tcp::socket>> peer(std::move(tls_stream));
            peer.accept();
            beast::flat_buffer subscribe;
            peer.read(subscribe);
            EXPECT_EQ(beast::buffers_to_string(subscribe.data()), "{\"type\":\"subscribe\",\"symbol\":\"XLK\"}");
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            peer.text(true);
            const std::string malformed = "{\"data\":[oops]}";
            const std::string valid = R"({"type":"trade","data":[{"s":"XLK","p":71.0,"v":2,"t":1703791801000,"c":["@"]}]})";
            peer.write(asio::buffer(malformed));
            peer.write(asio::buffer(valid));
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        } catch (...) {
            server_error = std::current_exception();
        }
    });

    const auto output = dir.path() / "capture.arrcap";
    const auto binary = std::string(ARRAKIS_MARKET_INGESTION_PATH);
    const auto binary_string = binary;
    const auto config_string = config.string();
    const auto output_string = output.string();
    std::vector<std::string> args{
        binary, "--symbols", "XLK", "--capture", output_string,
        "--capture-max-records", "2", "--capture-max-bytes", "4096",
        "--capture-max-seconds", "10", "--capture-idle-seconds", "3"};
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    ::setenv("ARRAKIS_INGESTION_CONFIG", config_string.c_str(), 1);
    ::setenv("ARRAKIS_INGESTION_CA_FILE", cert.c_str(), 1);
    ::setenv("FINNHUB_API_KEY", "local-test-only", 1);
    ::setenv("KAFKA_BOOTSTRAP_SERVERS", "127.0.0.1:1", 1);
    pid_t child{};
    ASSERT_EQ(::posix_spawn(&child, binary_string.c_str(), nullptr, nullptr, argv.data(), environ), 0);
    int status{};
    const auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (::waitpid(child, &status, WNOHANG) == 0 && std::chrono::steady_clock::now() < wait_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (::waitpid(child, &status, WNOHANG) == 0) {
        ::kill(child, SIGKILL);
        ::waitpid(child, &status, 0);
        FAIL() << "capture CLI exceeded bounded local test deadline";
    }
    provider.join();
    if (server_error) std::rethrow_exception(server_error);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 0);
    ASSERT_TRUE(std::filesystem::exists(output));
    const auto capture = arrakis::capture::read_capture(output);
    ASSERT_EQ(capture.records.size(), 2U);
    EXPECT_EQ(capture.source, "live");
    EXPECT_EQ(capture.records[0].raw_frame, "{\"data\":[oops]}");
    EXPECT_EQ(capture.records[1].raw_frame,
        R"({"type":"trade","data":[{"s":"XLK","p":71.0,"v":2,"t":1703791801000,"c":["@"]}]})");
    EXPECT_FALSE(capture.sha256.empty());
}

}  // namespace
