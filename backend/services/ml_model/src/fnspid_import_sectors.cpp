#include <openssl/evp.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <ctime>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

constexpr std::string_view kSentinelEffectiveTo{"2099-12-31"};
constexpr std::uint64_t kBytesPerMiB = 1024ULL * 1024ULL;
constexpr std::uint64_t kMaximumFreeSpaceMib = std::numeric_limits<std::uint64_t>::max() / kBytesPerMiB;
constexpr std::array<std::string_view, 11> kSectors{
    "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};

struct Options final {
    std::filesystem::path input;
    std::filesystem::path holdings;
    std::filesystem::path market_calendar{"data/history/SPY.csv"};
    std::filesystem::path output{"data/fnspid/normalized/sector_articles.csv"};
    std::filesystem::path manifest{"data/fnspid/manifests/sector_import.json"};
    bool verify_existing_output{};
    std::uint64_t minimum_free_space_mib{512};
    std::string timestamp_policy{"conservative"};
    std::string from{"2019-01-01"};
    std::string to{"2023-12-31"};
};

struct NormalizedRow final {
    std::string article_id;
    std::string published_at_raw;
    std::string published_at_utc;
    std::string source_calendar_date;
    std::string trading_date;
    std::string sector;
    std::string symbol;
    std::string title;
    std::string summary;
    std::string url;
    std::string publisher;
    std::string content_hash;
    std::string timestamp_quality;
    bool extrapolated{};
};

[[nodiscard]] std::vector<std::string> read_record(std::istream& input) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    char character = 0;
    while (input.get(character)) {
        if (character == '"') {
            if (quoted && input.peek() == '"') {
                input.get(character);
                field.push_back('"');
            } else {
                quoted = !quoted;
            }
        } else if (character == ',' && !quoted) {
            fields.push_back(field);
            field.clear();
        } else if ((character == '\n' || character == '\r') && !quoted) {
            if (character == '\r' && input.peek() == '\n') input.get(character);
            fields.push_back(field);
            return fields;
        } else {
            field.push_back(character);
        }
    }
    if (quoted) throw std::runtime_error{"FNSPID input ended inside a quoted field"};
    if (!field.empty() || !fields.empty()) fields.push_back(field);
    return fields;
}

// Hash in the same buffered pass used by the CSV parser. FNSPID is large, so
// hashing the source one byte at a time or reopening it for a second pass is
// needlessly expensive. The wrapped stream buffer hashes each 64 KiB block as
// it is read by the parser.
class HashingInputBuffer final : public std::streambuf {
public:
    explicit HashingInputBuffer(std::streambuf* source)
        : source_{source}, context_{EVP_MD_CTX_new(), &EVP_MD_CTX_free} {
        if (source_ == nullptr || context_ == nullptr ||
            EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) != 1) {
            throw std::runtime_error{"Could not initialize FNSPID input checksum"};
        }
        setg(buffer_.data(), buffer_.data(), buffer_.data());
    }

    [[nodiscard]] std::string finalize() {
        if (finalized_) throw std::logic_error{"FNSPID input checksum was already finalized"};
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int digest_length = 0;
        if (EVP_DigestFinal_ex(context_.get(), digest.data(), &digest_length) != 1) {
            throw std::runtime_error{"Could not finalize FNSPID input checksum"};
        }
        finalized_ = true;
        std::ostringstream output;
        output << std::hex << std::setfill('0');
        for (unsigned int index = 0; index < digest_length; ++index) {
            output << std::setw(2) << static_cast<unsigned int>(digest[index]);
        }
        return output.str();
    }

    [[nodiscard]] std::uint64_t bytes_read() const noexcept { return bytes_read_; }

protected:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        const auto count = source_->sgetn(buffer_.data(), static_cast<std::streamsize>(buffer_.size()));
        if (count <= 0) return traits_type::eof();
        const auto byte_count = static_cast<std::size_t>(count);
        if (EVP_DigestUpdate(context_.get(), buffer_.data(), byte_count) != 1) {
            throw std::runtime_error{"Could not update FNSPID input checksum"};
        }
        bytes_read_ += static_cast<std::uint64_t>(count);
        setg(buffer_.data(), buffer_.data(), buffer_.data() + count);
        return traits_type::to_int_type(*gptr());
    }

private:
    std::streambuf* source_{};
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_;
    std::array<char, 64 * 1024> buffer_{};
    std::uint64_t bytes_read_{};
    bool finalized_{};
};

