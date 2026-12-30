#include "arrakis/news/aggregation.hpp"
#include "arrakis/news/finbert.hpp"
#include "arrakis/news/feature_schema.hpp"
#include "arrakis/news/market_features.hpp"

#include <boost/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct Bar final {
    double close{};
    double volume{};
};

struct ArticleRow final {
    std::string date;
    std::string published_at;
    std::string timestamp_quality;
    std::string text;
    std::string content_hash;
    std::string sector;
    std::string symbol;
    double holding_weight{};
};

[[nodiscard]] std::vector<std::string> read_record(std::istream& input);

struct HoldingsSnapshot final {
    std::string effective_from;
    std::map<std::string, double> weights_by_symbol;
};

class SectorMembershipHistory final {
  public:
    static SectorMembershipHistory from_csv(const std::filesystem::path& path) {
        std::ifstream input{path};
        if (!input) throw std::runtime_error{"Could not open sector holdings history: " + path.string()};
        const auto header = read_record(input);
        const auto column = [&](const std::string_view name) {
            const auto found = std::ranges::find(header, name);
            if (found == header.end()) throw std::runtime_error{"Sector holdings missing column: " + std::string{name}};
            return static_cast<std::size_t>(std::distance(header.begin(), found));
        };
        const auto sector_i = column("sector");
        const auto symbol_i = column("symbol");
        const auto effective_i = column("effective_from");
        const auto available_i = column("available_from");
        const auto effective_to_i = column("effective_to");
        const auto weight_i = column("weight");

        SectorMembershipHistory history;
        for (auto fields = read_record(input); !fields.empty(); fields = read_record(input)) {
            const auto required = std::max({sector_i, symbol_i, effective_i, available_i, effective_to_i, weight_i});
            if (fields.size() <= required) throw std::runtime_error{"Malformed sector holdings history row"};
            const auto& sector = fields[sector_i];
            const auto& symbol = fields[symbol_i];
            const auto& effective_from = fields[effective_i];
            const auto& available_from = fields[available_i];
            const auto& effective_to = fields[effective_to_i];
            if (sector != "XLK" || symbol.empty()) continue;
            if (!valid_date(effective_from) || !valid_date(available_from) || !valid_date(effective_to)) {
                throw std::runtime_error{"Invalid SEC holdings date for " + symbol};
            }
            if (effective_to != "2099-12-31") {
                throw std::runtime_error{"SEC holdings effective_to must remain the documented sentinel"};
            }
            double weight = 0.0;
            try {
                weight = std::stod(fields[weight_i]);
            } catch (const std::exception&) {
                throw std::runtime_error{"Invalid SEC holdings weight for " + symbol};
            }
            if (!std::isfinite(weight) || weight < 0.0) {
                throw std::runtime_error{"Invalid SEC holdings weight for " + symbol};
            }
            auto& snapshot = history.snapshots_[available_from];
            if (snapshot.effective_from.empty()) snapshot.effective_from = effective_from;
            if (snapshot.effective_from != effective_from) {
                throw std::runtime_error{"Conflicting XLK report dates share SEC filing date " + available_from};
            }
            const auto [found, inserted] = snapshot.weights_by_symbol.emplace(symbol, weight);
            if (!inserted && found->second != weight) {
                throw std::runtime_error{"Conflicting XLK weights for " + symbol + " on " + available_from};
            }
        }
        if (history.snapshots_.empty()) throw std::runtime_error{"SEC sector holdings have no XLK snapshots"};
        history.path_ = path;
        return history;
    }

    [[nodiscard]] std::optional<double> weight_percent_on(
        const std::string_view symbol, const std::string_view date) const {
        auto snapshot = snapshots_.lower_bound(std::string{date});
        while (snapshot != snapshots_.begin()) {
            --snapshot;
            // A quarterly report is usable only after its SEC filing date and
            // not before the portfolio report date. The newest applicable
            // snapshot supersedes the complete prior constituent set.
            if (snapshot->second.effective_from > date) continue;
            const auto weight = snapshot->second.weights_by_symbol.find(std::string{symbol});
            if (weight == snapshot->second.weights_by_symbol.end()) return std::nullopt;
            return weight->second;
        }
        return std::nullopt;
    }

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    [[nodiscard]] const std::string& first_available_date() const { return snapshots_.begin()->first; }
    [[nodiscard]] const std::string& last_available_date() const { return snapshots_.rbegin()->first; }

  private:
    [[nodiscard]] static bool valid_date(const std::string_view date) {
        if (date.size() != 10 || date[4] != '-' || date[7] != '-') return false;
        for (std::size_t index = 0; index < date.size(); ++index) {
            if (index == 4 || index == 7) continue;
            if (date[index] < '0' || date[index] > '9') return false;
        }
        return true;
    }

    std::map<std::string, HoldingsSnapshot> snapshots_;
    std::filesystem::path path_;
};

constexpr std::size_t kPooledEmbeddingDimensions = 768;

struct SourceImportManifest final {
    std::filesystem::path path;
    std::string manifest_sha256;
    std::string input_sha256;
    std::uint64_t input_bytes{};
    std::string normalized_output_sha256;
    std::uint64_t normalized_output_bytes{};
    std::string declared_dataset_license;
    std::string license_scope_status;
    std::string timestamp_policy;
    std::map<std::string, std::uint64_t> timestamp_quality_counts;
};

[[nodiscard]] std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error{"Could not read file for SHA-256: " + path.string()};
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (context == nullptr || EVP_DigestInit_ex(context, EVP_sha256(), nullptr) != 1) {
        if (context != nullptr) EVP_MD_CTX_free(context);
        throw std::runtime_error{"Could not initialize SHA-256"};
    }
    std::array<char, 1024U * 1024U> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && EVP_DigestUpdate(context, buffer.data(), static_cast<std::size_t>(count)) != 1) {
            EVP_MD_CTX_free(context);
            throw std::runtime_error{"Could not update SHA-256"};
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_DigestFinal_ex(context, digest.data(), &digest_length) != 1) {
        EVP_MD_CTX_free(context);
        throw std::runtime_error{"Could not finalize SHA-256"};
    }
    EVP_MD_CTX_free(context);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

