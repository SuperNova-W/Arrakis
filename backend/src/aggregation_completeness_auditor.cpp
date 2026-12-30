#include "arrakis/database/completeness_auditor.hpp"

#include <boost/json.hpp>

#include <charconv>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
template <typename Integer>
Integer parse_integer(const char *value, const char *name) {
  Integer result{};
  const std::string text(value);
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), result);
  if (error != std::errc{} || end != text.data() + text.size())
    throw std::invalid_argument(std::string("invalid ") + name);
  return result;
}

std::vector<std::string> read_expected_ids(const char *path) {
  std::ifstream input(path);
  if (!input)
    throw std::runtime_error("cannot open expected occurrence manifest");
  std::vector<std::string> expected;
  std::string line;
  while (std::getline(input, line)) {
    if (line.empty())
      continue;
    expected.push_back(std::move(line));
    if (expected.size() > 10'000'000U)
      throw std::runtime_error(
          "expected occurrence manifest exceeds the 10000000-row safety bound");
  }
  if (!input.eof())
    throw std::runtime_error(
        "failed while reading expected occurrence manifest");
  return expected;
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 7) {
    std::cerr
        << "usage: aggregation-completeness-auditor EXPECTED_IDS.txt STREAM "
           "GROUP TOPIC PARTITION THROUGH_OFFSET\n"
           "Each non-empty manifest line is one expected capture occurrence "
           "ID. Database settings use the standard Arrakis environment.\n";
    return 64;
  }
  try {
    auto expected = read_expected_ids(argv[1]);
    arrakis::database::AggregationCheckpointKey key;
    key.stream_id = argv[2];
    key.consumer_group = argv[3];
    key.input_topic = argv[4];
    key.partition = parse_integer<std::int32_t>(argv[5], "partition");
    const auto through_offset =
        parse_integer<std::int64_t>(argv[6], "through offset");
    arrakis::database::PostgresPool database(
        arrakis::database::database_config_from_environment());
    const auto report = arrakis::database::audit_completeness(
        database, key, expected, through_offset);

    boost::json::array rows;
    for (const auto &row : report.rows) {
      rows.emplace_back(
          boost::json::object{{"occurrence_id", row.expected_occurrence_id},
                              {"disposition", row.disposition},
                              {"reason", row.reason}});
    }
    boost::json::array missing;
    for (const auto &id : report.missing_expected)
      missing.emplace_back(id);
    boost::json::array unexplained;
    for (const auto &id : report.unexplained_actual)
      unexplained.emplace_back(id);
    std::cout << boost::json::serialize(boost::json::object{
                     {"complete", report.complete()},
                     {"expected_count", expected.size()},
                     {"reported_dispositions", rows.size()},
                     {"rows", std::move(rows)},
                     {"missing_expected", std::move(missing)},
                     {"unexplained_actual", std::move(unexplained)}})
              << '\n';
    return report.complete() ? 0 : 2;
  } catch (const std::exception &error) {
    std::cerr << "completeness audit failed: " << error.what() << '\n';
    return 1;
  }
}
