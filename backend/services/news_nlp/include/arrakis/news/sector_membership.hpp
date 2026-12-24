#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace arrakis::news {

struct SectorHolding final {
    std::string symbol;
    double weight_percent{};
};

struct SectorMembershipSnapshot final {
    std::string sector;
    std::string effective_from;
    std::string available_from;
    std::string source;
    std::vector<SectorHolding> holdings;
};

// Resolves holdings only from SEC snapshots available strictly before the
// requested trading session. Later filings never backfill earlier dates.
class SectorMembershipResolver final {
public:
    [[nodiscard]] static SectorMembershipResolver from_csv(const std::filesystem::path& path);
    [[nodiscard]] static SectorMembershipResolver from_csv_text(std::string_view text);

    [[nodiscard]] const SectorMembershipSnapshot* snapshot_available_before(
        std::string_view sector, std::string_view trading_date) const noexcept;
    [[nodiscard]] const SectorMembershipSnapshot* latest_snapshot(
        std::string_view sector) const noexcept;
    [[nodiscard]] std::optional<double> weight_available_before(
        std::string_view sector, std::string_view symbol,
        std::string_view trading_date) const noexcept;

private:
    explicit SectorMembershipResolver(
        std::map<std::string, std::vector<SectorMembershipSnapshot>, std::less<>> snapshots);
    std::map<std::string, std::vector<SectorMembershipSnapshot>, std::less<>> snapshots_;
};

}  // namespace arrakis::news
