#include "google/cloud/pubsub/message.h"
#include "google/cloud/pubsub/options.h"
#include "google/cloud/pubsub/publisher.h"
#include "google/cloud/options.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <cstdint>
#include <cstddef>
#include <future>
#include <poll.h>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <unistd.h>

namespace pubsub = ::google::cloud::pubsub;
constexpr std::size_t kMaxRecordBytes = 1U << 20;
constexpr std::size_t kMaxOrderingKeyBytes = 1024;

bool loopback_emulator_configured() {
    const char* value = std::getenv("PUBSUB_EMULATOR_HOST");
    if (value == nullptr) return false;
    const std::string_view endpoint(value);
    const auto colon = endpoint.find(':');
    if (colon == std::string_view::npos) return false;
    const auto host = endpoint.substr(0, colon);
    const auto port_text = endpoint.substr(colon + 1U);
    if ((host != "127.0.0.1" && host != "localhost") || port_text.empty()) return false;
    unsigned int port{};
    const auto [end, error] = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    return error == std::errc{} && end == port_text.data() + port_text.size() && port > 0U && port <= 65535U;
}

enum class FrameRead { complete, eof, timeout, invalid };

FrameRead read_exact(
    const int fd,
    char* destination,
    const std::size_t size,
    const std::chrono::steady_clock::time_point deadline,
    const bool allow_eof) {
    std::size_t received = 0;
    while (received < size) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return received == 0U && allow_eof ? FrameRead::timeout : FrameRead::invalid;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const auto timeout_ms = static_cast<int>(std::min<std::int64_t>(remaining, 1000));
        pollfd descriptor{fd, POLLIN, 0};
        const auto ready = ::poll(&descriptor, 1, timeout_ms);
        if (ready == 0) continue;
        if (ready < 0) {
            if (errno == EINTR) continue;
            return FrameRead::invalid;
        }
        if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) return FrameRead::invalid;
        const auto count = ::read(fd, destination + received, size - received);
        if (count == 0) return received == 0U && allow_eof ? FrameRead::eof : FrameRead::invalid;
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return FrameRead::invalid;
        }
        received += static_cast<std::size_t>(count);
    }
    return FrameRead::complete;
}

FrameRead read_frame(
    const int fd,
    std::vector<char>& frame,
    const std::chrono::steady_clock::time_point deadline) {
    std::array<unsigned char, 4> prefix{};
    const auto prefix_result = read_exact(
        fd, reinterpret_cast<char*>(prefix.data()), prefix.size(), deadline, true);
    if (prefix_result != FrameRead::complete) return prefix_result;
    const std::uint32_t size = (static_cast<std::uint32_t>(prefix[0]) << 24U) |
        (static_cast<std::uint32_t>(prefix[1]) << 16U) |
        (static_cast<std::uint32_t>(prefix[2]) << 8U) |
        static_cast<std::uint32_t>(prefix[3]);
    if (size == 0 || size > kMaxRecordBytes) {
        return FrameRead::invalid;
    }
    frame.resize(size);
    return read_exact(fd, frame.data(), frame.size(), deadline, false);
}

