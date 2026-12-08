#pragma once
#include "compiler.h"
#include "types.h"
#include <string>

namespace smt {
enum class LogLevel : u8 { error, warning, info, debug };

inline constexpr const char *logFileName = SMT_APP_ID ".log";

/// Opens `dir`/kichijoji.log (the folder is created; the last 5 runs are kept as kichijoji.1.log to kichijoji.4.log) and returns the
/// log path. Returns an empty string and sets `error` when the folder is not writable. Lines always go to stderr too.
std::string openLog(const std::string &dir, std::string &error);
/// Writes "seconds thread level unit: message" to the log, stderr and the tail buffer.
void writeLog(LogLevel level, const char *unit, const char *format, ...) SMT_PRINTF(3, 4);
/// Copies the last lines (oldest first) into `out` of `size` bytes and returns the length. Takes no lock, for crash reports.
u32 getLogTail(char *out, u32 size);
/// The open log's path, empty when none.
const char *getLogPath();
/// The text of the last error line, empty when none. Takes no lock.
const char *getLastError();
}

#define logError(...) smt::writeLog(smt::LogLevel::error, __FILE_NAME__, __VA_ARGS__)
#define logWarning(...) smt::writeLog(smt::LogLevel::warning, __FILE_NAME__, __VA_ARGS__)
#define logInfo(...) smt::writeLog(smt::LogLevel::info, __FILE_NAME__, __VA_ARGS__)
#define logDebug(...) smt::writeLog(smt::LogLevel::debug, __FILE_NAME__, __VA_ARGS__)
