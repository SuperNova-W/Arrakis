#include "arrakis/market/trade_spool.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace arrakis::market {
namespace {

constexpr std::array<std::byte, 8> kJournalMagic{
    std::byte{'A'}, std::byte{'R'}, std::byte{'R'}, std::byte{'K'},
    std::byte{'S'}, std::byte{'P'}, std::byte{'0'}, std::byte{'1'}};
constexpr std::array<std::byte, 8> kAcknowledgedMagic{
    std::byte{'A'}, std::byte{'R'}, std::byte{'R'}, std::byte{'K'},
    std::byte{'A'}, std::byte{'C'}, std::byte{'K'}, std::byte{'1'}};
constexpr std::size_t kJournalHeaderSize = 24;
constexpr std::size_t kAcknowledgedFileSize = 20;

std::uint32_t crc32(std::span<const std::byte> bytes) {
    std::uint32_t value = 0xffffffffU;
    for (const auto byte : bytes) {
        value ^= std::to_integer<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit) {
            const auto mask = static_cast<std::uint32_t>(-
                static_cast<std::int32_t>(value & 1U));
            value = (value >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~value;
}

void write_u32(std::span<std::byte> output, std::size_t offset, std::uint32_t value) {
    for (std::size_t index = 0; index < 4; ++index) {
        output[offset + index] = static_cast<std::byte>(
            (value >> static_cast<unsigned int>((3U - static_cast<unsigned int>(index)) * 8U)) & 0xffU);
    }
}

void write_u64(std::span<std::byte> output, std::size_t offset, std::uint64_t value) {
    for (std::size_t index = 0; index < 8; ++index) {
        output[offset + index] = static_cast<std::byte>(
            (value >> static_cast<unsigned int>((7U - static_cast<unsigned int>(index)) * 8U)) & 0xffU);
    }
}

std::uint32_t read_u32(std::span<const std::byte> input, std::size_t offset) {
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < 4; ++index) {
        value = (value << 8U) | std::to_integer<std::uint8_t>(input[offset + index]);
    }
    return value;
}

std::uint64_t read_u64(std::span<const std::byte> input, std::size_t offset) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value = (value << 8U) | std::to_integer<std::uint8_t>(input[offset + index]);
    }
    return value;
}

[[noreturn]] void throw_io_error(const std::string& operation,
                                 const std::filesystem::path& path) {
    throw TradeSpoolError(operation + " " + path.string() + ": " + std::strerror(errno));
}

void write_all(int descriptor, std::span<const std::byte> bytes,
               const std::filesystem::path& path) {
    std::size_t written = 0;
    while (written < bytes.size()) {
        const auto amount = ::write(descriptor, bytes.data() + written, bytes.size() - written);
        if (amount < 0) {
            if (errno == EINTR) continue;
            throw_io_error("write", path);
        }
        if (amount == 0) throw TradeSpoolError("short write to " + path.string());
        written += static_cast<std::size_t>(amount);
    }
}

std::vector<std::byte> journal_record(std::uint64_t sequence,
                                      std::span<const std::byte> payload) {
    if (payload.empty() || payload.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument("spooled trade payload must fit in a non-empty uint32 length");
    }
    std::vector<std::byte> record(kJournalHeaderSize + payload.size());
    std::copy(kJournalMagic.begin(), kJournalMagic.end(), record.begin());
    write_u64(record, 8, sequence);
    write_u32(record, 16, static_cast<std::uint32_t>(payload.size()));
    write_u32(record, 20, crc32(payload));
    std::copy(payload.begin(), payload.end(), record.begin() + static_cast<std::ptrdiff_t>(kJournalHeaderSize));
    return record;
}

void sync_directory(const std::filesystem::path& directory) {
    const int descriptor = ::open(directory.c_str(), O_RDONLY);
    if (descriptor < 0) throw_io_error("open directory", directory);
    const int result = ::fsync(descriptor);
    const int saved_errno = errno;
    static_cast<void>(::close(descriptor));
    if (result != 0) {
        errno = saved_errno;
        throw_io_error("fsync directory", directory);
    }
}

