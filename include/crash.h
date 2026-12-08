#pragma once
#include "types.h"
#include <span>
#include <string>

namespace smt {
/// Installs the fatal handlers (signals on POSIX, the unhandled exception filter on Windows, std::terminate). Crash
/// reports go to `logDir` (stderr only when empty). A `player` run (a window, no driver script) then starts `exe` with
/// --crash-screen= of the report and `args`; other runs exit right after the report.
void installCrashHandlers(const std::string &logDir, bool player, const std::string &userName, const std::string &exe,
    std::span<char *const> args);
/// Gives the calling thread a signal stack, so a stack overflow still reaches the handler. Call at thread start.
void registerCrashThread();
/// Adds a line "key: value" to the report's build section.
void setCrashInfo(const char *key, const std::string &value);
/// Reports the vblank count in crash reports.
void setCrashVblankSource(u64 (*getCount)(void *), void *context);
/// Logs the error, shows `text` in a message box (in a player run) and exits with code 1. For errors before the game runs.
[[noreturn]] void failStartup(const std::string &text);
/// Sets the dialog failStartup shows in a player run.
void setStartupErrorDialog(void (*show)(const std::string &title, const std::string &text));
/// Marks the calling thread as the game thread, whose stack heads a hang report.
void setCrashGameThread();
/// A count that rises while a thread makes progress; `name` says in a hang report which one stopped. `getCount` must be
/// callable from any thread without a lock.
struct HangCounter {
    const char *name;
    u64 (*getCount)(void *);
    void *context;
};
/// Starts a thread that writes a crash report with every thread's stack when one of `counters` keeps its value for
/// `seconds`. 0 seconds starts nothing.
void startHangWatch(std::span<const HangCounter> counters, u32 seconds);
/// Holds the hang watch while it lives, for a message box that stops the window loop; holds nest.
struct HangWatchHold {
    HangWatchHold();
    ~HangWatchHold();
    HangWatchHold(const HangWatchHold &) = delete;
    HangWatchHold &operator=(const HangWatchHold &) = delete;
};
/// Stops the hang watch; call before the game ends.
void stopHangWatch();
/// Makes the fault named `kind` (segv, abort, fpe, trap, terminate, badread, nullread, hang, hang-window), for the crash
/// tests.
void makeFault(const std::string &kind);
/// Puts crash.cpp's fatal handlers back in front of the ones a crash upload library installed. After the report, a
/// fault with a context goes on to the saved handler.
void takeBackCrashHandlers();
/// Sets the functions that send a report of a fault without a context (terminate, hang), called after the report, and
/// of a null access the game went on after (non-fatal).
void setCrashUpload(void (*upload)(const char *cause), void (*warn)(const char *cause));
/// In a player run a game read of the null page (PS1 kernel RAM) gives 0 and a write is dropped. Logs, writes a report
/// of and sends each code site's first such access. Call from the window loop.
void reportNullAccesses();
/// The scrubbed copies (no home paths, names or emails) of the latest crash report and the end of the log, in the log
/// folder, sent with an uploaded crash.
inline constexpr const char *lastCrashName = "last-crash.txt";
inline constexpr const char *lastLogName = "last-log.txt";
/// Exit code after a crash report.
inline constexpr s32 crashExitCode = 3;
}