[[nodiscard]] SourceImportManifest load_source_import_manifest(
    const std::filesystem::path& manifest_path,
    const std::filesystem::path& normalized_news_path
) {
    std::ifstream input{manifest_path, std::ios::binary};
    if (!input) throw std::runtime_error{"Could not open FNSPID source manifest: " + manifest_path.string()};
    std::ostringstream contents;
    contents << input.rdbuf();
    if (input.bad()) throw std::runtime_error{"I/O error reading FNSPID source manifest"};
    const auto text = contents.str();
    const auto parsed = boost::json::parse(text);
    if (!parsed.is_object()) throw std::runtime_error{"FNSPID source manifest must be a JSON object"};
    const auto& object = parsed.as_object();
    const auto string_field = [&](const std::string_view key) {
        const auto* value = object.if_contains(key);
        if (value == nullptr || !value->is_string()) {
            throw std::runtime_error{"FNSPID source manifest is missing string field: " + std::string{key}};
        }
        const auto& string = value->as_string();
        return std::string{string.c_str(), string.size()};
    };
    const auto integer_field = [&](const boost::json::value& value, const std::string_view key) {
        if (value.is_uint64()) return value.as_uint64();
        if (value.is_int64() && value.as_int64() >= 0) {
            return static_cast<std::uint64_t>(value.as_int64());
        }
        throw std::runtime_error{"FNSPID source manifest has an invalid nonnegative integer: " + std::string{key}};
    };
    const auto required_integer = [&](const std::string_view key) {
        const auto* value = object.if_contains(key);
        if (value == nullptr) throw std::runtime_error{"FNSPID source manifest is missing integer field: " + std::string{key}};
        return integer_field(*value, key);
    };
    const auto is_sha256 = [](const std::string& value) {
        return value.size() == 64 && std::ranges::all_of(value, [](const unsigned char character) {
            return std::isxdigit(character) != 0;
        });
    };

    if (string_field("source") != "FNSPID") {
        throw std::runtime_error{"Combined sector training requires an FNSPID source manifest"};
    }
    const auto input_sha256 = string_field("input_sha256");
    const auto input_bytes = required_integer("input_bytes");
    const auto normalized_output_sha256 = string_field("normalized_output_sha256");
    if (!is_sha256(input_sha256) || !is_sha256(normalized_output_sha256)) {
        throw std::runtime_error{"FNSPID source manifest contains an invalid SHA-256 digest"};
    }
    if (input_bytes == 0) throw std::runtime_error{"FNSPID source manifest records an empty raw input"};
    const auto normalized_output_bytes = required_integer("normalized_output_bytes");
    if (normalized_output_bytes != std::filesystem::file_size(normalized_news_path)) {
        throw std::runtime_error{"Normalized FNSPID byte count does not match the source manifest"};
    }
    if (normalized_output_sha256 != sha256_file(normalized_news_path)) {
        throw std::runtime_error{"Normalized FNSPID checksum does not match the source manifest"};
    }
    const auto timestamp_policy = string_field("timestamp_policy");
    if (timestamp_policy != "conservative" && timestamp_policy != "fnspid-inverse-candidate") {
        throw std::runtime_error{"FNSPID source manifest uses an unsupported timestamp policy"};
    }
    const auto* quality_value = object.if_contains("timestamp_quality_counts");
    if (quality_value == nullptr || !quality_value->is_object()) {
        throw std::runtime_error{"FNSPID source manifest is missing timestamp quality counts"};
    }
    std::map<std::string, std::uint64_t> timestamp_quality_counts;
    std::uint64_t quality_count_sum = 0;
    for (const auto& [quality, count] : quality_value->as_object()) {
        const auto label = std::string{quality.data(), quality.size()};
        if (label.empty()) throw std::runtime_error{"FNSPID timestamp quality label cannot be empty"};
        const auto count_value = integer_field(count, label);
        if (count_value > std::numeric_limits<std::uint64_t>::max() - quality_count_sum) {
            throw std::runtime_error{"FNSPID timestamp quality count overflow"};
        }
        quality_count_sum += count_value;
        timestamp_quality_counts.emplace(label, count_value);
    }
    if (timestamp_quality_counts.empty() || quality_count_sum != required_integer("rows_written")) {
        throw std::runtime_error{"FNSPID timestamp quality counts do not match normalized row count"};
    }
    const auto declared_dataset_license = string_field("declared_dataset_license");
    const auto license_scope_status = string_field("license_scope_status");
    if (declared_dataset_license.empty() || license_scope_status.empty()) {
        throw std::runtime_error{"FNSPID source manifest must record license and scope status"};
    }
    return SourceImportManifest{
        manifest_path,
        sha256_file(manifest_path),
        input_sha256,
        input_bytes,
        normalized_output_sha256,
        normalized_output_bytes,
        declared_dataset_license,
        license_scope_status,
        timestamp_policy,
        std::move(timestamp_quality_counts),
    };
}

[[nodiscard]] std::map<std::string, std::uint64_t> validate_normalized_news_quality(
    const std::filesystem::path& normalized_news_path,
    const SourceImportManifest& source_manifest
) {
    std::ifstream input{normalized_news_path};
    if (!input) throw std::runtime_error{"Could not open normalized FNSPID news: " + normalized_news_path.string()};
    const auto header = read_record(input);
    const auto column = [&](const std::string_view name) {
        const auto found = std::ranges::find(header, name);
        if (found == header.end()) {
            throw std::runtime_error{"Normalized FNSPID news is missing column: " + std::string{name}};
        }
        return static_cast<std::size_t>(std::distance(header.begin(), found));
    };
    const auto date_index = column("trading_date");
    const auto published_index = column("published_at_utc");
    const auto quality_index = column("timestamp_quality");
    const auto title_index = column("title");
    const auto summary_index = column("summary");
    const auto hash_index = column("content_hash");
    const auto sector_index = column("sector");
    const auto symbol_index = column("symbol");
    const auto required_width = std::max({date_index, published_index, quality_index, title_index,
                                          summary_index, hash_index, sector_index, symbol_index});
    std::map<std::string, std::uint64_t> observed_counts;
    for (auto fields = read_record(input); !fields.empty(); fields = read_record(input)) {
        if (fields.size() <= required_width || fields[quality_index].empty()) {
            throw std::runtime_error{"Normalized FNSPID news has a malformed row or missing timestamp_quality"};
        }
        auto& count = observed_counts[fields[quality_index]];
        if (count == std::numeric_limits<std::uint64_t>::max()) {
            throw std::runtime_error{"Normalized FNSPID timestamp quality count overflow"};
        }
        ++count;
    }
    if (input.bad()) throw std::runtime_error{"I/O error reading normalized FNSPID news"};
    if (observed_counts != source_manifest.timestamp_quality_counts) {
        throw std::runtime_error{"Normalized FNSPID timestamp quality counts do not match the source manifest"};
    }
    return observed_counts;
}

