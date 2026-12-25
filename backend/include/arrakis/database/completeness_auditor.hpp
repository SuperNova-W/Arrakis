#pragma once

#include "arrakis/database/postgres.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace arrakis::database {
struct CompletenessAuditRow final {
  std::string expected_occurrence_id;
  std::string disposition;
  std::string reason;
};

struct CompletenessAudit final {
  std::vector<CompletenessAuditRow> rows;
  std::vector<std::string> missing_expected;
  std::vector<std::string> unexplained_actual;
  [[nodiscard]] bool complete() const noexcept {
    return missing_expected.empty() && unexplained_actual.empty();
  }
};

// The expected reference is explicit input from a capture/replay manifest.
// Actual records are per source offset, so duplicate Kafka deliveries remain
// visible as separate dispositions even when they share a capture occurrence
// ID.
inline CompletenessAudit
audit_completeness(const std::vector<std::string> &expected_occurrence_ids,
                   const std::vector<AggregationAdmission> &actual) {
  CompletenessAudit result;
  std::unordered_map<std::string, std::size_t> expected_counts;
  std::unordered_map<std::string, std::size_t> actual_counts;
  for (const auto &id : expected_occurrence_ids) {
    if (id.empty())
      throw std::invalid_argument(
          "expected occurrence reference contains an empty ID");
    ++expected_counts[id];
  }
  for (const auto &entry : actual) {
    const auto label =
        entry.disposition == AdmissionDisposition::admitted_to_bar
            ? "admitted_to_bar"
        : entry.disposition == AdmissionDisposition::late_side_output
            ? "late_side_output"
        : entry.disposition == AdmissionDisposition::exact_duplicate
            ? "exact_duplicate"
            : "rejected_malformed";
    result.rows.push_back({entry.occurrence_id, label, entry.reason});
    if (entry.occurrence_id.empty() ||
        !expected_counts.contains(entry.occurrence_id)) {
      result.unexplained_actual.push_back(
          entry.occurrence_id.empty() ? "<missing-occurrence-id>@offset=" +
                                            std::to_string(entry.source_offset)
                                      : entry.occurrence_id);
    } else if (entry.disposition != AdmissionDisposition::exact_duplicate) {
      ++actual_counts[entry.occurrence_id];
    }
  }
  auto unaccounted = expected_counts;
  for (const auto &[id, observed] : actual_counts) {
    unaccounted[id] -= std::min(unaccounted[id], observed);
  }
  for (const auto &id : expected_occurrence_ids) {
    if (unaccounted[id] != 0U) {
      --unaccounted[id];
      result.missing_expected.push_back(id);
      result.rows.push_back(
          {id, "missing_disposition",
           "no durable admission row explains this expected occurrence"});
    }
  }
  return result;
}

inline CompletenessAudit
audit_completeness(const PostgresPool &database,
                   const AggregationCheckpointKey &key,
                   const std::vector<std::string> &expected_occurrence_ids,
                   const std::int64_t through_offset) {
  return audit_completeness(
      expected_occurrence_ids,
      database.aggregation_admissions(key, through_offset));
}
} // namespace arrakis::database
