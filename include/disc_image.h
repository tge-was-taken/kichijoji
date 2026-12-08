#pragma once
#include "disc_file.h"
#include "types.h"
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace smt {
enum class DiscVersion : u8 { unknown, japanese, english };

/// A file of an ISO 9660 root directory.
struct ImageFile {
    u32 lba = 0;
    u32 size = 0;
    bool formTwo = false;  ///< mode 2 form 2 sectors (the movies)
};

/// A disc image in memory: raw 2352-byte mode 2 sectors (bin) or 2048-byte sectors (iso).
struct DiscImage {
    /// @return what is wrong with `bytes` as an image, empty when the root directory was read
    std::string open(std::vector<u8> bytes);
    /// @return the bytes of a form 1 file, or empty when there is no such file
    std::vector<u8> readFile(const std::string &name) const;
    /// @return `count` raw sectors from `lba` without sync and header (2336 bytes each); needs a raw image
    std::vector<u8> readModeTwoSectors(u32 lba, u32 count) const;

    std::vector<u8> bytes;
    bool raw = false;
    std::map<std::string, ImageFile> files;
};

/// What setup was given: a disc image (see readDiscImage) and an optional English patch (see readPatchFile).
struct SetupInput {
    std::filesystem::path image;
    std::filesystem::path patch;
    bool allowUnknownDisc = false;  ///< go on with a disc that matches no known copy (no patch only)
};

/// A file setup writes: its size there and its SHA-256 on each version, empty where the version has no such file.
struct InstalledFile {
    std::string_view name;
    u64 bytes;
    std::string_view japanese;
    std::string_view english;
};

inline constexpr const char *unknownDiscText = "This disc isn't a known copy of SMT1 (PlayStation 1), so the game may "
    "not work. Use an unchanged copy of the Japanese disc (SLPS-03170).";

/// @return the bin a cue sheet names (its first FILE), or `path` when it is not a cue sheet
std::filesystem::path getImageOfCue(const std::filesystem::path &path);
/// @return the version of a whole data track by its SHA-256 (the redump Japanese disc, or it with the English patch)
DiscVersion getImageVersion(std::span<const u8> bytes);
/// @return every file setup writes for any version
std::span<const InstalledFile> getInstalledFiles();
/// @return the bytes setup writes at most
u64 getInstallBytes();
/// Hashes the files of `files` that `version` has, as they are in `folder`.
/// @return the first one that is missing or differs, empty when all match
std::string findChangedFile(const std::filesystem::path &folder, std::span<const InstalledFile> files, DiscVersion version);
/// @return the version by the boot EXE's and DATA.BIN's hashes
DiscVersion getDiscVersion(std::span<const u8> exe, std::span<const u8> dataBin);
/// @return DATA.BIN entry 10 of the English disc decrypted: the patch the English EXE loads to 801281B8
std::vector<u8> decryptEnglishPatch(std::span<const u8> exe, std::span<const u8> dataBin);
/// Reads the image, applies the patch when given, checks the version and writes the disc files and manifest.tsv
/// into `output` as `build disc` does.
/// @return one sentence for the player on failure, empty on success; `version` is set on success
std::string extractDisc(const SetupInput &input, const std::filesystem::path &output, DiscVersion &version,
    ReadProgress *progress = nullptr);
}