int main(int argc, char** argv) try {
    if (argc != 6) {
        std::cerr << "Usage: arrakis-pubsub-producer PROJECT_ID TOPIC_ID REGION MAX_MESSAGES MAX_DURATION_SECONDS\n"
                  << "Reads binary frames: uint32_be length, event_id NUL symbol NUL payload.\n"
                  << "Each frame is capped at 1 MiB; message cap is 1..100000 and duration is 1..1800 seconds.\n";
        return 2;
    }
    const std::string project_id(argv[1]);
    const std::string topic_id(argv[2]);
    const std::string region(argv[3]);
    std::size_t max_messages = 0;
    std::size_t max_duration_seconds = 0;
    const std::string_view max_messages_text(argv[4]);
    const std::string_view max_duration_text(argv[5]);
    const auto [messages_end, messages_error] = std::from_chars(
        max_messages_text.data(), max_messages_text.data() + max_messages_text.size(), max_messages);
    const auto [duration_end, duration_error] = std::from_chars(
        max_duration_text.data(), max_duration_text.data() + max_duration_text.size(), max_duration_seconds);
    if (messages_error != std::errc{} || messages_end != max_messages_text.data() + max_messages_text.size() ||
        duration_error != std::errc{} || duration_end != max_duration_text.data() + max_duration_text.size()) {
        std::cerr << "MAX_MESSAGES and MAX_DURATION_SECONDS must be integers\n";
        return 2;
    }
    if (project_id.empty() || topic_id.empty() || region.empty() || max_messages == 0 ||
        max_messages > 100000 || max_duration_seconds == 0 || max_duration_seconds > 1800) {
        std::cerr << "project, topic, region, MAX_MESSAGES (1..100000), and MAX_DURATION_SECONDS (1..1800) are required\n";
        return 2;
    }
    if (!loopback_emulator_configured()) {
        std::cerr << "This adapter is restricted to PUBSUB_EMULATOR_HOST on 127.0.0.1 or localhost; managed publishing is disabled.\n";
        return 2;
    }

    auto options = google::cloud::Options{}
        .set<pubsub::MessageOrderingOption>(true)
        .set<pubsub::RetryPolicyOption>(
            std::make_shared<pubsub::LimitedTimeRetryPolicy>(std::chrono::seconds(5)))
        .set<pubsub::MaxPendingMessagesOption>(1)
        .set<pubsub::MaxPendingBytesOption>(static_cast<std::int64_t>(kMaxRecordBytes + 4));
    auto publisher = pubsub::Publisher(pubsub::MakePublisherConnection(
        region, pubsub::Topic(project_id, topic_id), options));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(max_duration_seconds);
    std::vector<char> frame;
    std::size_t message_count = 0;
    bool timed_out = false;
    while (message_count < max_messages) {
        const auto frame_status = read_frame(STDIN_FILENO, frame, deadline);
        if (frame_status == FrameRead::eof) break;
        if (frame_status == FrameRead::timeout) {
            timed_out = true;
            break;
        }
        if (frame_status != FrameRead::complete) {
            std::cerr << "invalid, truncated, or duration-expired length-prefixed input frame\n";
            return 1;
        }
        const std::string_view bytes(frame.data(), frame.size());
        const auto id_end = bytes.find('\0');
        const auto key_end = id_end == std::string_view::npos
            ? std::string_view::npos : bytes.find('\0', id_end + 1);
        if (id_end == std::string_view::npos || key_end == std::string_view::npos ||
            id_end == 0 || key_end == id_end + 1 || key_end + 1 >= bytes.size() ||
            key_end - id_end - 1 > kMaxOrderingKeyBytes) {
            std::cerr << "input frame " << (message_count + 1)
                      << " has invalid event ID, symbol, or empty payload\n";
            return 1;
        }
        std::string event_id(bytes.substr(0, id_end));
        std::string symbol(bytes.substr(id_end + 1, key_end - id_end - 1));
        std::string payload(bytes.substr(key_end + 1));
        auto publish_result = publisher.Publish(pubsub::MessageBuilder{}
            .SetData(std::move(payload))
            .SetOrderingKey(symbol)
            .SetAttribute("arrakis_event_id", std::move(event_id))
            .Build());
        if (publish_result.wait_until(deadline) != std::future_status::ready) {
            std::cerr << "publish did not finish before duration cap at frame "
                      << (message_count + 1) << '\n';
            return 1;
        }
        auto result = publish_result.get();
        if (!result) {
            std::cerr << "publish failed at frame " << (message_count + 1) << ": "
                      << result.status() << '\n';
            publisher.Flush();
            return 1;
        }
        std::cout << *result << '\n';
        ++message_count;
    }
    publisher.Flush();
    std::cout << "published_messages=" << message_count << " duration_limit_seconds="
              << max_duration_seconds << " stopped_by_duration=" << (timed_out ? "true" : "false") << '\n';
    return 0;
} catch (google::cloud::Status const& status) {
    std::cerr << "Pub/Sub status: " << status << '\n';
    return 1;
} catch (std::exception const& error) {
    std::cerr << "Pub/Sub publisher error: " << error.what() << '\n';
    return 1;
}
