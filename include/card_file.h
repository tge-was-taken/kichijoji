#pragma once
#include "types.h"
#include <filesystem>
#include <span>
#include <string>

namespace smt {
/// File operations of the card store and setup, implemented per platform (card_file_posix.cpp, card_file_windows.cpp).
/// Each returns false and sets `error` ("call: reason") on failure.

/// Creates or truncates `file` and writes `bytes`; the data may still be in the system cache.
bool writeFile(const std::filesystem::path &file, std::span<const u8> bytes, std::string &error);
/// Forces the file's data to the disk.
bool syncFile(const std::filesystem::path &file, std::string &error);
/// Replaces `to` with `from` in one step, and forces the change to the disk (POSIX: rename, then fsync of the folder;
/// Windows: MoveFileExW with MOVEFILE_WRITE_THROUGH).
bool replaceFile(const std::filesystem::path &from, const std::filesystem::path &to, std::string &error);

enum class LockResult : u8 { acquired, busy, failed };

/// An exclusive lock on a file for the life of the object, or until the process ends.
class FileLock {
public:
    FileLock() = default;
    FileLock(const FileLock &) = delete;
    FileLock &operator=(const FileLock &) = delete;
    ~FileLock();
    /// Creates the file when needed. `busy`: another holder has it.
    LockResult acquire(const std::filesystem::path &file, std::string &error);

private:
    std::intptr_t handle = -1;
};
}
