#include "arrakis/news/sector_membership.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace arrakis::news {
namespace {

constexpr std::string_view kSentinelEffectiveTo{"2099-12-31"};
constexpr std::chrono::days kMaximumHoldingsAge{180};

bool is_iso_date(const std::string_view value) {
    if (value.size() != 10 || value[4] != '-' || value[7] != '-') return false;
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (index == 4 || index == 7) continue;
        if (value[index] < '0' || value[index] > '9') return false;
    }
    const auto year = std::chrono::year{std::stoi(std::string{value.substr(0, 4)})};
    const auto month = std::chrono::month{static_cast<unsigned>(std::stoi(std::string{value.substr(5, 2)}))};
    const auto day = std::chrono::day{static_cast<unsigned>(std::stoi(std::string{value.substr(8, 2)}))};
    return std::chrono::year_month_day{year, month, day}.ok();
}

std::chrono::sys_days to_sys_days(const std::string_view value) {
    const auto year = std::chrono::year{std::stoi(std::string{value.substr(0, 4)})};
    const auto month = std::chrono::month{static_cast<unsigned>(std::stoi(std::string{value.substr(5, 2)}))};
    const auto day = std::chrono::day{static_cast<unsigned>(std::stoi(std::string{value.substr(8, 2)}))};
    return std::chrono::sys_days{std::chrono::year_month_day{year, month, day}};
}

std::vector<std::string> split_csv_line(const std::string_view line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const auto comma = line.find(',', start);
        const auto end = comma == std::string_view::npos ? line.size() : comma;
        fields.emplace_back(line.substr(start, end - start));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return fields;
}

struct PendingSnapshot final {
    std::string available_from;
    std::string source;
    std::map<std::string, double, std::less<>> holdings;
};

std::map<std::string, std::vector<SectorMembershipSnapshot>, std::less<>> parse(
    std::istream& input, const std::string& origin) {
    std::string line;
    if (!std::getline(input, line)) throw std::runtime_error{"Sector holdings file is empty: " + origin};
    const auto header = split_csv_line(line);
    constexpr std::array<std::string_view, 7> expected{
        "sector", "symbol", "effective_from", "available_from", "effective_to", "weight", "source"};
    if (header.size() < expected.size()) throw std::runtime_error{"Sector holdings header is incomplete: " + origin};
    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (header[index] != expected[index]) throw std::runtime_error{"Unexpected sector holdings header: " + origin};
    }

    std::map<std::string, std::map<std::string, PendingSnapshot, std::less<>>, std::less<>> pending;
    std::size_t row_number = 1;
    while (std::getline(input, line)) {
        ++row_number;
        if (line.empty()) continue;
        const auto fields = split_csv_line(line);
        const auto where = " (" + origin + " row " + std::to_string(row_number) + ")";
        if (fields.size() < expected.size()) throw std::runtime_error{"Malformed sector holdings row" + where};
        const auto& sector = fields[0];
        const auto& symbol = fields[1];
        const auto& effective_from = fields[2];
        const auto& available_from = fields[3];
        const auto& effective_to = fields[4];
        if (sector.empty() || symbol.empty()) throw std::runtime_error{"Empty sector or constituent symbol" + where};
        if (!is_iso_date(effective_from) || !is_iso_date(available_from) || !is_iso_date(effective_to)) {
            throw std::runtime_error{"Invalid SEC holdings date" + where};
        }
        if (available_from < effective_from) throw std::runtime_error{"SEC filing predates its holdings period" + where};
        if (effective_to != kSentinelEffectiveTo) throw std::runtime_error{"Unexpected effective_to value" + where};
        double weight = 0.0;
        try {
            std::size_t parsed = 0;
            weight = std::stod(fields[5], &parsed);
            if (parsed != fields[5].size()) throw std::invalid_argument{"trailing characters"};
        } catch (const std::exception&) {
            throw std::runtime_error{"Invalid SEC holdings weight" + where};
        }
        if (!std::isfinite(weight) || weight < 0.0 || weight > 100.0) {
            throw std::runtime_error{"SEC holdings weight is outside [0, 100]" + where};
        }
        auto& snapshot = pending[sector][effective_from];
        if (!snapshot.available_from.empty() && snapshot.available_from != available_from) {
            throw std::runtime_error{"Conflicting filing dates in one SEC snapshot" + where};
        }
        if (snapshot.source.empty()) snapshot.source = fields[6];
        snapshot.available_from = available_from;
        const auto [found, inserted] = snapshot.holdings.emplace(symbol, weight);
        if (!inserted && found->second != weight) {
            throw std::runtime_error{"Conflicting weights for a constituent in one SEC snapshot" + where};
        }
    }

    if (pending.empty()) throw std::runtime_error{"Sector holdings file contains no snapshots: " + origin};
    std::map<std::string, std::vector<SectorMembershipSnapshot>, std::less<>> snapshots;
    for (auto& [sector, sector_snapshots] : pending) {
        auto& output = snapshots[sector];
        output.reserve(sector_snapshots.size());
        for (auto& [effective_from, payload] : sector_snapshots) {
            SectorMembershipSnapshot snapshot;
            snapshot.sector = sector;
            snapshot.effective_from = effective_from;
            snapshot.available_from = payload.available_from;
            snapshot.source = payload.source;
            snapshot.holdings.reserve(payload.holdings.size());
            for (const auto& [symbol, weight] : payload.holdings) {
                snapshot.holdings.push_back({symbol, weight});
            }
            output.push_back(std::move(snapshot));
        }
    }
    return snapshots;
}

}  // namespace

