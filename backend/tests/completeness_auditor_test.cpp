#include "arrakis/database/completeness_auditor.hpp"

#include <gtest/gtest.h>

TEST(CompletenessAuditor,
     ReportsExpectedDispositionsAndMissingOrUnexplainedOccurrences) {
  using namespace arrakis::database;
  const std::vector<std::string> expected{"capture-a", "capture-b",
                                          "capture-missing"};
  const std::vector<AggregationAdmission> actual{
      {10, "capture-a", AdmissionDisposition::admitted_to_bar, "accepted"},
      {11, "capture-b", AdmissionDisposition::late_side_output,
       "bar already finalized"},
      {12, "capture-a", AdmissionDisposition::exact_duplicate,
       "already admitted"},
      {13, "unexpected", AdmissionDisposition::rejected_malformed,
       "invalid payload"}};

  const auto report = audit_completeness(expected, actual);
  ASSERT_EQ(report.rows.size(), 5U);
  EXPECT_EQ(report.rows[0].disposition, "admitted_to_bar");
  EXPECT_EQ(report.rows[1].disposition, "late_side_output");
  EXPECT_EQ(report.rows[2].disposition, "exact_duplicate");
  EXPECT_EQ(report.rows[3].disposition, "rejected_malformed");
  EXPECT_EQ(report.rows[4].expected_occurrence_id, "capture-missing");
  EXPECT_EQ(report.rows[4].disposition, "missing_disposition");
  ASSERT_EQ(report.missing_expected.size(), 1U);
  EXPECT_EQ(report.missing_expected.front(), "capture-missing");
  ASSERT_EQ(report.unexplained_actual.size(), 1U);
  EXPECT_EQ(report.unexplained_actual.front(), "unexpected");
  EXPECT_FALSE(report.complete());
}

TEST(CompletenessAuditor,
     DuplicateDeliveryCannotSubstituteForPrimaryDisposition) {
  using namespace arrakis::database;
  const auto report = audit_completeness(
      {"capture-a"}, {{7, "capture-a", AdmissionDisposition::exact_duplicate,
                       "already seen outside this reference"}});
  ASSERT_EQ(report.missing_expected.size(), 1U);
  EXPECT_EQ(report.missing_expected.front(), "capture-a");
  EXPECT_FALSE(report.complete());
}
