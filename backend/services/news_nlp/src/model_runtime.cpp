#include "arrakis/news/model_runtime.hpp"

#include "arrakis/news/feature_schema.hpp"

#include <boost/json.hpp>
#include <openssl/evp.h>
#include <xgboost/c_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace arrakis::news {

std::string artifact_sha256(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Unable to read model artifact for SHA-256: " + path.string());
    using DigestContext = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    DigestContext context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Unable to initialize model SHA-256: " + path.string());
    }
    std::array<char, 64U * 1024U> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) {
            throw std::runtime_error("Unable to update model SHA-256: " + path.string());
        }
    }
    if (input.bad()) throw std::runtime_error("Unable to finish reading model artifact: " + path.string());
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_length = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_length) != 1) {
        throw std::runtime_error("Unable to finalize model SHA-256: " + path.string());
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

NewsXGBoostModel::NewsXGBoostModel(const std::filesystem::path& path, const std::string& symbol,
                                   std::optional<FinbertArtifactIdentity> finbert_identity) {
    if (!std::filesystem::exists(path)) throw std::runtime_error("Local XGBoost artifact is missing: " + path.string());
    std::ifstream manifest_input(path.string() + ".manifest.json");
    if (!manifest_input) throw std::runtime_error("News XGBoost model manifest is missing: " + path.string());
    const std::string manifest_text((std::istreambuf_iterator<char>(manifest_input)), std::istreambuf_iterator<char>());
    const auto manifest = boost::json::parse(manifest_text).as_object();
    const auto expected_names = combined_feature_names();
    const auto& names = manifest.at("feature_names").as_array();
    const auto* runtime_schema = manifest.if_contains("runtime_feature_schema_hash");
    const auto schema_value = runtime_schema != nullptr
        ? runtime_schema->as_string() : manifest.at("feature_schema_hash").as_string();
    const auto* aggregation_version = manifest.if_contains("aggregation_version");
    const auto* expected_model_hash = manifest.if_contains("model_sha256");
    const auto* expected_feature_names_hash = manifest.if_contains("feature_schema_sha256");
    if (manifest.at("symbol").as_string() != symbol ||
        manifest.at("target").as_string() != "target_next_close_up" ||
        schema_value != kCombinedFeatureSchemaHash || aggregation_version == nullptr ||
        !aggregation_version->is_string() || aggregation_version->as_string() != kCombinedFeatureSchemaHash ||
        expected_model_hash == nullptr || !expected_model_hash->is_string() ||
        expected_model_hash->as_string() != artifact_sha256(path) ||
        expected_feature_names_hash == nullptr || !expected_feature_names_hash->is_string() ||
        expected_feature_names_hash->as_string() != feature_names_sha256(expected_names) ||
        names.size() != expected_names.size()) {
        throw std::runtime_error(symbol + " news model manifest, checksum, or feature-name hash does not match active inference");
    }
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (names[index].as_string() != expected_names[index]) {
            throw std::runtime_error(symbol + " news model feature order mismatch");
        }
    }
    if (finbert_identity) {
        const auto matches_string = [&](const std::string_view key, const std::string& expected) {
            const auto* value = manifest.if_contains(key);
            return value != nullptr && value->is_string() && value->as_string() == expected;
        };
        if (finbert_identity->model_sha256.empty() || finbert_identity->tokenizer_sha256.empty() ||
            !matches_string("finbert_runtime_model_sha256", finbert_identity->model_sha256) ||
            !matches_string("tokenizer_sha256", finbert_identity->tokenizer_sha256) ||
            !matches_string("finbert_version", finbert_identity->model_version) ||
            !matches_string("tokenizer_version", finbert_identity->tokenizer_version)) {
            throw std::runtime_error(symbol + " news model FinBERT or tokenizer artifact does not match runtime");
        }
    }
    model_id_ = std::string(manifest.at("model_id").as_string());
    threshold_ = manifest.at("classification_threshold").to_number<double>();
    const auto* promotion_eligible = manifest.if_contains("promotion_eligible");
    if (promotion_eligible == nullptr || !promotion_eligible->is_bool()) {
        throw std::runtime_error(symbol + " news model promotion status is missing or invalid");
    }
    promotion_eligible_ = promotion_eligible->as_bool();
    if (!std::isfinite(threshold_) || threshold_ <= 0.0 || threshold_ >= 1.0) {
        throw std::runtime_error(symbol + " news model classification threshold is invalid");
    }

    BoosterHandle booster = nullptr;
    const auto native_path = path.string();
    if (XGBoosterCreate(nullptr, 0, &booster) != 0 || XGBoosterLoadModel(booster, native_path.c_str()) != 0) {
        if (booster != nullptr) XGBoosterFree(booster);
        throw std::runtime_error("Local XGBoost artifact could not be loaded");
    }
    booster_ = booster;
}

NewsXGBoostModel::~NewsXGBoostModel() {
    if (booster_ != nullptr) XGBoosterFree(static_cast<BoosterHandle>(booster_));
}

const std::string& NewsXGBoostModel::model_id() const noexcept { return model_id_; }

double NewsXGBoostModel::threshold() const noexcept { return threshold_; }

bool NewsXGBoostModel::promotion_eligible() const noexcept { return promotion_eligible_; }

double NewsXGBoostModel::predict(const std::vector<float>& features) const {
    if (features.size() != kCombinedFeatureCount ||
        !std::all_of(features.begin(), features.end(), [](const float value) { return std::isfinite(value); })) {
        throw std::runtime_error("XGBoost feature vector has an invalid length or value");
    }
    DMatrixHandle matrix = nullptr;
    if (XGDMatrixCreateFromMat(features.data(), 1, features.size(),
                               std::numeric_limits<float>::quiet_NaN(), &matrix) != 0) {
        throw std::runtime_error("Unable to create XGBoost news feature matrix");
    }
    const char* config = R"({"type":0,"training":false,"iteration_begin":0,"iteration_end":0,"strict_shape":true})";
    const bst_ulong* shape = nullptr;
    bst_ulong dimensions = 0;
    const float* predictions = nullptr;
    const auto result = XGBoosterPredictFromDMatrix(
        static_cast<BoosterHandle>(booster_), matrix, config, &shape, &dimensions, &predictions);
    XGDMatrixFree(matrix);
    if (result != 0 || dimensions == 0 || shape == nullptr || shape[0] != 1 || predictions == nullptr) {
        throw std::runtime_error("XGBoost news prediction failed");
    }
    const auto probability = static_cast<double>(predictions[0]);
    if (!std::isfinite(probability) || probability < 0.0 || probability > 1.0) {
        throw std::runtime_error("XGBoost returned an invalid probability");
    }
    return probability;
}

}  // namespace arrakis::news