[[nodiscard]] std::string json_string(const std::string_view value) {
    return boost::json::serialize(boost::json::value{value});
}

[[nodiscard]] std::string sha256_text(const std::string_view value) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_Digest(value.data(), value.size(), digest.data(), &digest_length, EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error{"Could not hash feature schema"};
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

struct CachedFinbertOutput final {
    float positive_probability{};
    float neutral_probability{};
    float negative_probability{};
    float sentiment_score{};
    std::array<float, kPooledEmbeddingDimensions> pooled_embedding{};
};

[[nodiscard]] CachedFinbertOutput cache_value(
    const arrakis::news::FinbertOutput& output
) {
    if (output.pooled_embedding.size() != kPooledEmbeddingDimensions) {
        throw std::runtime_error{"FinBERT pooled embedding has the wrong dimension"};
    }
    CachedFinbertOutput value{
        .positive_probability = static_cast<float>(output.positive_probability),
        .neutral_probability = static_cast<float>(output.neutral_probability),
        .negative_probability = static_cast<float>(output.negative_probability),
        .sentiment_score = static_cast<float>(output.sentiment_score),
    };
    for (std::size_t index = 0; index < kPooledEmbeddingDimensions; ++index) {
        value.pooled_embedding[index] = static_cast<float>(output.pooled_embedding[index]);
    }
    return value;
}

[[nodiscard]] arrakis::news::FinbertOutput finbert_output(
    const CachedFinbertOutput& value
) {
    arrakis::news::FinbertOutput output;
    output.positive_probability = value.positive_probability;
    output.neutral_probability = value.neutral_probability;
    output.negative_probability = value.negative_probability;
    output.sentiment_score = value.sentiment_score;
    output.pooled_embedding.reserve(kPooledEmbeddingDimensions);
    for (const auto item : value.pooled_embedding) output.pooled_embedding.push_back(item);
    return output;
}

class FinbertCache final {
  public:
    explicit FinbertCache(const std::filesystem::path& directory) : directory_{directory} {
        if (directory_.empty()) return;
        std::filesystem::create_directories(directory_);
        const auto index_path = directory_ / "index.csv";
        const auto values_path = directory_ / "outputs.f32";
        if (std::filesystem::exists(index_path)) {
            std::ifstream index{index_path};
            if (!index) throw std::runtime_error{"Could not read FinBERT cache index"};
            std::string line;
            if (!std::getline(index, line) || line != "row,input_hash") {
                throw std::runtime_error{"FinBERT cache index schema is incompatible"};
            }
            while (std::getline(index, line)) {
                if (line.empty()) continue;
                const auto separator = line.find(',');
                if (separator == std::string::npos || separator == 0 || separator + 1 >= line.size()) {
                    throw std::runtime_error{"Malformed FinBERT cache index row"};
                }
                const auto row = static_cast<std::size_t>(std::stoull(line.substr(0, separator)));
                const auto hash = line.substr(separator + 1);
                if (row != values_.size() || !rows_.emplace(hash, row).second) {
                    throw std::runtime_error{"FinBERT cache index has duplicate or non-contiguous rows"};
                }
                values_.emplace_back();
            }
            const auto expected_bytes = values_.size() * sizeof(CachedFinbertOutput);
            if (!std::filesystem::exists(values_path) ||
                std::filesystem::file_size(values_path) < expected_bytes) {
                throw std::runtime_error{"FinBERT cache output matrix is missing or truncated"};
            }
            // A forced stop can leave a complete binary record after the last
            // flushed index row. Trim that orphan tail and resume safely.
            if (std::filesystem::file_size(values_path) > expected_bytes) {
                std::filesystem::resize_file(values_path, expected_bytes);
            }
            std::ifstream binary{values_path, std::ios::binary};
            if (!binary || (expected_bytes != 0 && !binary.read(
                reinterpret_cast<char*>(values_.data()), static_cast<std::streamsize>(expected_bytes)))) {
                throw std::runtime_error{"Could not read FinBERT cache output matrix"};
            }
        } else if (std::filesystem::exists(values_path)) {
            throw std::runtime_error{"FinBERT cache output matrix exists without an index"};
        }
        values_output_.open(values_path, std::ios::binary | std::ios::app);
        index_output_.open(index_path, std::ios::app);
        if (!values_output_ || !index_output_) throw std::runtime_error{"Could not open FinBERT cache outputs"};
        if (!std::filesystem::exists(index_path) || std::filesystem::file_size(index_path) == 0) {
            index_output_ << "row,input_hash\n";
            index_output_.flush();
        }
    }

    FinbertCache(const FinbertCache&) = delete;
    FinbertCache& operator=(const FinbertCache&) = delete;

    [[nodiscard]] bool enabled() const noexcept { return !directory_.empty(); }

    [[nodiscard]] std::optional<std::size_t> find(const std::string& input_hash) const {
        const auto found = rows_.find(input_hash);
        return found == rows_.end() ? std::nullopt : std::optional<std::size_t>{found->second};
    }

    [[nodiscard]] const CachedFinbertOutput& at(const std::size_t row) const {
        return values_.at(row);
    }

    std::size_t append(const std::string& input_hash, const CachedFinbertOutput& value) {
        if (!enabled()) throw std::logic_error{"Cannot append to a disabled FinBERT cache"};
        const auto row = values_.size();
        if (!rows_.emplace(input_hash, row).second) throw std::runtime_error{"Duplicate FinBERT cache input"};
        values_.push_back(value);
        values_output_.write(
            reinterpret_cast<const char*>(&values_.back()), static_cast<std::streamsize>(sizeof(value))
        );
        index_output_ << row << ',' << input_hash << '\n';
        values_output_.flush();
        index_output_.flush();
        if (!values_output_ || !index_output_) throw std::runtime_error{"Could not append FinBERT cache"};
        return row;
    }

  private:
    std::filesystem::path directory_;
    std::unordered_map<std::string, std::size_t> rows_;
    std::vector<CachedFinbertOutput> values_;
    std::ofstream values_output_;
    std::ofstream index_output_;
};

// The all-sector cache is written by arrakis-build-sector-finbert-embedding-cache.
// It keeps the 768-d pooled representation and the four sentiment values in
// separate, append-only matrices so one inference pass can serve every ETF.
class SectorFinbertCache final {
  public:
    explicit SectorFinbertCache(const std::filesystem::path& directory) {
        const auto index_path = directory / "index.csv";
        const auto embeddings_path = directory / "embeddings.f32";
        const auto sentiment_path = directory / "sentiment.f32";
        std::ifstream index_file{index_path};
        if (!index_file) throw std::runtime_error{"Could not read sector FinBERT cache index"};
        std::string line;
        if (!std::getline(index_file, line) || line != "row,input_hash") {
            throw std::runtime_error{"Sector FinBERT cache index schema is incompatible"};
        }
        std::vector<std::string> hashes;
        while (std::getline(index_file, line)) {
            if (line.empty()) continue;
            const auto separator = line.find(',');
            if (separator == std::string::npos || separator == 0 || separator + 1 >= line.size()) {
                throw std::runtime_error{"Malformed sector FinBERT cache index row"};
            }
            const auto row = static_cast<std::size_t>(std::stoull(line.substr(0, separator)));
            if (row != hashes.size()) throw std::runtime_error{"Sector FinBERT cache rows are not contiguous"};
            hashes.push_back(line.substr(separator + 1));
        }
        const auto expected_embeddings = hashes.size() * kPooledEmbeddingDimensions * sizeof(float);
        const auto expected_sentiment = hashes.size() * 4U * sizeof(float);
        if (!std::filesystem::exists(embeddings_path) || !std::filesystem::exists(sentiment_path) ||
            std::filesystem::file_size(embeddings_path) < expected_embeddings ||
            std::filesystem::file_size(sentiment_path) < expected_sentiment) {
            throw std::runtime_error{"Sector FinBERT cache matrices are missing or truncated"};
        }
        std::ifstream embeddings{embeddings_path, std::ios::binary};
        std::ifstream sentiment{sentiment_path, std::ios::binary};
        std::vector<float> embedding_values(hashes.size() * kPooledEmbeddingDimensions);
        std::vector<float> sentiment_values(hashes.size() * 4U);
        if (!embedding_values.empty() && !embeddings.read(
                reinterpret_cast<char*>(embedding_values.data()),
                static_cast<std::streamsize>(expected_embeddings))) {
            throw std::runtime_error{"Could not read sector FinBERT embeddings"};
        }
        if (!sentiment_values.empty() && !sentiment.read(
                reinterpret_cast<char*>(sentiment_values.data()),
                static_cast<std::streamsize>(expected_sentiment))) {
            throw std::runtime_error{"Could not read sector FinBERT sentiment values"};
        }
        values_.reserve(hashes.size());
        for (std::size_t row = 0; row < hashes.size(); ++row) {
            CachedFinbertOutput value;
            value.positive_probability = sentiment_values[row * 4U];
            value.negative_probability = sentiment_values[row * 4U + 1U];
            value.neutral_probability = sentiment_values[row * 4U + 2U];
            value.sentiment_score = sentiment_values[row * 4U + 3U];
            for (std::size_t index = 0; index < kPooledEmbeddingDimensions; ++index) {
                value.pooled_embedding[index] = embedding_values[row * kPooledEmbeddingDimensions + index];
            }
            rows_.emplace(hashes[row], row);
            values_.push_back(value);
        }
    }

    [[nodiscard]] std::optional<std::size_t> find(const std::string& input_hash) const {
        const auto found = rows_.find(input_hash);
        return found == rows_.end() ? std::nullopt : std::optional<std::size_t>{found->second};
    }

    [[nodiscard]] const CachedFinbertOutput& at(const std::size_t row) const { return values_.at(row); }

  private:
    std::unordered_map<std::string, std::size_t> rows_;
    std::vector<CachedFinbertOutput> values_;
};

[[nodiscard]] std::size_t configured_inference_batch_size() {
    constexpr std::size_t default_batch_size = 64;
    const auto* value = std::getenv("ARRAKIS_FINBERT_INFERENCE_BATCH_SIZE");
    if (value == nullptr || *value == '\0') return default_batch_size;
    const auto parsed = static_cast<std::size_t>(std::stoull(value));
    if (parsed == 0 || parsed > 1024) {
        throw std::invalid_argument{
            "ARRAKIS_FINBERT_INFERENCE_BATCH_SIZE must be in [1,1024]"
        };
    }
    return parsed;
}

[[nodiscard]] std::vector<std::string> split_csv(const std::string& line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (line[i] == ',' && !quoted) {
            fields.push_back(field);
            field.clear();
        } else {
            field.push_back(line[i]);
        }
    }
    if (quoted) throw std::runtime_error{"Unterminated CSV quote in normalized news"};
    fields.push_back(field);
    return fields;
}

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
    if (quoted) throw std::runtime_error{"Normalized news ended inside a quoted field"};
    if (!field.empty() || !fields.empty()) fields.push_back(field);
    return fields;
}