void write_atomic_file(const std::filesystem::path& path,
                       std::span<const std::byte> bytes) {
    auto temporary = path;
    temporary += ".tmp";
    const int descriptor = ::open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (descriptor < 0) throw_io_error("open", temporary);
    try {
        write_all(descriptor, bytes, temporary);
        if (::fsync(descriptor) != 0) throw_io_error("fsync", temporary);
        if (::close(descriptor) != 0) throw_io_error("close", temporary);
    } catch (...) {
        static_cast<void>(::close(descriptor));
        throw;
    }
    if (::rename(temporary.c_str(), path.c_str()) != 0) throw_io_error("rename", path);
    sync_directory(path.parent_path());
}

}  // namespace

TradeSpool::TradeSpool(std::filesystem::path directory,
                       const std::size_t maximum_pending_records,
                       const std::uint64_t maximum_pending_bytes)
    : directory_(std::move(directory)),
      journal_path_(directory_ / "market-trades.journal"),
      acknowledged_path_(directory_ / "market-trades.ack"),
      lock_path_(directory_ / "market-trades.lock"),
      maximum_pending_records_(maximum_pending_records),
      maximum_pending_bytes_(maximum_pending_bytes) {
    if (maximum_pending_records_ == 0 || maximum_pending_bytes_ < kJournalHeaderSize + 1U) {
        throw std::invalid_argument("trade spool limits must allow at least one non-empty record");
    }
    std::filesystem::create_directories(directory_);
    lock_descriptor_ = ::open(lock_path_.c_str(), O_CREAT | O_RDWR, 0600);
    if (lock_descriptor_ < 0) throw_io_error("open lock", lock_path_);
    if (::flock(lock_descriptor_, LOCK_EX | LOCK_NB) != 0) {
        const auto saved_errno = errno;
        static_cast<void>(::close(lock_descriptor_));
        lock_descriptor_ = -1;
        if (saved_errno == EWOULDBLOCK || saved_errno == EAGAIN) {
            throw TradeSpoolLocked("another market-ingestion process owns " + directory_.string());
        }
        errno = saved_errno;
        throw_io_error("lock", lock_path_);
    }
    try {
        load();
    } catch (...) {
        static_cast<void>(::flock(lock_descriptor_, LOCK_UN));
        static_cast<void>(::close(lock_descriptor_));
        lock_descriptor_ = -1;
        throw;
    }
}

TradeSpool::~TradeSpool() {
    if (lock_descriptor_ >= 0) {
        static_cast<void>(::flock(lock_descriptor_, LOCK_UN));
        static_cast<void>(::close(lock_descriptor_));
    }
}

void TradeSpool::ensure_usable() const {
    if (poisoned_) throw TradeSpoolError("trade spool is unusable after a prior I/O failure; reopen it to recover");
}

