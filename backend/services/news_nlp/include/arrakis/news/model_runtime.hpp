#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace arrakis::news {

struct FinbertArtifactIdentity final {
    std::string model_sha256;
    std::string tokenizer_sha256;
    std::string model_version;
    std::string tokenizer_version;
};

[[nodiscard]] std::string artifact_sha256(const std::filesystem::path& path);

class NewsXGBoostModel final {
public:
    NewsXGBoostModel(const std::filesystem::path& path, const std::string& symbol,
                     std::optional<FinbertArtifactIdentity> finbert_identity = std::nullopt);
    ~NewsXGBoostModel();

    NewsXGBoostModel(const NewsXGBoostModel&) = delete;
    NewsXGBoostModel& operator=(const NewsXGBoostModel&) = delete;
    NewsXGBoostModel(NewsXGBoostModel&&) = delete;
    NewsXGBoostModel& operator=(NewsXGBoostModel&&) = delete;

    [[nodiscard]] const std::string& model_id() const noexcept;
    [[nodiscard]] double threshold() const noexcept;
    [[nodiscard]] bool promotion_eligible() const noexcept;
    [[nodiscard]] double predict(const std::vector<float>& features) const;

private:
    void* booster_{};
    std::string model_id_;
    double threshold_{0.5};
    bool promotion_eligible_{};
};

}  // namespace arrakis::news