[[nodiscard]] std::int64_t parse_utc_ms(const std::string& value) {
    if (value.size() < 19) throw std::invalid_argument{"Invalid UTC timestamp: " + value};
    std::tm parsed{};
    std::istringstream input{value.substr(0, 19)};
    input >> std::get_time(&parsed, "%Y-%m-%d %H:%M:%S");
    if (input.fail()) throw std::invalid_argument{"Invalid UTC timestamp: " + value};
    return static_cast<std::int64_t>(timegm(&parsed)) * 1000;
}

[[nodiscard]] std::int64_t preopen_cutoff_ms(const std::string& date) {
    // 09:20 ET is 13:20 UTC during daylight time and 14:20 UTC otherwise.
    const auto year = std::stoi(date.substr(0, 4));
    const auto month = std::stoi(date.substr(5, 2));
    const auto day = std::stoi(date.substr(8, 2));
    std::tm march{};
    march.tm_year = year - 1900;
    march.tm_mon = 2;
    march.tm_mday = 1;
    const auto march_epoch = timegm(&march);
    const auto march_weekday = gmtime(&march_epoch)->tm_wday;
    const auto second_sunday = 1 + ((7 - march_weekday) % 7) + 7;
    std::tm november{};
    november.tm_year = year - 1900;
    november.tm_mon = 10;
    november.tm_mday = 1;
    const auto november_epoch = timegm(&november);
    const auto november_weekday = gmtime(&november_epoch)->tm_wday;
    const auto first_sunday = 1 + ((7 - november_weekday) % 7);
    const bool daylight = (month > 3 && month < 11) ||
                          (month == 3 && day >= second_sunday) ||
                          (month == 11 && day < first_sunday);
    std::tm cutoff{};
    cutoff.tm_year = year - 1900;
    cutoff.tm_mon = month - 1;
    cutoff.tm_mday = day;
    cutoff.tm_hour = daylight ? 13 : 14;
    cutoff.tm_min = 20;
    return static_cast<std::int64_t>(timegm(&cutoff)) * 1000;
}