void TradeSpool::load() {
    if (std::filesystem::exists(acknowledged_path_)) {
        std::ifstream acknowledged_file(acknowledged_path_, std::ios::binary);
        std::array<std::byte, kAcknowledgedFileSize> bytes{};
        if (!acknowledged_file.read(reinterpret_cast<char*>(bytes.data()),
                                    static_cast<std::streamsize>(bytes.size())) ||
            acknowledged_file.peek() != std::char_traits<char>::eof()) {
            throw TradeSpoolIntegrityError("trade spool acknowledgement file has an invalid length");
        }
        if (!std::equal(kAcknowledgedMagic.begin(), kAcknowledgedMagic.end(), bytes.begin()) ||
            read_u32(bytes, 16) != crc32(std::span<const std::byte>{bytes.data(), 16})) {
            throw TradeSpoolIntegrityError("trade spool acknowledgement file failed validation");
        }
        acknowledged_sequence_ = read_u64(bytes, 8);
    }
    last_sequence_ = acknowledged_sequence_;

    std::ifstream journal(journal_path_, std::ios::binary);
    if (!journal) {
        if (!std::filesystem::exists(journal_path_)) return;
        throw TradeSpoolError("could not open trade spool journal " + journal_path_.string());
    }

    std::uint64_t previous_sequence = 0;
    bool saw_record = false;
    while (true) {
        std::array<std::byte, kJournalHeaderSize> header{};
        journal.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
        const auto header_bytes = journal.gcount();
        if (header_bytes == 0 && journal.eof()) break;
        if (header_bytes != static_cast<std::streamsize>(header.size())) {
            // A forced stop can interrupt the final append after a valid prefix.
            // Drop only that incomplete tail; checksum or sequence failures remain
            // fatal because they can indicate corruption in an acknowledged prefix.
            journal.close();
            std::error_code resize_error;
            std::filesystem::resize_file(journal_path_,
                std::filesystem::file_size(journal_path_) - static_cast<std::uintmax_t>(header_bytes),
                resize_error);
            if (resize_error) {
                throw TradeSpoolError("could not truncate incomplete trade spool header: " +
                                      resize_error.message());
            }
            break;
        }
        if (!std::equal(kJournalMagic.begin(), kJournalMagic.end(), header.begin())) {
            throw TradeSpoolIntegrityError("trade spool journal contains an invalid record marker");
        }
        const auto sequence = read_u64(header, 8);
        const auto payload_size = read_u32(header, 16);
        const auto expected_crc = read_u32(header, 20);
        if (static_cast<std::uint64_t>(payload_size) + kJournalHeaderSize > maximum_pending_bytes_) {
            throw TradeSpoolCapacityExceeded("trade spool journal record exceeds its configured byte capacity");
        }
        if (sequence == 0 || payload_size == 0 || sequence != previous_sequence + 1U) {
            if (!(previous_sequence == 0 && sequence == acknowledged_sequence_ + 1U && payload_size > 0)) {
                throw TradeSpoolIntegrityError("trade spool journal sequence or payload length is invalid");
            }
        }
        if (!saw_record && sequence > 1U && sequence != acknowledged_sequence_ + 1U) {
            throw TradeSpoolIntegrityError("trade spool journal is missing an unacknowledged sequence");
        }
        std::vector<std::byte> payload(payload_size);
        if (!journal.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size()))) {
            const auto received = static_cast<std::uint64_t>(journal.gcount());
            journal.close();
            std::error_code resize_error;
            const auto file_size = std::filesystem::file_size(journal_path_);
            std::filesystem::resize_file(journal_path_, file_size - received - kJournalHeaderSize,
                                         resize_error);
            if (resize_error) {
                throw TradeSpoolError("could not truncate incomplete trade spool payload: " +
                                      resize_error.message());
            }
            break;
        }
        if (crc32(payload) != expected_crc) {
            throw TradeSpoolIntegrityError("trade spool journal record checksum does not match");
        }
        previous_sequence = sequence;
        saw_record = true;
        last_sequence_ = std::max(last_sequence_, sequence);
        if (sequence > acknowledged_sequence_) {
            const auto encoded_size = static_cast<std::uint64_t>(kJournalHeaderSize + payload.size());
            pending_bytes_ += encoded_size;
            pending_records_.push_back({sequence, std::move(payload)});
        }
    }
    if (saw_record && previous_sequence < acknowledged_sequence_) {
        throw TradeSpoolIntegrityError("trade spool journal ends before its durable acknowledgement");
    }
    if (pending_records_.size() > maximum_pending_records_ || pending_bytes_ > maximum_pending_bytes_) {
        throw TradeSpoolCapacityExceeded("recovered trade spool exceeds its configured pending capacity");
    }
}

