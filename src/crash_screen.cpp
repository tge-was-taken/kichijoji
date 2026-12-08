// The crash screen: a process of its own that the crash handler starts, since the crashed process's window and GPU
// device may be broken.
#include "crash_screen.h"
#include "dialog.h"
#include "log.h"
#include "update.h"
#include "version.h"
#include <SDL3/SDL.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>
#include <vector>

namespace smt {
namespace {
enum class CrashButton : s32 { restart, copy, openFolder, quit };

/// The crashed run's arguments without the crash screen's and test faults, then --load-autosave.
std::vector<char *> getRestartArgs(std::span<char *const> args) {
    static char loadAutosave[] = "--load-autosave";
    std::vector<char *> kept;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (i > 0 && (arg.starts_with("--crash-screen=") || arg.starts_with("--crash-pid=") ||
                arg.starts_with("--crash=") || arg.starts_with("--dialog-answer=") || arg == loadAutosave))
            continue;
        kept.push_back(args[i]);
    }
    kept.push_back(loadAutosave);
    return kept;
}

/// The report's cause and place: its second and third lines ("  CAUSE", "  where: PLACE").
std::string getSummary(const std::string &report) {
    std::istringstream lines(report);
    std::string line, cause, where;
    std::getline(lines, line);
    std::getline(lines, cause);
    std::getline(lines, where);
    const auto trim = [](std::string text) {
        text.erase(0, text.find_first_not_of(' '));
        return text;
    };
    cause = trim(cause);
    where = trim(where);
    if (line != "Crash report" || cause.empty())
        return "The crash report was not saved.";
    if (where.starts_with("where: "))
        where = where.substr(7);
    return cause + "\nWhere: " + where;
}
}

s32 runCrashScreen(const Config &config, std::span<char *const> args) {
    const std::filesystem::path reportPath = config.crashScreen;
    std::ifstream file(reportPath, std::ios::binary);
    const std::string report{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const std::string folder = reportPath.parent_path().string();
    const std::string text = "The game stopped because of an error.\n\n" + getSummary(report) + "\n\nReport: " +
        reportPath.filename().string() + " in the log folder\n\nRestart loads the last autosave.";
    enableDialogs(true);
    setDialogAnswer(config.dialogAnswer);
    const s32 choice = runDialog({appName, text, {"Restart", "Copy report", "Open folder", "Quit"},
        static_cast<s32>(CrashButton::quit), [&](s32 button) {
            switch (static_cast<CrashButton>(button)) {
            case CrashButton::copy:
                SDL_SetClipboardText(report.c_str());
                return false;
            case CrashButton::openFolder:
                SDL_OpenURL(("file://" + std::string(folder.starts_with('/') ? "" : "/") + folder).c_str());
                return false;
            default:
                return true;
            }
        }});
    if (static_cast<CrashButton>(choice) != CrashButton::restart)
        return 0;
    // The crashed run holds the memory card and save locks until it ends; a game started before would find them busy.
    if (config.crashPid)
        waitForParentExit(config.crashPid, 10000);
    const std::vector<char *> restartArgs = getRestartArgs(args);
    const std::filesystem::path exe = config.appImage ? std::filesystem::path(config.appImageFile) : getExePath();
    if (const std::string problem = startProcess(exe, restartArgs); !problem.empty()) {
        logError("%s", problem.c_str());
        return 1;
    }
    logInfo("%s: restarted with --load-autosave", __func__);
    return 0;
}
}
