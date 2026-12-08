#include "migrate.h"
#include "autosave.h"
#include "card_file.h"
#include "config.h"
#include "log.h"
#include "save_state.h"
#include <format>
#include <string_view>
#include <vector>

namespace smt {
namespace {
constexpr std::string_view oldName = "smt1";

struct Migration {
    std::vector<std::string> moved;
    std::string failure;

    std::vector<std::string> kept;

    void rename(const std::filesystem::path &from, const std::filesystem::path &to) {
        std::error_code error;
        std::filesystem::create_directories(to.parent_path(), error);
        std::filesystem::rename(from, to, error);
        if (!error)
            moved.push_back(std::format("{} to {}", from.string(), to.string()));
        else if (failure.empty())
            failure = std::format("can't move {} to {}: {}", from.string(), to.string(), error.message());
    }

    // Moves what is missing in `to`; a file that exists there is kept and the old one stays.
    void move(const std::filesystem::path &from, const std::filesystem::path &to) {
        std::error_code error;
        if (!std::filesystem::exists(from, error))
            return;
        if (!std::filesystem::exists(to, error)) {
            rename(from, to);
            return;
        }
        if (!std::filesystem::is_directory(from, error) || !std::filesystem::is_directory(to, error)) {
            kept.push_back(to.string());
            return;
        }
        std::vector<std::filesystem::path> children;
        for (const auto &entry : std::filesystem::directory_iterator(from, error))
            if (entry.path().extension() != ".lock")
                children.push_back(entry.path());
        for (const std::filesystem::path &child : children)
            move(child, to / child.filename());
        std::filesystem::remove(from, error);
    }

    // Closes the lock before returning: Windows cannot delete a file this process holds open.
    bool isLockFree(const std::filesystem::path &lock) {
        FileLock held;
        std::string ignored;
        return held.acquire(lock, ignored) == LockResult::acquired;
    }

    // Old smt1.*.lock files are empty; one nobody holds is deleted, none are moved.
    void removeOldLocks(const std::filesystem::path &folder) {
        std::error_code error;
        std::vector<std::filesystem::path> locks;
        for (const auto &entry : std::filesystem::directory_iterator(folder / "saves", error)) {
            const std::string name = entry.path().filename().string();
            if (name.starts_with(std::string(oldName) + ".") && name.ends_with(".lock"))
                locks.push_back(entry.path());
        }
        for (const std::filesystem::path &lock : locks)
            if (isLockFree(lock))
                std::filesystem::remove(lock, error);
    }

    // smt1.N.EXT in `folder` to STEM.N.EXT: the numbered logs and card store backups.
    void moveNumbered(const std::filesystem::path &folder, std::string_view stem, std::string_view extension) {
        std::error_code error;
        std::vector<std::filesystem::path> files;
        for (const auto &entry : std::filesystem::directory_iterator(folder, error)) {
            const std::string name = entry.path().filename().string();
            if (name.starts_with(std::string(oldName) + ".") && name.ends_with(extension) && name.size() > oldName.size() + 1 + extension.size())
                files.push_back(entry.path());
        }
        for (const std::filesystem::path &file : files)
            move(file, folder / (std::string(stem) + file.filename().string().substr(oldName.size())));
    }

    void renameFiles(const DataFolders &folders) {
        removeOldLocks(folders.data);
        move(folders.config / "smt1.toml", folders.config / settingsFileName);
        const std::filesystem::path logs = folders.state / "logs";
        move(logs / "smt1.log", logs / logFileName);
        moveNumbered(logs, std::filesystem::path(logFileName).stem().string(), ".log");
        const std::filesystem::path saves = folders.data / "saves";
        move(folders.data / "smt1.mcd", saves / cardFileName);
        for (const std::string_view file : {cardFileName, autosaveFileName, saveStateFileName}) {
            const std::filesystem::path path = file;
            move(saves / (std::string(oldName) + path.extension().string()), saves / path);
            moveNumbered(saves / "backup", path.stem().string(), path.extension().string());
        }
    }
};
}

std::string migrateOldData(const DataFolders &old, const DataFolders &folders) {
    Migration migration;
    migration.renameFiles(old);
    for (const auto member : {&DataFolders::data, &DataFolders::config, &DataFolders::state})
        if (old.*member != folders.*member)
            migration.move(old.*member, folders.*member);
    if (old.data != folders.data || old.config != folders.config || old.state != folders.state)
        migration.renameFiles(folders);
    if (migration.moved.empty() && migration.kept.empty() && migration.failure.empty())
        return {};
    std::string line = std::format("moved {} old files and folders", migration.moved.size());
    if (!migration.moved.empty())
        line += std::format(" ({}{})", migration.moved.front(), migration.moved.size() > 1 ? ", ..." : "");
    if (!migration.kept.empty())
        line += std::format("; kept {} that already exist in the new place, such as {}", migration.kept.size(), migration.kept.front());
    if (!migration.failure.empty())
        line += "; " + migration.failure;
    return line;
}
}
