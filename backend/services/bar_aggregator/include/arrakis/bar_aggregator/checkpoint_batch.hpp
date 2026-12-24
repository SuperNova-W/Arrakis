#pragma once

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace arrakis::bar_aggregator {

enum class HybridCheckpointMode { per_record, batch };

struct HybridCheckpointBatchConfig final {
  HybridCheckpointMode mode{HybridCheckpointMode::per_record};
  std::size_t maximum_records{};
  std::chrono::milliseconds maximum_delay{};
};

class HybridBatchOccurrenceIndex final {
public:
  // Returns true when this occurrence appeared earlier in the uncommitted
  // batch. Conflicting reuse fails closed just as the durable ledger does.
  bool remember(const std::string_view id, const std::string_view symbol,
                const std::string_view digest) {
    if (id.empty() || symbol.empty() || digest.size() != 64U)
      throw std::invalid_argument("batch occurrence identity is incomplete");
    const auto value = std::make_pair(std::string(symbol), std::string(digest));
    const auto [found, inserted] = entries_.emplace(std::string(id), value);
    if (!inserted && found->second != value)
      throw std::runtime_error("batch occurrence ID was reused with a conflicting payload");
    return !inserted;
  }

  void clear() { entries_.clear(); }

private:
  std::unordered_map<std::string, std::pair<std::string, std::string>> entries_;
};

inline bool hybrid_batch_flush_due(
    const HybridCheckpointBatchConfig &config, const std::size_t pending_records,
    const std::chrono::steady_clock::time_point opened_at,
    const std::chrono::steady_clock::time_point now) {
  if (config.mode != HybridCheckpointMode::batch || pending_records == 0U)
    return false;
  return pending_records >= config.maximum_records ||
         now - opened_at >= config.maximum_delay;
}

inline std::size_t parse_checkpoint_batch_bound(const std::string_view value,
                                                const std::string_view name,
                                                const std::size_t maximum) {
  std::size_t parsed{};
  const auto [end, error] =
      std::from_chars(value.data(), value.data() + value.size(), parsed);
  if (value.empty() || error != std::errc{} ||
      end != value.data() + value.size() || parsed == 0 || parsed > maximum)
    throw std::invalid_argument(std::string(name) + " must be in the range 1.." +
                                std::to_string(maximum));
  return parsed;
}

inline HybridCheckpointBatchConfig parse_hybrid_checkpoint_batch_config(
    const std::string_view mode, const std::string_view maximum_records,
    const std::string_view maximum_delay_ms) {
  HybridCheckpointBatchConfig result;
  if (mode == "per_record")
    return result;
  if (mode != "batch")
    throw std::invalid_argument(
        "ARRAKIS_HYBRID_CHECKPOINT_MODE must be per_record or batch");
  if (maximum_records.empty())
    throw std::invalid_argument(
        "ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS is required in batch mode");
  if (maximum_delay_ms.empty())
    throw std::invalid_argument(
        "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS is required in batch mode");
  result.mode = HybridCheckpointMode::batch;
  result.maximum_records = parse_checkpoint_batch_bound(
      maximum_records, "ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS", 10000U);
  result.maximum_delay = std::chrono::milliseconds(parse_checkpoint_batch_bound(
      maximum_delay_ms, "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS", 60000U));
  return result;
}

} // namespace arrakis::bar_aggregator
