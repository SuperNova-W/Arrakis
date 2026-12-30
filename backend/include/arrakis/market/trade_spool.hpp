#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <vector>

namespace arrakis::market {

struct SpooledTrade final {
    std::uint64_t sequence{};
    std::vector<std::byte> payload;
};

class TradeSpoolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class TradeSpoolIntegrityError final : public TradeSpoolError {
public:
    using TradeSpoolError::TradeSpoolError;
};

class TradeSpoolLocked final : public TradeSpoolError {
public:
    using TradeSpoolError::TradeSpoolError;
};

class TradeSpoolCapacityExceeded final : public TradeSpoolError {
public:
    using TradeSpoolError::TradeSpoolError;
};

class TradeSpool final {
public:
    TradeSpool(std::filesystem::path directory,
               std::size_t maximum_pending_records,
               std::uint64_t maximum_pending_bytes);
    ~TradeSpool();

    TradeSpool(const TradeSpool&) = delete;
    TradeSpool& operator=(const TradeSpool&) = delete;
    TradeSpool(TradeSpool&&) = delete;
    TradeSpool& operator=(TradeSpool&&) = delete;

    [[nodiscard]] std::vector<std::uint64_t> append_batch(
        std::span<const std::vector<std::byte>> payloads);
    [[nodiscard]] const std::vector<SpooledTrade>& pending_records() const noexcept {
        return pending_records_;
    }
    [[nodiscard]] std::uint64_t pending_bytes() const noexcept { return pending_bytes_; }
    [[nodiscard]] std::uint64_t acknowledged_sequence() const noexcept {
        return acknowledged_sequence_;
    }
    [[nodiscard]] std::uint64_t last_sequence() const noexcept { return last_sequence_; }

    void acknowledge_through(std::uint64_t sequence);

private:
    void load();
    void persist_acknowledged_sequence(std::uint64_t sequence);
    void compact_journal();
    void ensure_usable() const;

    std::filesystem::path directory_;
    std::filesystem::path journal_path_;
    std::filesystem::path acknowledged_path_;
    std::filesystem::path lock_path_;
    int lock_descriptor_{-1};
    std::size_t maximum_pending_records_{};
    std::uint64_t maximum_pending_bytes_{};
    std::uint64_t pending_bytes_{};
    std::uint64_t acknowledged_sequence_{};
    std::uint64_t last_sequence_{};
    std::vector<SpooledTrade> pending_records_;
    bool poisoned_{};
};

}  // namespace arrakis::market
