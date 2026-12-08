#pragma once
#include <filesystem>
#include <string>

namespace smt {
/// The folders of the user's files: settings in `config`, logs/ in `state`, saves/ and the disc files in `data`.
struct DataFolders {
    std::filesystem::path data, config, state;
};

/// Moves the files of the port's old name (smt1) to the new folders and names: an old folder is renamed when the new
/// one is missing, else merged. Per file, a missing one moves; one that exists is kept and the old one stays. Old lock
/// files are deleted when not held.
/// @return one line naming what moved and the first failure, empty when there was nothing to move
std::string migrateOldData(const DataFolders &old, const DataFolders &folders);
}
