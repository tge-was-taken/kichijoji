#pragma once
#include "types.h"
#include <atomic>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace smt {
inline constexpr const char *notPs1DiscText = "This is not the PlayStation 1 disc. Use the Japanese PlayStation 1 "
    "disc of SMT1 (SLPS-03170).";
/// How much of its input setup has read, for the setup screen: a percent, or -1 when it is not reading.
struct ReadProgress {
    std::atomic<s32> percent{-1};
};

/// The extensions setup takes, for the file browser: the disc image, and the English patch.
constexpr const char *discExtensions = "cue;bin;iso;img;chd;ecm;zip;7z";
constexpr const char *patchExtensions = "xdelta;zip;7z";

enum class SetupFileKind : u8 { none, disc, patch };

/// Reads a disc image as raw 2352-byte or 2048-byte sectors: a .bin, .iso or .img, the bin a .cue names, a .chd (its
/// first track), an .ecm, or one of these in a .zip or .7z. `progress` may be null.
/// @return one sentence for the player on failure, empty on success
std::string readDiscImage(const std::filesystem::path &path, std::vector<u8> &bytes, ReadProgress *progress);
/// Reads the English patch: an .xdelta, or the .xdelta in a .zip or .7z.
/// @return one sentence for the player on failure, empty on success
std::string readPatchFile(const std::filesystem::path &path, std::vector<u8> &bytes);
/// @return patch for an .xdelta or an archive holding one and no disc image, none for an archive holding neither,
/// else disc
SetupFileKind getSetupFileKind(const std::filesystem::path &path);
/// @return the file a cue sheet names first, empty when there is none
std::string getCueImageName(std::string_view cue);

enum class EcmSectorType : u8 { modeOne = 1, modeTwoFormOne, modeTwoFormTwo };
/// Fills in what ECM leaves out of a 2352-byte sector of `type`: sync, mode, subheader copy, EDC and ECC. The address
/// (mode 1) and data must already be in place.
void rebuildEcmSector(std::span<u8, 2352> sector, EcmSectorType type);
/// @return the CD EDC (CRC) `edc` continued over `bytes`
u32 updateEdc(u32 edc, std::span<const u8> bytes);
}