// Allows a source audit to reproduce the normalized CSV digest without
// creating a second copy of a multi-gigabyte article dataset.
class HashingOutputBuffer final : public std::streambuf {
public:
    HashingOutputBuffer() : context_{EVP_MD_CTX_new(), &EVP_MD_CTX_free} {
        if (context_ == nullptr || EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) != 1) {
            throw std::runtime_error{"Could not initialize normalized FNSPID audit checksum"};
        }
    }

    [[nodiscard]] std::string finalize() {
        if (finalized_ || failed_) throw std::runtime_error{"Could not finalize normalized FNSPID audit checksum"};
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int digest_length = 0;
        if (EVP_DigestFinal_ex(context_.get(), digest.data(), &digest_length) != 1) {
            throw std::runtime_error{"Could not finalize normalized FNSPID audit checksum"};
        }
        finalized_ = true;
        std::ostringstream output;
        output << std::hex << std::setfill('0');
        for (unsigned int index = 0; index < digest_length; ++index) {
            output << std::setw(2) << static_cast<unsigned int>(digest[index]);
        }
        return output.str();
    }

    [[nodiscard]] std::uint64_t bytes_written() const noexcept { return bytes_written_; }

protected:
    std::streamsize xsputn(const char* data, const std::streamsize count) override {
        if (count <= 0) return 0;
        const auto byte_count = static_cast<std::uint64_t>(count);
        if (byte_count > std::numeric_limits<std::uint64_t>::max() - bytes_written_ ||
            EVP_DigestUpdate(context_.get(), data, static_cast<std::size_t>(count)) != 1) {
            failed_ = true;
            return 0;
        }
        bytes_written_ += byte_count;
        return count;
    }

    int_type overflow(const int_type value) override {
        if (traits_type::eq_int_type(value, traits_type::eof())) return traits_type::not_eof(value);
        const auto character = traits_type::to_char_type(value);
        if (bytes_written_ == std::numeric_limits<std::uint64_t>::max() ||
            EVP_DigestUpdate(context_.get(), &character, 1U) != 1) {
            failed_ = true;
            return traits_type::eof();
        }
        ++bytes_written_;
        return value;
    }

private:
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_{nullptr, &EVP_MD_CTX_free};
    std::uint64_t bytes_written_{};
    bool failed_{};
    bool finalized_{};
};

[[nodiscard]] std::vector<std::string> split_csv_line(const std::string& line) {
    std::istringstream input{line};
    std::vector<std::string> fields;
    std::string field;
    while (std::getline(input, field, ',')) fields.push_back(field);
    if (!line.empty() && line.back() == ',') fields.emplace_back();
    return fields;
}

[[nodiscard]] std::string trim(std::string value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
        value.erase(value.begin());
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.pop_back();
    }
    return value;
}

[[nodiscard]] std::string lower(std::string value) {
    std::ranges::transform(value, value.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

[[nodiscard]] std::string sha256(const std::string_view value) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto byte : digest) output << std::setw(2) << static_cast<unsigned int>(byte);
    return output.str();
}

