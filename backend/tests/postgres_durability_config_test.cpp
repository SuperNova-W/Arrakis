#include "arrakis/database/durability_config.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string_view>

TEST(PostgresDurabilityConfig, DefaultsToSynchronousCommitOn) {
    const auto options = arrakis::database::parse_durability_session_options(
        "on", std::nullopt, std::nullopt);
    EXPECT_EQ(options.synchronous_commit, "on");
    EXPECT_FALSE(options.commit_delay_us.has_value());
    EXPECT_FALSE(options.commit_siblings.has_value());
}

TEST(PostgresDurabilityConfig, ParsesSupportedModesAndGroupCommitSettings) {
    const auto options = arrakis::database::parse_durability_session_options(
        "local", std::string_view{"1000"}, std::string_view{"5"});
    EXPECT_EQ(options.synchronous_commit, "local");
    EXPECT_EQ(options.commit_delay_us, 1000);
    EXPECT_EQ(options.commit_siblings, 5);
    EXPECT_EQ(arrakis::database::parse_durability_session_options(
                  "off", std::nullopt, std::nullopt).synchronous_commit, "off");
}

TEST(PostgresDurabilityConfig, RejectsUnknownModeAndUnboundedValues) {
    EXPECT_THROW(arrakis::database::parse_durability_session_options(
                     "remote_write", std::nullopt, std::nullopt), std::invalid_argument);
    EXPECT_THROW(arrakis::database::parse_durability_session_options(
                     "on", std::string_view{"100001"}, std::nullopt), std::invalid_argument);
    EXPECT_THROW(arrakis::database::parse_durability_session_options(
                     "on", std::nullopt, std::string_view{"-1"}), std::invalid_argument);
    EXPECT_THROW(arrakis::database::parse_durability_session_options(
                     "on", std::nullopt, std::string_view{"3x"}), std::invalid_argument);
}
