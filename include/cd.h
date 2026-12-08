#pragma once
#include "types.h"
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <string_view>
#include <vector>

namespace smt {
inline constexpr u32 sectorSize = 2048;
/// A raw mode 2 sector after its sync and header: subheader, data and error codes (the movies).
inline constexpr u32 modeTwoSectorSize = 2336;

/// A file of the disc image directory.
struct DiscFile {
    std::string name;
    u32 lba = 0;
    u32 size = 0;
    u32 sectorBytes = sectorSize;  ///< bytes per sector in the extracted file: sectorSize or modeTwoSectorSize
};

/// A disc file's bytes in memory, set by the loader thread; `loaded` publishes them.
struct LoadedFile {
    std::shared_ptr<const std::vector<u8>> bytes;
    std::atomic<bool> loaded{false};
};

/// The disc: files listed in build/disc/manifest.tsv, read in whole sectors. A read completes at once: from memory
/// once the loader thread has read the file, from the file before that.
struct Cd {
    /// Lists the files of `disc`; with no manifest the disc is empty.
    explicit Cd(const std::filesystem::path &disc);
    /// Checks only that each file exists, so modded files of another size or content still load.
    /// @return what is wrong with the disc folder (no manifest or a file missing), empty when fine
    std::string check() const;
    /// @return the file named `name` (with or without a leading backslash and a ";1" suffix), or null
    const DiscFile *findFile(std::string_view name) const;
    /// Reads `sectors` sectors at `lba` into game memory at `destination`; a sector no file holds fails the read.
    void read(u32 lba, u32 sectors, GameAddr destination);
    /// @return all sectors of a file extracted in modeTwoSectorSize sectors; aborts when it is missing
    std::shared_ptr<const std::vector<u8>> readModeTwoFile(const DiscFile &file) const;
    /// @return 0 when the last read is done, -1 when it failed
    s32 getRemaining() const;
    /// Starts the thread that reads every file into memory, so reads on the game thread wait on no disk.
    void startLoading();

    std::filesystem::path directory;
    std::vector<DiscFile> files;
    bool failed = false;

private:
    std::unique_ptr<LoadedFile[]> loadedFiles;  ///< by index in files
    std::jthread loader;
};

/// Minute, second and frame (BCD in a DslLOC) to a sector number from the disc start, and back.
u32 getSectorOfPosition(u8 minute, u8 second, u8 frame);
void getPosition(u32 sector, u8 &minute, u8 &second, u8 &frame);
}
