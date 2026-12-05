#include "logginginfo.hpp"

#include <spdlog/async.h>
#include <spdlog/async_logger.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <aeronet/log.hpp>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string_view>
#include <utility>

#include "cct_fixedcapacityvector.hpp"
#include "cct_log.hpp"
#include "cct_string.hpp"
#include "file.hpp"
#include "log-config.hpp"
#include "parseloglevel.hpp"
#include "timedef.hpp"
#include "timestring.hpp"

namespace cct {

LoggingInfo::LoggingInfo(WithLoggersCreation withLoggersCreation, std::string_view dataDir) : _dataDir(dataDir) {
  if (withLoggersCreation == WithLoggersCreation::kYes) {
    createLoggers();
  }
}

LoggingInfo::LoggingInfo(WithLoggersCreation withLoggersCreation, std::string_view dataDir,
                         const schema::LogConfig& logConfig)
    : _dataDir(dataDir),
      _maxFileSizeLogFileInBytes(logConfig.maxFileSize.sizeInBytes),
      _maxNbLogFiles(logConfig.maxNbFiles),
      _logLevelConsolePos(LogPosFromLogStr(logConfig.consoleLevel)),
      _logLevelFilePos(LogPosFromLogStr(logConfig.fileLevel)) {
  if (withLoggersCreation == WithLoggersCreation::kYes) {
    createLoggers();
  }

  const schema::ActivityTrackingConfig& activityTrackingConfig = logConfig.activityTracking;

  _trackedCommandTypes.reserve(
      static_cast<decltype(_trackedCommandTypes)::size_type>(activityTrackingConfig.commandTypes.size()));
  std::ranges::copy(activityTrackingConfig.commandTypes,
                    std::inserter(_trackedCommandTypes, _trackedCommandTypes.end()));

  _dateFormatStrActivityFiles = activityTrackingConfig.dateFileNameFormat;
  _alsoLogActivityForSimulatedCommands = activityTrackingConfig.withSimulatedCommands;
}

LoggingInfo::LoggingInfo(LoggingInfo&& rhs) noexcept
    : _dataDir(std::move(rhs._dataDir)),
      _dateFormatStrActivityFiles(std::move(rhs._dateFormatStrActivityFiles)),
      _trackedCommandTypes(std::move(rhs._trackedCommandTypes)),
      _maxFileSizeLogFileInBytes(rhs._maxFileSizeLogFileInBytes),
      _maxNbLogFiles(rhs._maxNbLogFiles),
      _logLevelConsolePos(rhs._logLevelConsolePos),
      _logLevelFilePos(rhs._logLevelFilePos),
      _destroyOutputLogger(std::exchange(rhs._destroyOutputLogger, false)),
      _alsoLogActivityForSimulatedCommands(rhs._alsoLogActivityForSimulatedCommands) {}

LoggingInfo& LoggingInfo::operator=(LoggingInfo&& rhs) noexcept {
  if (&rhs != this) {
    swap(rhs);
  }
  return *this;
}

LoggingInfo::~LoggingInfo() {
  if (_destroyOutputLogger) {
    log::drop(kOutputLoggerName);
  }
}

File LoggingInfo::getActivityFile() const {
  string activityFileName("activity_history_");
  activityFileName.append(TimeToString(Clock::now(), _dateFormatStrActivityFiles.data()));
  activityFileName.append(".txt");
  return {_dataDir, File::Type::kLog, activityFileName, File::IfError::kThrow};
}

namespace {
constexpr log::level::level_enum LevelFromPos(int8_t levelPos) {
  return static_cast<log::level::level_enum>(static_cast<int8_t>(log::level::off) - levelPos);
}
}  // namespace

void LoggingInfo::createLoggers() {
  FixedCapacityVector<log::sink_ptr, 2> sinks;

  if (_logLevelConsolePos != 0) {
    auto& consoleSink = sinks.emplace_back(std::make_shared<log::sinks::stderr_color_sink_mt>());
    consoleSink->set_level(LevelFromPos(_logLevelConsolePos));
  }

  if (_logLevelFilePos != 0) {
    log::filename_t logFileName = log::filename_t(_dataDir) + log::filename_t("/log/log.txt");
    auto& rotatingSink = sinks.emplace_back(std::make_shared<log::sinks::rotating_file_sink_mt>(
        std::move(logFileName), _maxFileSizeLogFileInBytes, _maxNbLogFiles));

    rotatingSink->set_level(LevelFromPos(_logLevelFilePos));
  }

  if (!sinks.empty()) {
    constexpr int nbThreads = 1;  // only one logger thread is important to keep order between output logger and others
    log::init_thread_pool(8192, nbThreads);
    auto logger = std::make_shared<log::async_logger>("", sinks.begin(), sinks.end(), log::thread_pool(),
                                                      log::async_overflow_policy::block);

    // spdlog level is present in sink context, and also logger context (why?)
    // in addition of the levels of each sink, we need to set the main level of the logger based on the max log level of
    // both
    const log::level::level_enum level = LevelFromPos(std::max(_logLevelConsolePos, _logLevelFilePos));
    aeronet::log::set_level(static_cast<aeronet::log::level::level_enum>(level));
    logger->set_level(level);

    log::set_default_logger(logger);
  }

  createOutputLogger();
}

void LoggingInfo::swap(LoggingInfo& rhs) noexcept {
  using std::swap;

  _dataDir.swap(rhs._dataDir);
  _dateFormatStrActivityFiles.swap(rhs._dateFormatStrActivityFiles);
  _trackedCommandTypes.swap(rhs._trackedCommandTypes);
  swap(_maxFileSizeLogFileInBytes, rhs._maxFileSizeLogFileInBytes);
  swap(_maxNbLogFiles, rhs._maxNbLogFiles);
  swap(_logLevelConsolePos, rhs._logLevelConsolePos);
  swap(_logLevelFilePos, rhs._logLevelFilePos);
  swap(_destroyOutputLogger, rhs._destroyOutputLogger);
  swap(_alsoLogActivityForSimulatedCommands, rhs._alsoLogActivityForSimulatedCommands);
}

void LoggingInfo::createOutputLogger() {
  auto outputLogger =
      std::make_shared<log::async_logger>(kOutputLoggerName, std::make_shared<log::sinks::stdout_color_sink_mt>(),
                                          log::thread_pool(), log::async_overflow_policy::block);
  outputLogger->set_level(log::level::level_enum::info);
  outputLogger->set_pattern("%v");

  log::register_logger(outputLogger);
  _destroyOutputLogger = true;
}

}  // namespace cct