#include "arrakis/market/trade_spool.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::filesystem::path temporary_directory() {
    return std::filesystem::temp_directory_path() /
        ("arrakis-trade-spool-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
}

std::vector<std::byte> payload(std::string_view value) {
    std::vector<std::byte> result;
    result.reserve(value.size());
    for (const auto character : value) result.push_back(static_cast<std::byte>(character));
    return result;
}

class TemporarySpoolDirectory final {
public:
    TemporarySpoolDirectory() : path_(temporary_directory()) {}
    ~TemporarySpoolDirectory() { std::error_code error; std::filesystem::remove_all(path_, error); }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
private:
    std::filesystem::path path_;
};

TEST(TradeSpoolTest, PendingFramesSurviveRestartAndAcknowledgeInOrder) {
    TemporarySpoolDirectory directory;
    const std::array<std::vector<std::byte>, 2> input{payload("trade-a"), payload("trade-b")};
    std::vector<std::uint64_t> sequences;
    {
        arrakis::market::TradeSpool spool(directory.path(), 8, 4096);
        sequences = spool.append_batch(input);
        ASSERT_EQ(sequences.size(), 2U);
        EXPECT_EQ(sequences[0], 1U);
        EXPECT_EQ(sequences[1], 2U);
        EXPECT_EQ(spool.pending_records().size(), 2U);
        EXPECT_GT(spool.pending_bytes(), 0U);
        EXPECT_THROW(arrakis::market::TradeSpool second_process(directory.path(), 8, 4096),
                     arrakis::market::TradeSpoolLocked);
    }

    {
        arrakis::market::TradeSpool recovered(directory.path(), 8, 4096);
        ASSERT_EQ(recovered.pending_records().size(), 2U);
        EXPECT_EQ(recovered.pending_records()[0].payload, input[0]);
        EXPECT_EQ(recovered.pending_records()[1].payload, input[1]);
        recovered.acknowledge_through(sequences[0]);
        ASSERT_EQ(recovered.pending_records().size(), 1U);
        EXPECT_EQ(recovered.pending_records()[0].sequence, sequences[1]);
    }

    {
        arrakis::market::TradeSpool recovered(directory.path(), 8, 4096);
        ASSERT_EQ(recovered.pending_records().size(), 1U);
        EXPECT_EQ(recovered.pending_records()[0].payload, input[1]);
        recovered.acknowledge_through(sequences[1]);
        EXPECT_TRUE(recovered.pending_records().empty());
        EXPECT_EQ(recovered.acknowledged_sequence(), sequences[1]);
        const std::array<std::vector<std::byte>, 1> later{payload("trade-c")};
        const auto next = recovered.append_batch(later);
        ASSERT_EQ(next.size(), 1U);
        EXPECT_EQ(next.front(), 3U);
    }

    {
        arrakis::market::TradeSpool recovered(directory.path(), 8, 4096);
        ASSERT_EQ(recovered.pending_records().size(), 1U);
        EXPECT_EQ(recovered.pending_records().front().sequence, 3U);
        EXPECT_EQ(recovered.pending_records().front().payload, payload("trade-c"));
    }
}

TEST(TradeSpoolTest, RejectsCapacityBeforeWritingAnyPartOfTheBatch) {
    TemporarySpoolDirectory directory;
    arrakis::market::TradeSpool spool(directory.path(), 1, 128);
    const std::array<std::vector<std::byte>, 2> oversized_batch{
        payload("trade-a"), payload("trade-b")};
    EXPECT_THROW(static_cast<void>(spool.append_batch(oversized_batch)),
                 arrakis::market::TradeSpoolCapacityExceeded);
    EXPECT_TRUE(spool.pending_records().empty());
    const std::array<std::vector<std::byte>, 1> accepted{payload("trade-a")};
    EXPECT_EQ(spool.append_batch(accepted).size(), 1U);
    EXPECT_THROW(static_cast<void>(spool.append_batch(accepted)),
                 arrakis::market::TradeSpoolCapacityExceeded);
    EXPECT_EQ(spool.pending_records().size(), 1U);
}

TEST(TradeSpoolTest, FailsClosedOnJournalChecksumCorruption) {
    TemporarySpoolDirectory directory;
    const std::array<std::vector<std::byte>, 1> input{payload("durable-trade")};
    {
        arrakis::market::TradeSpool spool(directory.path(), 4, 1024);
        ASSERT_EQ(spool.append_batch(input).size(), 1U);
    }

    const auto journal_path = directory.path() / "market-trades.journal";
    std::fstream journal(journal_path, std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(journal.good());
    journal.seekg(-1, std::ios::end);
    char value{};
    journal.read(&value, 1);
    ASSERT_TRUE(journal.good());
    value = static_cast<char>(value ^ 0x01);
    journal.seekp(-1, std::ios::end);
    journal.write(&value, 1);
    journal.close();

    EXPECT_THROW(arrakis::market::TradeSpool recovered(directory.path(), 4, 1024),
                 arrakis::market::TradeSpoolIntegrityError);
}

TEST(TradeSpoolTest, TruncatesOnlyAnIncompleteFinalAppendAfterRestart) {
    TemporarySpoolDirectory directory;
    const std::array<std::vector<std::byte>, 1> first{payload("durable-prefix")};
    {
        arrakis::market::TradeSpool spool(directory.path(), 4, 1024);
        ASSERT_EQ(spool.append_batch(first).size(), 1U);
    }

    const auto journal_path = directory.path() / "market-trades.journal";
    {
        std::ofstream journal(journal_path, std::ios::binary | std::ios::app);
        ASSERT_TRUE(journal.good());
        journal.write("ARRKSP", 6);  // A forced stop while writing the next record header.
    }

    arrakis::market::TradeSpool recovered(directory.path(), 4, 1024);
    ASSERT_EQ(recovered.pending_records().size(), 1U);
    EXPECT_EQ(recovered.pending_records().front().payload, first.front());
    const std::array<std::vector<std::byte>, 1> second{payload("after-recovery")};
    const auto next = recovered.append_batch(second);
    ASSERT_EQ(next.size(), 1U);
    EXPECT_EQ(next.front(), 2U);
}

}  // namespace