[[nodiscard]] std::map<std::string, std::map<std::string, Bar>> load_market(
    const std::filesystem::path& history_dir
) {
    std::map<std::string, std::map<std::string, Bar>> result;
    for (const auto& symbol : {"XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY", "SPY", "QQQ", "IWM", "TLT", "HYG", "GLD", "USO"}) {
        std::ifstream input{history_dir / (std::string{symbol} + ".csv")};
        if (!input) throw std::runtime_error{"Missing market history for " + std::string{symbol}};
        std::string line;
        std::getline(input, line);
        while (std::getline(input, line)) {
            const auto fields = split_csv(line);
            if (fields.size() < 7) continue;
            const auto timestamp = static_cast<std::int64_t>(std::stoll(fields[1]));
            std::tm utc{};
            const auto seconds = static_cast<time_t>(timestamp);
            gmtime_r(&seconds, &utc);
            char date[11]{};
            std::strftime(date, sizeof(date), "%Y-%m-%d", &utc);
            result[symbol][date] = Bar{std::stod(fields[5]), std::stod(fields[6])};
        }
    }
    return result;
}

[[nodiscard]] std::vector<arrakis::news::MarketDay> market_days(
    const std::map<std::string, Bar>& series) {
    std::vector<arrakis::news::MarketDay> output;
    output.reserve(series.size());
    for (const auto& [date, bar] : series) output.push_back({date, bar.close, bar.volume});
    return output;
}

[[nodiscard]] std::vector<ArticleRow> load_news(
    const std::filesystem::path& path,
    const std::string_view target_symbol,
    const std::string_view from_date,
    const std::string_view to_date,
    const SectorMembershipHistory& holdings_history,
    std::size_t& membership_eligible_articles,
    std::size_t& membership_rejected_articles,
    std::map<std::string, std::uint64_t>& eligible_timestamp_quality_counts) {
    std::ifstream input{path};
    if (!input) throw std::runtime_error{"Could not open normalized news: " + path.string()};
    const auto header = read_record(input);
    if (header.empty()) throw std::runtime_error{"Normalized news is empty"};
    const auto index = [&](const std::string& name) -> std::size_t {
        const auto found = std::ranges::find(header, name);
        if (found == header.end()) throw std::runtime_error{"News is missing column: " + name};
        return static_cast<std::size_t>(std::distance(header.begin(), found));
    };
    const auto date_i = index("trading_date");
    const auto published_i = index("published_at_utc");
    const auto quality_i = index("timestamp_quality");
    const auto title_i = index("title");
    const auto summary_i = index("summary");
    const auto content_hash_i = index("content_hash");
    const auto sector_i = index("sector");
    const auto symbol_i = index("symbol");
    std::vector<ArticleRow> rows;
    for (auto fields = read_record(input); !fields.empty(); fields = read_record(input)) {
        if (fields.size() <= std::max({date_i, published_i, quality_i, title_i, summary_i, content_hash_i, sector_i, symbol_i})) continue;
        if (fields[sector_i] != target_symbol || fields[date_i] < from_date || fields[date_i] > to_date) continue;
        const auto weight = holdings_history.weight_percent_on(fields[symbol_i], fields[date_i]);
        if (!weight.has_value()) {
            ++membership_rejected_articles;
            continue;
        }
        ++membership_eligible_articles;
        ++eligible_timestamp_quality_counts[fields[quality_i]];
        rows.push_back({
            fields[date_i], fields[published_i], fields[quality_i], fields[title_i] + " " + fields[summary_i],
            fields[content_hash_i], fields[sector_i], fields[symbol_i], *weight
        });
    }
    return rows;
}