std::vector<std::uint64_t> TradeSpool::append_batch(
    const std::span<const std::vector<std::byte>> payloads) {
    ensure_usable();
    if (payloads.empty()) return {};
    if (payloads.size() > maximum_pending_records_ - pending_records_.size()) {
        throw TradeSpoolCapacityExceeded("trade spool reached its configured pending-record capacity");
    }

    std::uint64_t additional_bytes = 0;
    for (const auto& payload : payloads) {
        if (payload.empty() || payload.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::invalid_argument("spooled trade payload must fit in a non-empty uint32 length");
        }
        const auto record_bytes = static_cast<std::uint64_t>(kJournalHeaderSize) + payload.size();
        if (record_bytes > maximum_pending_bytes_ - std::min(maximum_pending_bytes_, additional_bytes)) {
            throw TradeSpoolCapacityExceeded("trade spool batch exceeds its configured byte capacity");
        }
        additional_bytes += record_bytes;
    }
    if (additional_bytes > maximum_pending_bytes_ - pending_bytes_) {
        throw TradeSpoolCapacityExceeded("trade spool reached its configured pending-byte capacity");
    }
    if (payloads.size() > std::numeric_limits<std::uint64_t>::max() - last_sequence_) {
        throw TradeSpoolError("trade spool sequence number is exhausted");
    }

    const int descriptor = ::open(journal_path_.c_str(), O_CREAT | O_APPEND | O_WRONLY, 0600);
    if (descriptor < 0) throw_io_error("open journal", journal_path_);
    std::vector<std::uint64_t> sequences;
    sequences.reserve(payloads.size());
    auto sequence = last_sequence_;
    try {
        for (const auto& payload : payloads) {
            const auto next_sequence = ++sequence;
            const auto record = journal_record(next_sequence, payload);
            write_all(descriptor, record, journal_path_);
            sequences.push_back(next_sequence);
        }
        if (::fsync(descriptor) != 0) throw_io_error("fsync journal", journal_path_);
        if (::close(descriptor) != 0) throw_io_error("close journal", journal_path_);
    } catch (...) {
        poisoned_ = true;
        static_cast<void>(::close(descriptor));
        throw;
    }
    try {
        sync_directory(directory_);
    } catch (...) {
        poisoned_ = true;
        throw;
    }
    for (std::size_t index = 0; index < payloads.size(); ++index) {
        pending_records_.push_back({sequences[index], payloads[index]});
        pending_bytes_ += static_cast<std::uint64_t>(kJournalHeaderSize + payloads[index].size());
    }
    last_sequence_ = sequence;
    return sequences;
}

void TradeSpool::persist_acknowledged_sequence(const std::uint64_t sequence) {
    std::array<std::byte, kAcknowledgedFileSize> bytes{};
    std::copy(kAcknowledgedMagic.begin(), kAcknowledgedMagic.end(), bytes.begin());
    write_u64(bytes, 8, sequence);
    write_u32(bytes, 16, crc32(std::span<const std::byte>{bytes.data(), 16}));
    write_atomic_file(acknowledged_path_, bytes);
}

void TradeSpool::compact_journal() {
    auto temporary = journal_path_;
    temporary += ".compact.tmp";
    const int descriptor = ::open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (descriptor < 0) throw_io_error("open compact journal", temporary);
    try {
        for (const auto& record : pending_records_) {
            const auto encoded = journal_record(record.sequence, record.payload);
            write_all(descriptor, encoded, temporary);
        }
        if (::fsync(descriptor) != 0) throw_io_error("fsync compact journal", temporary);
        if (::close(descriptor) != 0) throw_io_error("close compact journal", temporary);
    } catch (...) {
        static_cast<void>(::close(descriptor));
        throw;
    }
    if (::rename(temporary.c_str(), journal_path_.c_str()) != 0) {
        throw_io_error("replace journal", journal_path_);
    }
    sync_directory(directory_);
}

void TradeSpool::acknowledge_through(const std::uint64_t sequence) {
    ensure_usable();
    if (sequence <= acknowledged_sequence_) return;
    const auto found = std::find_if(pending_records_.begin(), pending_records_.end(),
        [sequence](const SpooledTrade& record) { return record.sequence == sequence; });
    if (found == pending_records_.end()) {
        throw TradeSpoolIntegrityError("trade spool cannot acknowledge an unknown sequence");
    }

    try {
        persist_acknowledged_sequence(sequence);
        acknowledged_sequence_ = sequence;
        const auto acknowledged_end = std::next(found);
        for (auto it = pending_records_.begin(); it != acknowledged_end; ++it) {
            pending_bytes_ -= static_cast<std::uint64_t>(kJournalHeaderSize + it->payload.size());
        }
        pending_records_.erase(pending_records_.begin(), acknowledged_end);
        compact_journal();
    } catch (...) {
        poisoned_ = true;
        throw;
    }
}

}  // namespace arrakis::market
