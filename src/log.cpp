#include "log.h"
#include "stall.h"
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace smt {
namespace {
constexpr u32 tailLines = 200, lineSize = 320, keptRuns = 5;
constexpr const char *levelNames[] = {"error", "warning", "info", "debug"};

std::mutex mutex;
std::FILE *file = nullptr;
std::string path;
char tail[tailLines][lineSize];
char lastError[lineSize];
std::atomic<u32> lineCount{0};
std::atomic<u32> threadCount{0};
const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

u32 getThreadNumber() {
    static SMT_THREAD_LOCAL u32 number = threadCount++;
    return number;
}

std::string getRunPath(const std::filesystem::path &dir, u32 run) {
    return (dir / (run ? SMT_APP_ID "." + std::to_string(run) + ".log" : logFileName)).string();
}
}

std::string openLog(const std::string &dir, std::string &error) {
    std::lock_guard lock(mutex);
    const std::filesystem::path folder = dir;
    std::error_code code;
    std::filesystem::create_directories(folder, code);
    for (u32 run = keptRuns - 1; run > 0; --run)
        std::filesystem::rename(getRunPath(folder, run - 1), getRunPath(folder, run), code);
    path = getRunPath(folder, 0);
    file = std::fopen(path.c_str(), "w");
    if (!file) {
        error = "The folder " + folder.string() + " is not writable, so the log and crash reports cannot be saved.";
        path.clear();
        return path;
    }
    return path;
}

void writeLog(LogLevel level, const char *unit, const char *format, ...) {
    char message[lineSize - 64];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof message, format, args);
    va_end(args);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    char line[lineSize];
    std::snprintf(line, sizeof line, "%9.3f t%u %s %s: %s", elapsed.count(), getThreadNumber(),
        levelNames[static_cast<u32>(level)], unit, message);
    const StallTimer timer(StallKind::log);
    std::lock_guard lock(mutex);
    std::fprintf(stderr, "%s\n", line);
    if (file) {
        std::fprintf(file, "%s\n", line);
        std::fflush(file);
    }
    std::strcpy(tail[lineCount % tailLines], line);
    ++lineCount;
    if (level == LogLevel::error)
        std::strcpy(lastError, message);
}

u32 getLogTail(char *out, u32 size) {
    const u32 count = lineCount.load();
    u32 length = 0;
    for (u32 i = count > tailLines ? count - tailLines : 0; i < count && length + 1 < size; ++i) {
        const char *line = tail[i % tailLines];
        const u32 lineLength = static_cast<u32>(std::strlen(line));
        if (length + lineLength + 2 > size)
            break;
        std::memcpy(out + length, line, lineLength);
        out[length + lineLength] = '\n';
        length += lineLength + 1;
    }
    out[length] = 0;
    return length;
}

const char *getLogPath() { return path.c_str(); }
const char *getLastError() { return lastError; }
}