void write_combined_manifest(
    const std::filesystem::path& output_path,
    const std::string& target_symbol,
    const std::filesystem::path& news_path,
    const std::filesystem::path& history_dir,
    const SectorMembershipHistory& holdings_history,
    const std::filesystem::path& model_path,
    const std::filesystem::path& vocab_path,
    const std::filesystem::path& cache_dir,
    const std::string& from_date,
    const std::string& to_date,
    const bool embedding_output_present,
    const std::size_t membership_eligible_articles,
    const std::size_t membership_rejected_articles,
    const SourceImportManifest& source_manifest,
    const std::map<std::string, std::uint64_t>& eligible_timestamp_quality_counts
) {
    auto manifest_path = output_path;
    manifest_path += ".manifest.json";
    std::ofstream output{manifest_path};
    if (!output) throw std::runtime_error{"Could not create feature manifest"};
    const auto names = arrakis::news::combined_feature_names();
    std::string feature_order;
    for (const auto& name : names) {
        feature_order += name;
        feature_order.push_back('\n');
    }
    const auto market_data_path = history_dir / (target_symbol + ".csv");
    const auto benchmark_data_path = history_dir / "SPY.csv";
    output << "{\n"
           << "  \"symbol\": \"" << target_symbol << "\",\n"
           << "  \"schema\": \""
           << arrakis::news::kCombinedFeatureSchemaHash << "\",\n"
           << "  \"feature_schema_sha256\": \"" << sha256_text(feature_order) << "\",\n"
           << "  \"news_schema\": \""
           << arrakis::news::kNewsFeatureSchemaHash << "\",\n"
           << "  \"dataset_path\": \"" << output_path.string() << "\",\n"
           << "  \"dataset_sha256\": \"" << sha256_file(output_path) << "\",\n"
           << "  \"normalized_news_path\": \"" << news_path.string() << "\",\n"
           << "  \"normalized_news_sha256\": \"" << sha256_file(news_path) << "\",\n"
           << "  \"source_import_manifest_path\": " << json_string(source_manifest.path.string()) << ",\n"
           << "  \"source_import_manifest_sha256\": \"" << source_manifest.manifest_sha256 << "\",\n"
           << "  \"raw_fnspid_input_bytes\": " << source_manifest.input_bytes << ",\n"
           << "  \"raw_fnspid_input_sha256\": \"" << source_manifest.input_sha256 << "\",\n"
           << "  \"source_normalized_news_sha256\": \"" << source_manifest.normalized_output_sha256 << "\",\n"
           << "  \"normalized_news_bytes\": " << source_manifest.normalized_output_bytes << ",\n"
           << "  \"source_timestamp_policy\": " << json_string(source_manifest.timestamp_policy) << ",\n"
           << "  \"source_declared_dataset_license\": " << json_string(source_manifest.declared_dataset_license) << ",\n"
           << "  \"source_license_scope_status\": " << json_string(source_manifest.license_scope_status) << ",\n"
           << "  \"source_timestamp_quality_counts\": {";
    std::size_t quality_index = 0;
    for (const auto& [quality, count] : source_manifest.timestamp_quality_counts) {
        output << (quality_index++ == 0 ? "" : ", ") << json_string(quality) << ": " << count;
    }
    output << "},\n"
           << "  \"eligible_target_timestamp_quality_counts\": {";
    quality_index = 0;
    for (const auto& [quality, count] : eligible_timestamp_quality_counts) {
        output << (quality_index++ == 0 ? "" : ", ") << json_string(quality) << ": " << count;
    }
    output << "},\n"
           << "  \"promotion_eligible\": false,\n"
           << "  \"holdings_history_path\": \"" << holdings_history.path().string() << "\",\n"
           << "  \"holdings_history_sha256\": \"" << sha256_file(holdings_history.path()) << "\",\n"
           << "  \"holdings_first_available_date\": \"" << holdings_history.first_available_date() << "\",\n"
           << "  \"holdings_last_available_date\": \"" << holdings_history.last_available_date() << "\",\n"
           << "  \"membership_policy\": \"latest XLK snapshot with SEC available_from strictly before article trading_date and effective_from no later than it; the complete snapshot supersedes previous constituents\",\n"
           << "  \"membership_eligible_articles\": " << membership_eligible_articles << ",\n"
           << "  \"membership_rejected_articles\": " << membership_rejected_articles << ",\n"
           << "  \"holding_weight_policy\": \"article sentiment weight is its SEC-filed XLK NAV weight divided by 100\",\n"
           << "  \"market_history_dir\": \"" << history_dir.string() << "\",\n"
           << "  \"target_market_data_path\": \"" << market_data_path.string() << "\",\n"
           << "  \"target_market_data_sha256\": \"" << sha256_file(market_data_path) << "\",\n"
           << "  \"benchmark_market_data_path\": \"" << benchmark_data_path.string() << "\",\n"
           << "  \"benchmark_market_data_sha256\": \"" << sha256_file(benchmark_data_path) << "\",\n"
           << "  \"finbert_model_path\": \"" << model_path.string() << "\",\n"
           << "  \"finbert_model_sha256\": \"" << sha256_file(model_path) << "\",\n"
           << "  \"tokenizer_path\": \"" << vocab_path.string() << "\",\n"
           << "  \"tokenizer_sha256\": \"" << sha256_file(vocab_path) << "\",\n"
           << "  \"finbert_cache_dir\": \"" << cache_dir.string() << "\",\n"
           << "  \"finbert_version\": \"finbert-v1\",\n"
           << "  \"tokenizer_version\": \"finbert-tokenizer-v1\",\n"
           << "  \"from_date\": \"" << from_date << "\",\n"
           << "  \"to_date\": \"" << to_date << "\",\n"
           << "  \"embedding_output_required\": true,\n"
           << "  \"embedding_output_present\": "
           << (embedding_output_present ? "true" : "false") << ",\n"
           << "  \"embedding_output_name\": "
           << (embedding_output_present ? "\"pooled_embedding\"" : "null") << ",\n"
           << "  \"embedding_dimension\": 768,\n"
           << "  \"aggregation_version\": \"" << arrakis::news::kFinbertDailyAggregationVersion << "\",\n"
           << "  \"daily_embedding_aggregation\": \"mean of the first 8 coordinates of each 768-dimensional pooled article embedding\",\n"
           << "  \"news_timestamp_quality\": \"Per-row source timestamp quality is preserved; FNSPID timestamps are not independently verified\",\n"
           << "  \"base_dataset_label_column\": \"target_next_close_up\",\n"
           << "  \"walk_forward_target\": \"forward_return_1d_open_to_close_up, computed by the trainer from the next session open and close\",\n"
           << "  \"prediction_alignment\": \"market features through close[t]; articles pass the next-session 09:20 ET cutoff and are shifted to the prior-session row before next-session open execution\",\n"
           << "  \"feature_names\": [";
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (index > 0) output << ", ";
        output << '"' << names[index] << '"';
    }
    output << "]\n}\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 4 || (argc - 4) % 2 != 0) throw std::invalid_argument{
            "Usage: arrakis-build-xlk-combined <normalized-news.csv> <history-dir> "
            "<output.csv> [--symbol ETF --from YYYY-MM-DD --to YYYY-MM-DD --cache-dir <dir> "
            "--holdings-history <csv> --source-manifest <json> --verify-source-only true|false]"};
        const auto news_path = std::filesystem::path{argv[1]};
        const auto history_dir = std::filesystem::path{argv[2]};
        const auto output_path = std::filesystem::path{argv[3]};
        std::string from_date{"2019-01-01"};
        std::string to_date{"2023-12-31"};
        std::string target_symbol{"XLK"};
        std::filesystem::path cache_dir;
        std::filesystem::path source_manifest_path;
        bool verify_source_only = false;
        std::filesystem::path holdings_path = std::getenv("ARRAKIS_SECTOR_HOLDINGS_HISTORY") == nullptr
            ? std::filesystem::path{"data/metadata/sector_holdings_history.csv"}
            : std::filesystem::path{std::getenv("ARRAKIS_SECTOR_HOLDINGS_HISTORY")};
        for (int index = 4; index < argc; index += 2) {
            const std::string_view option{argv[index]};
            const std::string value{argv[index + 1]};
            if (option == "--symbol") {
                target_symbol = value;
            } else if (option == "--from") {
                from_date = value;
            } else if (option == "--to") {
                to_date = value;
            } else if (option == "--cache-dir") {
                cache_dir = value;
            } else if (option == "--holdings-history") {
                holdings_path = value;
            } else if (option == "--source-manifest") {
                source_manifest_path = value;
            } else if (option == "--verify-source-only") {
                if (value != "true" && value != "false") {
                    throw std::invalid_argument{"--verify-source-only must be true or false"};
                }
                verify_source_only = value == "true";
            } else {
                throw std::invalid_argument{"Unknown option: " + std::string{option}};
            }
        }
        if (from_date.empty() || to_date.empty() || from_date > to_date) {
            throw std::invalid_argument{"Builder date range is invalid"};
        }
        static constexpr std::array<std::string_view, 11> sector_symbols{
            "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY"};
        if (std::ranges::find(sector_symbols, target_symbol) == sector_symbols.end()) {
            throw std::invalid_argument{"Unknown sector ETF: " + target_symbol};
        }
        if (source_manifest_path.empty()) {
            throw std::invalid_argument{"--source-manifest is required to bind normalized news to its importer output"};
        }
        const auto source_manifest = load_source_import_manifest(source_manifest_path, news_path);
        const auto verified_source_quality_counts = validate_normalized_news_quality(news_path, source_manifest);
        if (verify_source_only) {
            std::cout << "PASS: normalized news matches its FNSPID manifest ("
                      << source_manifest.normalized_output_bytes << " bytes, "
                      << verified_source_quality_counts.size() << " timestamp quality classes)\n";
            return 0;
        }
        const auto model_path = std::getenv("ARRAKIS_FINBERT_ONNX_PATH") == nullptr
                                    ? "models/finbert/model_with_pooled_embedding.onnx"
                                    : std::getenv("ARRAKIS_FINBERT_ONNX_PATH");
        const auto vocab_path = std::getenv("ARRAKIS_FINBERT_VOCAB_PATH") == nullptr
                                    ? "models/finbert/vocab.txt"
                                    : std::getenv("ARRAKIS_FINBERT_VOCAB_PATH");
        arrakis::news::FinbertSession finbert{model_path, vocab_path, "finbert-v1", "finbert-tokenizer-v1", 64};
        if (!finbert.ready()) throw std::runtime_error{"FinBERT session is not ready"};
        const auto holdings_history = SectorMembershipHistory::from_csv(holdings_path);
        const auto market = load_market(history_dir);
        const auto& target_history = market.at(target_symbol);
        std::vector<std::string> all_market_dates;
        all_market_dates.reserve(target_history.size());
        for (const auto& [date, unused] : target_history) {
            static_cast<void>(unused);
            all_market_dates.push_back(date);
        }
        std::map<std::string, std::string> prior_session_by_event;
        for (std::size_t index = 1; index < all_market_dates.size(); ++index) {
            prior_session_by_event.emplace(all_market_dates[index], all_market_dates[index - 1]);
        }
        std::size_t membership_eligible_articles = 0;
        std::size_t membership_rejected_articles = 0;
        std::map<std::string, std::uint64_t> eligible_timestamp_quality_counts;
        const auto loaded_articles = load_news(
            news_path, target_symbol, from_date, to_date, holdings_history,
            membership_eligible_articles, membership_rejected_articles, eligible_timestamp_quality_counts);
        std::vector<ArticleRow> articles;
        articles.reserve(loaded_articles.size());
        std::unordered_set<std::string> seen_content_hashes;
        seen_content_hashes.reserve(loaded_articles.size());
        for (const auto& article : loaded_articles) {
            // Apply the point-in-time publication cutoff before FinBERT inference.
            // This avoids spending CPU inference time on articles that cannot
            // legally contribute to any prediction-day feature vector.
            const auto published = parse_utc_ms(article.published_at);
            if (!prior_session_by_event.contains(article.date)) continue;
            const auto cutoff = preopen_cutoff_ms(article.date);
            if (published > cutoff) continue;
            const auto dedup_key = article.content_hash.empty()
                                       ? article.date + "|" + article.text
                                       : article.content_hash;
            if (!seen_content_hashes.insert(dedup_key).second) continue;
            articles.push_back(article);
        }
        std::map<std::string, std::vector<arrakis::news::EnrichedArticle>> enriched;
        const auto batch_size = configured_inference_batch_size();
        std::unique_ptr<FinbertCache> cache;
        std::unique_ptr<SectorFinbertCache> sector_cache;
        if (!cache_dir.empty() && std::filesystem::exists(cache_dir / "embeddings.f32")) {
            sector_cache = std::make_unique<SectorFinbertCache>(cache_dir);
        } else {
            cache = std::make_unique<FinbertCache>(cache_dir);
        }
        std::vector<std::string> unique_texts;
        std::vector<std::string> unique_hashes;
        std::vector<std::size_t> article_unique_indices;
        article_unique_indices.reserve(articles.size());
        std::unordered_map<std::string, std::size_t> unique_by_hash;
        unique_by_hash.reserve(articles.size());
        std::vector<CachedFinbertOutput> unique_outputs;
        std::vector<std::size_t> pending_unique_indices;
        for (const auto& article : articles) {
            const auto input_hash = finbert.token_input_hash(article.text);
            const auto found = unique_by_hash.find(input_hash);
            if (found != unique_by_hash.end()) {
                article_unique_indices.push_back(found->second);
                continue;
            }
            const auto unique_index = unique_texts.size();
            unique_by_hash.emplace(input_hash, unique_index);
            unique_texts.push_back(article.text);
            unique_hashes.push_back(input_hash);
            article_unique_indices.push_back(unique_index);
            unique_outputs.emplace_back();
            const auto cached = sector_cache != nullptr
                                    ? sector_cache->find(input_hash)
                                    : cache->find(input_hash);
            if (cached.has_value()) {
                unique_outputs.back() = sector_cache != nullptr
                                            ? sector_cache->at(*cached)
                                            : cache->at(*cached);
            } else {
                pending_unique_indices.push_back(unique_index);
            }
        }
        if (sector_cache != nullptr && !pending_unique_indices.empty()) {
            throw std::runtime_error{
                "Sector FinBERT cache is missing " + std::to_string(pending_unique_indices.size()) +
                " inputs (first hash " + unique_hashes[pending_unique_indices.front()] +
                "); rerun the all-sector cache builder"};
        }
        bool embedding_output_present = !articles.empty();
        for (std::size_t begin = 0; begin < pending_unique_indices.size(); begin += batch_size) {
            const auto end = std::min(pending_unique_indices.size(), begin + batch_size);
            std::vector<std::string> texts;
            texts.reserve(end - begin);
            for (std::size_t i = begin; i < end; ++i) {
                texts.push_back(unique_texts[pending_unique_indices[i]]);
            }
            const auto outputs = finbert.infer(texts);
            if (outputs.size() != end - begin) throw std::runtime_error{"FinBERT batch size mismatch"};
            for (std::size_t i = begin; i < end; ++i) {
                const auto unique_index = pending_unique_indices[i];
                if (outputs[i - begin].pooled_embedding.size() != kPooledEmbeddingDimensions) {
                    embedding_output_present = false;
                }
                unique_outputs[unique_index] = cache_value(outputs[i - begin]);
                if (cache->enabled()) {
                    const auto cache_row = cache->append(unique_hashes[unique_index], unique_outputs[unique_index]);
                    if (cache_row != unique_index && !cache->find(unique_hashes[unique_index]).has_value()) {
                        throw std::runtime_error{"FinBERT cache row assignment changed unexpectedly"};
                    }
                }
            }
            std::cout << "FinBERT cache progress: " << end << '/' << pending_unique_indices.size()
                      << " unique inputs completed\n";
        }
        for (std::size_t index = 0; index < articles.size(); ++index) {
            const auto output = finbert_output(unique_outputs[article_unique_indices[index]]);
            if (output.pooled_embedding.size() != kPooledEmbeddingDimensions) {
                embedding_output_present = false;
            }
            const auto published = parse_utc_ms(articles[index].published_at);
            arrakis::news::EnrichedArticle item;
            item.article.published_at_unix_ms = published;
            item.article.normalized_content_hash = articles[index].content_hash;
            item.article.source_id = "FNSPID";
            item.feature.positive_probability = output.positive_probability;
            item.feature.neutral_probability = output.neutral_probability;
            item.feature.negative_probability = output.negative_probability;
            item.feature.sentiment_score = output.sentiment_score;
            item.feature.pooled_embedding = output.pooled_embedding;
            item.entity_weight = articles[index].holding_weight / 100.0;
            item.holding_related = true;
            item.sector_related = true;
            const auto prior = prior_session_by_event.find(articles[index].date);
            if (prior == prior_session_by_event.end()) {
                throw std::runtime_error{"News event session has no prior market session"};
            }
            enriched[prior->second].push_back(std::move(item));
        }
        std::filesystem::create_directories(output_path.parent_path());
        std::ofstream output{output_path};
        if (!output) throw std::runtime_error{"Could not create combined dataset"};
        output << "date";
        for (const auto& name : arrakis::news::combined_feature_names()) {
            output << ',' << name;
        }
        output << ",target_next_close_up\n";
        const auto& target = target_history;
        const auto target_days = market_days(target);
        const auto spy_days = market_days(market.at("SPY"));
        std::vector<std::string> dates;
        for (const auto& [date, unused] : target) {
            static_cast<void>(unused);
            if (date < from_date || date > to_date) continue;
            dates.push_back(date);
        }
        for (std::size_t row = 0; row + 1 < dates.size(); ++row) {
            const auto& date = dates[row];
            const auto& next_date = dates[row + 1];
            const auto market_features = arrakis::news::market_feature_vector(target_days, spy_days, date);
            if (!market_features) continue;
            const auto current_close = target.at(date).close;
            const auto news_cutoff = preopen_cutoff_ms(next_date);
            const auto daily = enriched.contains(date)
                                   ? arrakis::news::aggregate_daily(date, news_cutoff, std::move(enriched[date]))
                                   : arrakis::news::aggregate_daily(date, news_cutoff, {});
            output << date;
            for (const auto value : *market_features) output << ',' << value;
            for (std::size_t index = 0; index < arrakis::news::kNewsFeatureCount; ++index) {
                output << ',' << daily.values[index];
            }
            output << ',' << (target.at(next_date).close > current_close ? 1 : 0) << '\n';
        }
        output.flush();
        if (!output) throw std::runtime_error{"Could not flush combined dataset"};
        output.close();
        write_combined_manifest(
            output_path, target_symbol, news_path, history_dir, holdings_history, model_path, vocab_path,
            cache_dir, from_date, to_date, embedding_output_present,
            membership_eligible_articles, membership_rejected_articles,
            source_manifest, eligible_timestamp_quality_counts
        );
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Combined dataset build failed: " << error.what() << '\n';
        return 1;
    }
}
