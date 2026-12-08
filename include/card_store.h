#pragma once
#include "card_file.h"
#include <atomic>
#include <functional>
#include <thread>
#include <vector>

namespace smt {
/// The first failed check of a card image (size, header, directory checksums, chains), empty when it is sound.
std::string checkCardImage(std::span<const u8> image);

enum class CommitStep : u8 { writeTmp, flushTmp, rotateBackups, replace, afterReplace };
/// Test hook: returns true to stop the commit before `step`, as a crash would. `index` counts the operations of
/// rotateBackups.
using CommitFault = std::function<bool(CommitStep step, u32 index)>;

enum class LoadState : u8 { missing, loaded, damaged };
struct LoadedCard {
    LoadState state = LoadState::missing;
    std::vector<u8> image;
    std::string problem;  ///< damaged: the failed check and the path
};

/// Returns the first failed check of a file's bytes, empty when they are sound.
using FileCheck = std::function<std::string(std::span<const u8> bytes)>;

/// An image file on disk (the memory card, by default): lock, load with recovery, and commits on a worker thread.
/// Commits write a tmp file, flush it, keep the previous file as a backup and replace the file atomically.
class CardStore {
public:
    /// `label` names the file in error text ("memory card file").
    CardStore(std::filesystem::path file, u32 backupCount, FileCheck check = checkCardImage,
        std::string label = "memory card file");
    ~CardStore();
    CardStore(const CardStore &) = delete;
    CardStore &operator=(const CardStore &) = delete;
    /// Takes the lock file; false when another process holds it (the store is then read only).
    bool lock();
    bool isReadOnly() const { return readOnly; }
    /// Validates the file, using the tmp file of an interrupted commit when the file is missing or damaged. A read
    /// only store changes nothing on disk.
    LoadedCard load();
    /// Starts writing `image` on the worker thread, after the previous commit has ended.
    void commit(std::vector<u8> image);
    /// As commit, with the image made by `build` on the worker thread.
    void commit(std::function<std::vector<u8>()> build);
    bool isCommitting() const { return worker.joinable() && !done; }
    /// Waits for the running commit; false when it failed.
    bool finish();
    /// Moves the damaged file aside and puts the newest sound backup in its place. Returns the backup's path, or an
    /// empty path with `error` set.
    std::filesystem::path restoreBackup(std::string &error);
    bool hasBackup() const;
    std::filesystem::path getBackupPath(u32 index) const;
    std::filesystem::path getTmpPath() const;
    std::filesystem::path getLockPath() const;
    /// Called on the worker thread with the text of a failed commit.
    std::function<void(const std::string &)> onError;
    CommitFault fault;

private:
    enum class Rotation : u8 { done, stopped, failed };
    bool runCommit(const std::vector<u8> &image);
    Rotation rotateBackups();
    bool readFile(const std::filesystem::path &path, std::vector<u8> &bytes) const;
    std::filesystem::path file;
    u32 backupCount;
    FileCheck check;
    std::string label;
    FileLock fileLock;
    bool readOnly = false;
    std::thread worker;
    std::atomic<bool> done{true};
    std::atomic<bool> succeeded{true};
};
}
