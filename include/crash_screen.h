#pragma once
#include "config.h"
#include <span>

namespace smt {
/// --crash-screen=FILE: shows the crash report's cause in a window of its own, with Restart (the game again, loading
/// the last autosave), Copy report, Open folder and Quit. `args` are the crashed run's. @return the exit code
s32 runCrashScreen(const Config &config, std::span<char *const> args);
}
