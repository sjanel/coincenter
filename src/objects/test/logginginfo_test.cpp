#include "logginginfo.hpp"

#include <gtest/gtest.h>

#include <aeronet/log.hpp>
#include <utility>

#include "cct_log.hpp"
#include "default-data-dir.hpp"
#include "log-config.hpp"

namespace cct {
TEST(LoggingInfo, SimpleConstructor) {
  LoggingInfo loggingInfo1(LoggingInfo::WithLoggersCreation::kYes);

  log::info("test1");

  LoggingInfo loggingInfo2(LoggingInfo::WithLoggersCreation::kNo);

  log::info("test2");
}

TEST(LoggingInfo, ConstructorFromJson) {
  LoggingInfo loggingInfo(LoggingInfo::WithLoggersCreation::kYes, kDefaultDataDir, schema::LogConfig());

  log::info("test");
}

TEST(LoggingInfo, AeronetRespectsConfiguredLogLevel) {
  schema::LogConfig config;
  config.consoleLevel = "debug";
  config.fileLevel = "off";
  LoggingInfo loggingInfo(LoggingInfo::WithLoggersCreation::kYes, kDefaultDataDir, config);

  EXPECT_EQ(aeronet::log::get_level(), aeronet::log::level::debug);
  EXPECT_EQ(log::get(LoggingInfo::kOutputLoggerName)->level(), log::level::info);
}

TEST(LoggingInfo, ReentrantTest) {
  {
    LoggingInfo loggingInfo(LoggingInfo::WithLoggersCreation::kYes);

    log::info("test1");
  }

  {
    LoggingInfo loggingInfo(LoggingInfo::WithLoggersCreation::kYes);

    log::info("test2");
  }
}

TEST(LoggingInfo, MoveConstructor) {
  LoggingInfo loggingInfo(LoggingInfo::WithLoggersCreation::kYes);

  log::info("test1");

  LoggingInfo loggingInfo2(std::move(loggingInfo));

  log::info("test2");
}

TEST(LoggingInfo, MoveAssignment) {
  LoggingInfo loggingInfo(LoggingInfo::WithLoggersCreation::kYes);

  log::info("test1");

  LoggingInfo loggingInfo2;

  loggingInfo2 = std::move(loggingInfo);

  log::info("test2");
}
}  // namespace cct