[[nodiscard]] std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input{path, std::ios::binary};
    if (!input) throw std::runtime_error{"Could not open normalized FNSPID output for hashing: " + path.string()};
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context{EVP_MD_CTX_new(), &EVP_MD_CTX_free};
    if (context == nullptr || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error{"Could not initialize normalized FNSPID output checksum"};
    }
    std::array<char, 64 * 1024> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) {
            throw std::runtime_error{"Could not update normalized FNSPID output checksum"};
        }
    }
    if (input.bad()) throw std::runtime_error{"I/O error while hashing normalized FNSPID output"};
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_length) != 1) {
        throw std::runtime_error{"Could not finalize normalized FNSPID output checksum"};
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

[[nodiscard]] std::string csv_escape(const std::string& value) {
    if (value.find_first_of(",\"\n\r") == std::string::npos) return value;
    std::string escaped{"\""};
    for (const auto character : value) {
        escaped.push_back(character);
        if (character == '"') escaped.push_back('"');
    }
    escaped.push_back('"');
    return escaped;
}

void write_normalized_csv(std::ostream& output, const std::vector<NormalizedRow>& rows) {
    output << "article_id,published_at_raw,published_at_utc,timestamp_quality,source_calendar_date,"
              "trading_date,sector,symbol,title,summary,url,publisher,content_hash\n";
    for (const auto& row : rows) {
        output << row.article_id << ',' << csv_escape(row.published_at_raw) << ','
               << row.published_at_utc << ',' << row.timestamp_quality << ',' << row.source_calendar_date << ','
               << row.trading_date << ',' << row.sector << ',' << row.symbol << ','
               << csv_escape(row.title) << ',' << csv_escape(row.summary) << ',' << csv_escape(row.url)
               << ',' << csv_escape(row.publisher) << ',' << row.content_hash << '\n';
    }
}

[[nodiscard]] std::string date_part(const std::string& value) {
    if (value.size() >= 10 && value[4] == '-' && value[7] == '-') return value.substr(0, 10);
    throw std::runtime_error{"Unsupported FNSPID date format: " + value};
}

[[nodiscard]] std::string normalize_utc_timestamp(std::string value) {
    value = trim(std::move(value));
    if (value.ends_with(" UTC")) {
        value.resize(value.size() - 4);
        return value + "Z";
    }
    if (value.ends_with('Z')) return value;
    return value + "Z";
}

[[nodiscard]] std::string date_from_epoch(const std::int64_t epoch_seconds) {
    const auto timestamp = static_cast<std::time_t>(epoch_seconds);
    std::tm utc{};
    if (gmtime_r(&timestamp, &utc) == nullptr) throw std::runtime_error{"Invalid market timestamp"};
    std::array<char, 11> buffer{};
    if (std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d", &utc) == 0) {
        throw std::runtime_error{"Could not format market date"};
    }
    return buffer.data();
}

[[nodiscard]] std::int64_t parse_utc_seconds(std::string value) {
    value = trim(std::move(value));
    if (value.ends_with(" UTC")) value.resize(value.size() - 4);
    if (value.ends_with('Z')) value.pop_back();
    if (value.size() < 19) throw std::invalid_argument{"Timestamp has no clock component"};
    std::tm parsed{};
    std::istringstream input{value.substr(0, 19)};
    input >> std::get_time(&parsed, "%Y-%m-%d %H:%M:%S");
    if (input.fail()) throw std::invalid_argument{"Invalid timestamp: " + value};
    return static_cast<std::int64_t>(timegm(&parsed));
}

[[nodiscard]] bool is_us_daylight(const std::string_view date) {
    const auto year = std::stoi(std::string{date.substr(0, 4)});
    const auto month = std::stoi(std::string{date.substr(5, 2)});
    const auto day = std::stoi(std::string{date.substr(8, 2)});
    std::tm march{};
    march.tm_year = year - 1900;
    march.tm_mon = 2;
    march.tm_mday = 1;
    const auto march_epoch = timegm(&march);
    std::tm march_utc{};
    gmtime_r(&march_epoch, &march_utc);
    const auto second_sunday = 1 + ((7 - march_utc.tm_wday) % 7) + 7;
    std::tm november{};
    november.tm_year = year - 1900;
    november.tm_mon = 10;
    november.tm_mday = 1;
    const auto november_epoch = timegm(&november);
    std::tm november_utc{};
    gmtime_r(&november_epoch, &november_utc);
    const auto first_sunday = 1 + ((7 - november_utc.tm_wday) % 7);
    return (month > 3 && month < 11) ||
           (month == 3 && day >= second_sunday) ||
           (month == 11 && day < first_sunday);
}

[[nodiscard]] std::int64_t preopen_epoch(const std::string_view date) {
    std::tm preopen{};
    preopen.tm_year = std::stoi(std::string{date.substr(0, 4)}) - 1900;
    preopen.tm_mon = std::stoi(std::string{date.substr(5, 2)}) - 1;
    preopen.tm_mday = std::stoi(std::string{date.substr(8, 2)});
    preopen.tm_hour = is_us_daylight(date) ? 13 : 14;
    preopen.tm_min = 20;
    return static_cast<std::int64_t>(timegm(&preopen));
}

[[nodiscard]] std::string format_utc_timestamp(const std::int64_t epoch_seconds) {
    const auto timestamp = static_cast<std::time_t>(epoch_seconds);
    std::tm utc{};
    if (gmtime_r(&timestamp, &utc) == nullptr) throw std::runtime_error{"Invalid repaired timestamp"};
    std::array<char, 21> buffer{};
    if (std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d %H:%M:%SZ", &utc) == 0) {
        throw std::runtime_error{"Could not format repaired timestamp"};
    }
    return buffer.data();
}

class TradingCalendar final {
public:
    static TradingCalendar from_csv(const std::filesystem::path& path) {
        std::ifstream input{path};
        if (!input) throw std::runtime_error{"Could not open market calendar: " + path.string()};
        std::string line;
        if (!std::getline(input, line)) throw std::runtime_error{"Market calendar is empty"};
        TradingCalendar result;
        while (std::getline(input, line)) {
            if (line.empty()) continue;
            const auto fields = split_csv_line(line);
            if (fields.size() < 2) throw std::runtime_error{"Malformed market calendar row"};
            const auto date = date_from_epoch(std::stoll(fields[1]));
            if (result.dates_.empty() || result.dates_.back() != date) result.dates_.push_back(date);
        }
        if (result.dates_.size() < 100) throw std::runtime_error{"Market calendar has too few sessions"};
        return result;
    }

    // FNSPID's released preprocessing labels timestamps UTC, but its documented
    // timezone conversion is not independently trustworthy.  Treat every source
    // clock value as unverified and delay it to the first exchange session after
    // the source calendar date.  This is conservative and prevents same-day
    // publication leakage until a source-specific timestamp can be verified.
    [[nodiscard]] std::string session_for_unverified(
        const std::string_view source_date,
        bool& shifted
    ) const {
        const auto found = std::ranges::upper_bound(dates_, source_date);
        if (found == dates_.end()) throw std::runtime_error{"Publication is after the market calendar"};
        shifted = true;
        return *found;
    }

    [[nodiscard]] std::string session_for_verified_preopen(
        const std::string_view source_date,
        const std::int64_t published_epoch,
        bool& shifted
    ) const {
        auto found = std::ranges::lower_bound(dates_, source_date);
        while (found != dates_.end()) {
            if (published_epoch <= preopen_epoch(*found)) {
                shifted = *found != source_date;
                return *found;
            }
            ++found;
        }
        throw std::runtime_error{"Publication is after the market calendar"};
    }

    [[nodiscard]] const std::string& first_date() const { return dates_.front(); }
    [[nodiscard]] const std::string& last_date() const { return dates_.back(); }

private:
    std::vector<std::string> dates_;
};

struct TimestampAssignment final {
    std::string session_date;
    std::string published_at_utc;
    std::string quality;
    bool shifted{};
};

[[nodiscard]] TimestampAssignment assign_timestamp(
    const TradingCalendar& calendar,
    const std::string& raw_value,
    const std::string& source_date,
    const std::string_view policy
) {
    const auto trimmed = trim(raw_value);
    const bool has_clock = trimmed.size() >= 19 && trimmed[10] == ' ';
    const bool date_only = !has_clock || trimmed.substr(11, 8) == "00:00:00";
    if (policy != "fnspid-inverse-candidate" || date_only) {
        bool shifted = false;
        return TimestampAssignment{
            .session_date = calendar.session_for_unverified(source_date, shifted),
            .published_at_utc = normalize_utc_timestamp(trimmed),
            .quality = date_only ? "fnspid_date_only" : "fnspid_utc_unverified",
            .shifted = shifted,
        };
    }

    const auto raw_epoch = parse_utc_seconds(trimmed);
    // The released FNSPID preprocessing example subtracts the EST/EDT offset
    // instead of converting local time to UTC. Reverse that transform only in
    // this explicitly named candidate policy.
    const auto repaired_epoch = raw_epoch + (is_us_daylight(source_date) ? 8 : 10) * 3600;
    bool shifted = false;
    return TimestampAssignment{
        .session_date = calendar.session_for_verified_preopen(source_date, repaired_epoch, shifted),
        .published_at_utc = format_utc_timestamp(repaired_epoch),
        .quality = "fnspid_inverse_est_edt_candidate",
        .shifted = shifted,
    };
}

[[nodiscard]] bool is_sector(const std::string_view value) {
    return std::ranges::find(kSectors, value) != kSectors.end();
}

class SectorMembership final {
public:
    static SectorMembership from_csv(const std::filesystem::path& path) {
        std::ifstream input{path};
        if (!input) throw std::runtime_error{"Could not open sector holdings: " + path.string()};
        std::string line;
        if (!std::getline(input, line)) throw std::runtime_error{"Sector holdings are empty"};
        const auto header = split_csv_line(line);
        const std::vector<std::string> expected{
            "sector", "symbol", "effective_from", "available_from", "effective_to", "weight", "source"};
        if (header.size() < expected.size() || !std::ranges::equal(expected, header | std::views::take(expected.size()))) {
            throw std::runtime_error{
                "Sector holdings must start with sector,symbol,effective_from,available_from,effective_to,weight,source"};
        }

        SectorMembership result;
        while (std::getline(input, line)) {
            if (trim(line).empty()) continue;
            const auto fields = split_csv_line(line);
            if (fields.size() < 7) throw std::runtime_error{"Malformed sector holdings row"};
            const auto& sector = fields[0];
            const auto& symbol = fields[1];
            const auto& effective_from = fields[2];
            const auto& available_from = fields[3];
            const auto& effective_to = fields[4];
            if (!is_sector(sector) || symbol.empty() || effective_from.size() != 10 || available_from.size() != 10) {
                throw std::runtime_error{"Invalid sector holdings identity"};
            }
            if (effective_to != kSentinelEffectiveTo) {
                throw std::runtime_error{"Sector holdings effective_to must be the sentinel"};
            }
            try {
                const auto weight = std::stod(fields[5]);
                if (!(weight >= 0.0)) throw std::runtime_error{"negative weight"};
            } catch (const std::exception&) {
                throw std::runtime_error{"Invalid sector holdings weight"};
            }
            // A filing is treated as available only after its SEC filing date.
            // lower_bound(date) in held_sectors therefore excludes same-day
            // articles and avoids using a quarter-end snapshot before it was
            // public.
            result.snapshots_[available_from][sector].insert(symbol);
        }
        if (result.snapshots_.empty()) throw std::runtime_error{"Sector holdings have no snapshots"};
        for (const auto& sector : kSectors) {
            if (!result.has_sector(sector)) {
                throw std::runtime_error{"Sector holdings are missing configured sector " + std::string{sector}};
            }
        }
        return result;
    }

    [[nodiscard]] std::vector<std::string> held_sectors(
        const std::string_view symbol,
        const std::string_view date
    ) const {
        const auto snapshot = snapshots_.lower_bound(std::string{date});
        if (snapshot == snapshots_.begin()) return {};
        const auto& by_sector = std::prev(snapshot)->second;
        std::vector<std::string> result;
        for (const auto sector : kSectors) {
            const auto found_sector = by_sector.find(std::string{sector});
            if (found_sector != by_sector.end() && found_sector->second.contains(std::string{symbol})) {
                result.emplace_back(sector);
            }
        }
        return result;
    }

    [[nodiscard]] std::size_t snapshot_count() const { return snapshots_.size(); }
    [[nodiscard]] const std::string& first_snapshot_date() const { return snapshots_.begin()->first; }
    [[nodiscard]] const std::string& last_snapshot_date() const { return snapshots_.rbegin()->first; }

    [[nodiscard]] bool is_extrapolated_forward(
        const std::string_view date,
        const std::string_view sector
    ) const {
        const auto snapshot = snapshots_.find(std::string{last_snapshot_date()});
        return date > last_snapshot_date() && snapshot->second.contains(std::string{sector});
    }

private:
    [[nodiscard]] bool has_sector(const std::string_view sector) const {
        return std::ranges::any_of(snapshots_, [sector](const auto& item) {
            return item.second.contains(std::string{sector});
        });
    }

    std::map<std::string, std::map<std::string, std::unordered_set<std::string>>> snapshots_;
};

[[nodiscard]] Options parse_options(const int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument{argv[index]};
        const bool value_free_option = argument == "--help" || argument == "--verify-existing-output";
        if (index + 1 >= argc && !value_free_option) {
            throw std::invalid_argument{"Missing value after " + std::string{argument}};
        }
        if (argument == "--verify-existing-output") options.verify_existing_output = true;
        else if (argument == "--input") options.input = argv[++index];
        else if (argument == "--holdings") options.holdings = argv[++index];
        else if (argument == "--market-calendar") options.market_calendar = argv[++index];
        else if (argument == "--output") options.output = argv[++index];
        else if (argument == "--manifest") options.manifest = argv[++index];
        else if (argument == "--minimum-free-space-mib") {
            const std::string value{argv[++index]};
            std::size_t parsed_length = 0;
            if (value.empty() || value.front() == '-') {
                throw std::invalid_argument{"--minimum-free-space-mib must be a nonnegative integer"};
            }
            const auto parsed_value = std::stoull(value, &parsed_length);
            if (parsed_length != value.size() || parsed_value > kMaximumFreeSpaceMib) {
                throw std::invalid_argument{"--minimum-free-space-mib is invalid or too large"};
            }
            options.minimum_free_space_mib = parsed_value;
        } else if (argument == "--timestamp-policy") options.timestamp_policy = argv[++index];
        else if (argument == "--from") options.from = argv[++index];
        else if (argument == "--to") options.to = argv[++index];
        else if (argument == "--help") {
            std::cout << "Usage: arrakis-import-fnspid-sectors --input <csv> --holdings <csv> [options]\n"
                      << "  --output <csv>       Normalized sector output\n"
                      << "  --verify-existing-output  Hash the deterministic CSV stream and compare it to --output without writing it\n"
                      << "  --minimum-free-space-mib  Required free space after writing (default 512 MiB)\n"
                      << "  --manifest <json>    Import accounting manifest\n"
                      << "  --market-calendar <csv>  Exchange-session calendar (default data/history/SPY.csv)\n"
                      << "  --timestamp-policy <name> conservative (default) or fnspid-inverse-candidate\n"
                      << "  --from <YYYY-MM-DD>  Inclusive date (default 2019-01-01)\n"
                      << "  --to <YYYY-MM-DD>    Inclusive date (default 2023-12-31)\n";
            std::exit(0);
        } else {
            throw std::invalid_argument{"Unknown option: " + std::string{argument}};
        }
    }
    if (options.input.empty() || options.holdings.empty()) {
        throw std::invalid_argument{"--input and --holdings are required"};
    }
    if (options.timestamp_policy != "conservative" &&
        options.timestamp_policy != "fnspid-inverse-candidate") {
        throw std::invalid_argument{"Unsupported timestamp policy: " + options.timestamp_policy};
    }
    return options;
}

}  // namespace

