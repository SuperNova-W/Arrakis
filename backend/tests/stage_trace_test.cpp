#include "arrakis/observability/stage_trace.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {
class TempDir {
public:
    TempDir() : path_(std::filesystem::temp_directory_path() /
        ("arrakis-stage-trace-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(path_);
    }
    ~TempDir() { std::error_code ignored; std::filesystem::remove_all(path_, ignored); }
    const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

std::string read_all(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

TEST(StageTrace, RefusesToOverwriteAndRecordsParentCoverageWithLimitSummary) {
    TempDir dir;
    const auto output = dir.path() / "trace.jsonl";
    ::setenv("ARRAKIS_STAGE_TRACE", output.c_str(), 1);
    ::setenv("ARRAKIS_TRACE_SOURCE", "synthetic", 1);
    ::setenv("ARRAKIS_STAGE_TRACE_LIMIT", "2", 1);
    {
        arrakis::observability::StageTrace trace;
        ASSERT_TRUE(trace.enabled());
        trace.mark("input-1", "daily_feature_consume");
        trace.mark("signal-1", "signal_emit", "input-1");
        trace.mark("third-1", "suppressed_stage");
    }
    const auto original = read_all(output);
    EXPECT_NE(original.find("\"parent_id\":\"input-1\""), std::string::npos);
    EXPECT_NE(original.find("\"clock_domain\":"), std::string::npos);
    EXPECT_NE(original.find("\"clock_source\":\"CLOCK_MONOTONIC\""), std::string::npos);
    EXPECT_NE(original.find("\"clock_uncertainty_ns\":"), std::string::npos);
    EXPECT_NE(original.find("\"clock_domain_verified\":"), std::string::npos);
    EXPECT_NE(original.find("\"suppressed\":1"), std::string::npos);
    EXPECT_THROW((arrakis::observability::StageTrace{}), std::system_error);
    EXPECT_EQ(read_all(output), original);
    ::unsetenv("ARRAKIS_STAGE_TRACE");
    ::unsetenv("ARRAKIS_TRACE_SOURCE");
    ::unsetenv("ARRAKIS_STAGE_TRACE_LIMIT");
}