// Private-state construction stays in the parser's translation unit.
SectorMembershipResolver::SectorMembershipResolver(
    std::map<std::string, std::vector<SectorMembershipSnapshot>, std::less<>> snapshots)
    : snapshots_{std::move(snapshots)} {}

SectorMembershipResolver SectorMembershipResolver::from_csv(const std::filesystem::path& path) {
    std::ifstream input{path};
    if (!input) throw std::runtime_error{"Could not open sector holdings history: " + path.string()};
    return SectorMembershipResolver{parse(input, path.string())};
}

SectorMembershipResolver SectorMembershipResolver::from_csv_text(const std::string_view text) {
    std::istringstream input{std::string{text}};
    return SectorMembershipResolver{parse(input, "<memory>")};
}

const SectorMembershipSnapshot* SectorMembershipResolver::snapshot_available_before(
    const std::string_view sector, const std::string_view trading_date) const noexcept {
    if (!is_iso_date(trading_date)) return nullptr;
    const auto found = snapshots_.find(sector);
    if (found == snapshots_.end()) return nullptr;
    const auto& snapshots = found->second;
    auto candidate = std::upper_bound(
        snapshots.begin(), snapshots.end(), trading_date,
        [](const std::string_view date, const SectorMembershipSnapshot& snapshot) {
            return date < snapshot.effective_from;
        });
    while (candidate != snapshots.begin()) {
        --candidate;
        if (candidate->effective_from <= trading_date && candidate->available_from < trading_date &&
            to_sys_days(trading_date) - to_sys_days(candidate->effective_from) <= kMaximumHoldingsAge) {
            return &*candidate;
        }
    }
    return nullptr;
}

const SectorMembershipSnapshot* SectorMembershipResolver::latest_snapshot(
    const std::string_view sector) const noexcept {
    const auto found = snapshots_.find(sector);
    if (found == snapshots_.end() || found->second.empty()) return nullptr;
    return &found->second.back();
}

std::optional<double> SectorMembershipResolver::weight_available_before(
    const std::string_view sector, const std::string_view symbol,
    const std::string_view trading_date) const noexcept {
    const auto* snapshot = snapshot_available_before(sector, trading_date);
    if (snapshot == nullptr) return std::nullopt;
    const auto holding = std::lower_bound(
        snapshot->holdings.begin(), snapshot->holdings.end(), symbol,
        [](const SectorHolding& item, const std::string_view value) { return item.symbol < value; });
    if (holding == snapshot->holdings.end() || holding->symbol != symbol) return std::nullopt;
    return holding->weight_percent;
}

}  // namespace arrakis::news