int main(const int argc, char** argv) {
    try {
        const auto options = parse_options(argc, argv);
        const auto holdings = SectorMembership::from_csv(options.holdings);
        const auto calendar = TradingCalendar::from_csv(options.market_calendar);
        std::ifstream source{options.input, std::ios::binary};
        if (!source) throw std::runtime_error{"Could not open FNSPID CSV: " + options.input.string()};
        HashingInputBuffer input_buffer{source.rdbuf()};
        std::istream input{&input_buffer};
        const auto header = read_record(input);
        const auto index_of = [&](const std::string& name) -> std::size_t {
            const auto found = std::ranges::find(header, name);
            if (found == header.end()) throw std::runtime_error{"FNSPID is missing column: " + name};
            return static_cast<std::size_t>(std::distance(header.begin(), found));
        };
        const auto date_index = std::ranges::find(header, "Date string") != header.end()
                                    ? static_cast<std::size_t>(std::distance(
                                          header.begin(), std::ranges::find(header, "Date string")))
                                    : index_of("Date");
        const auto title_index = index_of("Article_title");
        const auto symbol_index = index_of("Stock_symbol");
        const auto url_index = index_of("Url");
        const auto publisher_index = index_of("Publisher");
        const auto summary_index = std::ranges::find(header, "Article") == header.end()
                                       ? title_index
                                       : static_cast<std::size_t>(std::distance(
                                             header.begin(), std::ranges::find(header, "Article")));

        std::filesystem::create_directories(options.manifest.parent_path());
        if (options.verify_existing_output) {
            if (!std::filesystem::is_regular_file(options.output)) {
                throw std::runtime_error{"--verify-existing-output requires an existing regular CSV: " +
                                         options.output.string()};
            }
        }
        auto output_hash_buffer = std::make_unique<HashingOutputBuffer>();
        auto output_hash_stream = std::make_unique<std::ostream>(output_hash_buffer.get());
        std::size_t rows = 0;
        std::size_t skipped = 0;
        std::size_t duplicates = 0;
        std::size_t missing_timestamp = 0;
        std::size_t extrapolated = 0;
        std::size_t session_shifted = 0;
        std::unordered_map<std::string, NormalizedRow> canonical_rows;
        std::map<std::string, std::size_t> written_by_sector;
        for (auto row = read_record(input); !row.empty(); row = read_record(input)) {
            ++rows;
            if (row.size() <= std::max({date_index, title_index, symbol_index, url_index, publisher_index, summary_index})) {
                ++skipped;
                continue;
            }
            const auto raw_date = trim(row[date_index]);
            if (raw_date.size() < 10) {
                ++missing_timestamp;
                continue;
            }
            const auto source_date = date_part(raw_date);
            const auto timestamp = assign_timestamp(
                calendar, raw_date, source_date, options.timestamp_policy
            );
            const auto& date = timestamp.session_date;
            if (date < options.from || date > options.to) continue;
            if (timestamp.shifted) ++session_shifted;
            const auto symbol = trim(row[symbol_index]);
            const auto title = trim(row[title_index]);
            const auto sectors = holdings.held_sectors(symbol, source_date);
            if (symbol.empty() || title.empty() || sectors.empty()) {
                ++skipped;
                continue;
            }
            const auto summary = trim(row[summary_index]);
            const auto content = lower(title + " " + summary);
            const auto content_hash = sha256(content);
            for (const auto& sector : sectors) {
                const auto dedup_key = sector + "|" + content_hash;
                const auto extrapolated_row = holdings.is_extrapolated_forward(source_date, sector);
                NormalizedRow candidate{
                    .article_id = sha256(sector + "|" + symbol + "|" + date + "|" + content_hash),
                    .published_at_raw = raw_date,
                    .published_at_utc = timestamp.published_at_utc,
                    .source_calendar_date = source_date,
                    .trading_date = date,
                    .sector = sector,
                    .symbol = symbol,
                    .title = title,
                    .summary = summary,
                    .url = trim(row[url_index]),
                    .publisher = trim(row[publisher_index]),
                    .content_hash = content_hash,
                    .timestamp_quality = timestamp.quality,
                    .extrapolated = extrapolated_row,
                };
                const auto found = canonical_rows.find(dedup_key);
                if (found == canonical_rows.end()) {
                    canonical_rows.emplace(dedup_key, std::move(candidate));
                } else {
                    ++duplicates;
                    const auto& current = found->second;
                    const auto candidate_key = std::tie(candidate.trading_date, candidate.source_calendar_date,
                                                         candidate.article_id);
                    const auto current_key = std::tie(current.trading_date, current.source_calendar_date,
                                                       current.article_id);
                    if (candidate_key < current_key) found->second = std::move(candidate);
                }
            }
        }

        std::vector<NormalizedRow> normalized_rows;
        normalized_rows.reserve(canonical_rows.size());
        for (auto& [key, row] : canonical_rows) {
            static_cast<void>(key);
            normalized_rows.push_back(std::move(row));
        }
        std::ranges::sort(normalized_rows, [](const auto& left, const auto& right) {
            return std::tie(left.trading_date, left.sector, left.article_id) <
                   std::tie(right.trading_date, right.sector, right.article_id);
        });
        std::map<std::string, std::size_t> timestamp_quality_counts;
        for (const auto& row : normalized_rows) {
            ++timestamp_quality_counts[row.timestamp_quality];
            ++written_by_sector[row.sector];
            if (row.extrapolated) ++extrapolated;
        }
        write_normalized_csv(*output_hash_stream, normalized_rows);
        output_hash_stream->flush();
        if (!*output_hash_stream) throw std::runtime_error{"Could not hash normalized FNSPID output"};
        const auto normalized_output_bytes = output_hash_buffer->bytes_written();
        const auto normalized_output_sha256 = output_hash_buffer->finalize();
        const auto written = normalized_rows.size();
        if (input.bad()) throw std::runtime_error{"I/O error while reading FNSPID CSV"};
        const auto input_sha256 = input_buffer.finalize();
        const auto input_bytes = input_buffer.bytes_read();
        if (options.verify_existing_output) {
            const auto existing_bytes = std::filesystem::file_size(options.output);
            if (normalized_output_bytes != existing_bytes) {
                std::ostringstream message;
                message << "Existing normalized FNSPID CSV byte count differs from deterministic import: expected "
                        << normalized_output_bytes << " bytes, found " << existing_bytes;
                throw std::runtime_error{message.str()};
            }
            const auto existing_sha256 = sha256_file(options.output);
            if (normalized_output_sha256 != existing_sha256) {
                throw std::runtime_error{"Existing normalized FNSPID CSV checksum differs from deterministic import"};
            }
        } else {
            const auto output_directory = options.output.has_parent_path()
                                              ? options.output.parent_path()
                                              : std::filesystem::current_path();
            std::filesystem::create_directories(output_directory);
            const auto available_bytes = std::filesystem::space(output_directory).available;
            const auto minimum_free_bytes = options.minimum_free_space_mib * kBytesPerMiB;
            const auto required_free_bytes = normalized_output_bytes >
                                                      std::numeric_limits<std::uint64_t>::max() - minimum_free_bytes
                                                  ? std::numeric_limits<std::uint64_t>::max()
                                                  : normalized_output_bytes + minimum_free_bytes;
            if (available_bytes < required_free_bytes) {
                std::ostringstream message;
                message << "Insufficient free disk space for normalized FNSPID output: need "
                        << normalized_output_bytes << " output bytes plus " << minimum_free_bytes
                        << " bytes of reserve, have " << available_bytes;
                throw std::runtime_error{message.str()};
            }

            auto staged_output = options.output;
            staged_output += ".partial";
            if (std::filesystem::exists(staged_output) || std::filesystem::is_symlink(staged_output)) {
                throw std::runtime_error{"Refusing to overwrite existing staged output: " + staged_output.string()};
            }
            try {
                {
                    std::ofstream output_file{staged_output, std::ios::binary | std::ios::out};
                    if (!output_file) throw std::runtime_error{"Could not create staged normalized FNSPID output"};
                    write_normalized_csv(output_file, normalized_rows);
                    output_file.flush();
                    if (!output_file) throw std::runtime_error{"Could not flush staged normalized FNSPID output"};
                    output_file.close();
                    if (output_file.fail()) throw std::runtime_error{"Could not close staged normalized FNSPID output"};
                }
                if (std::filesystem::file_size(staged_output) != normalized_output_bytes ||
                    sha256_file(staged_output) != normalized_output_sha256) {
                    throw std::runtime_error{"Staged normalized FNSPID output differs from its preflight checksum"};
                }
                std::filesystem::rename(staged_output, options.output);
            } catch (...) {
                std::error_code ignored;
                std::filesystem::remove(staged_output, ignored);
                throw;
            }
        }
        std::ofstream manifest{options.manifest};
        if (!manifest) throw std::runtime_error{"Could not write sector FNSPID manifest"};
        manifest << "{\n  \"source\": \"FNSPID\",\n"
                 << "  \"input\": \"" << options.input.string() << "\",\n"
                 << "  \"input_bytes\": " << input_bytes << ",\n"
                 << "  \"input_sha256\": \"" << input_sha256 << "\",\n"
                 << "  \"normalized_output_path\": \"" << options.output.string() << "\",\n"
                 << "  \"normalized_output_bytes\": " << normalized_output_bytes << ",\n"
                 << "  \"normalized_output_sha256\": \"" << normalized_output_sha256 << "\",\n"
                 << "  \"declared_dataset_license\": \"CC-BY-NC-4.0 (upstream dataset card and repository LICENSE)\",\n"
                 << "  \"license_scope_status\": \"third-party article rights and conflicting upstream reuse notices are not independently verified\",\n"
                 << "  \"date_from\": \"" << options.from << "\",\n"
                 << "  \"date_to\": \"" << options.to << "\",\n"
                 << "  \"rows_read\": " << rows << ",\n"
                 << "  \"rows_written\": " << written << ",\n"
                 << "  \"rows_skipped\": " << skipped << ",\n"
                 << "  \"missing_timestamps\": " << missing_timestamp << ",\n"
                 << "  \"session_shifted_rows\": " << session_shifted << ",\n"
                 << "  \"timestamp_quality_counts\": {";
        std::size_t quality_index = 0;
        for (const auto& [quality, count] : timestamp_quality_counts) {
            manifest << "\"" << quality << "\": " << count
                     << (++quality_index == timestamp_quality_counts.size() ? "},\n" : ", ");
        }
        manifest
                 << "  \"market_calendar\": \"" << options.market_calendar.string() << "\",\n"
                 << "  \"market_calendar_first_session\": \"" << calendar.first_date() << "\",\n"
                 << "  \"market_calendar_last_session\": \"" << calendar.last_date() << "\",\n"
                 << "  \"duplicates\": " << duplicates << ",\n"
                 << "  \"holdings_fallback_used\": false,\n"
                 << "  \"holdings_snapshots\": " << holdings.snapshot_count() << ",\n"
                 << "  \"holdings_first_snapshot\": \"" << holdings.first_snapshot_date() << "\",\n"
                 << "  \"holdings_last_snapshot\": \"" << holdings.last_snapshot_date() << "\",\n"
                 << "  \"rows_after_last_snapshot\": " << extrapolated << ",\n"
                 << "  \"timestamp_policy\": \"" << options.timestamp_policy << "\",\n"
                 << "  \"session_assignment_policy\": \""
                 << (options.timestamp_policy == "conservative"
                         ? "unverified FNSPID rows use the first SPY session strictly after source_calendar_date"
                         : "non-midnight FNSPID rows use the inverse EST/EDT candidate transform and first session at or after the 09:20 ET pre-open cutoff; date-only rows remain conservatively delayed")
                 << "\",\n"
                 << "  \"deduplication_policy\": \"one canonical row per sector and content_hash; earliest assigned trading session wins, then source date and article id\",\n"
                 << "  \"holdings_interval_policy\": \"snapshot k is usable only for articles strictly after its SEC filing available_from date; same-day articles are excluded; membership before the first available_from is empty; the final snapshot is carried forward\",\n"
                 << "  \"rows_by_sector\": {\n";
        std::size_t index = 0;
        for (const auto& sector : kSectors) {
            const auto found = written_by_sector.find(std::string{sector});
            manifest << "    \"" << sector << "\": " << (found == written_by_sector.end() ? 0 : found->second)
                     << (++index == kSectors.size() ? "\n" : ",\n");
        }
        manifest << "  }\n}\n";
        std::cout << (options.verify_existing_output ? "PASS: existing normalized FNSPID CSV verified against "
                                                     : "Sector FNSPID import complete: ")
                  << (options.verify_existing_output ? options.input.string() + "; " : "")
                  << written << " rows written, " << skipped
                  << " skipped, " << duplicates << " duplicates\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Sector FNSPID import failed: " << error.what() << '\n';
        return 1;
    }
}
