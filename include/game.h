#pragma once
#include "config.h"
#include "table.h"
#include "types.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>

/// The game runs the English patch's code and data (include/a2c.h); set by setTextLanguage.
extern "C" bool smtEnglishText;

namespace smt {
struct InterruptMask;

/// Game memory at host address `address` (a 32-bit game pointer).
template <typename T>
T &at(GameAddr address) {
    return *reinterpret_cast<T *>(static_cast<std::uintptr_t>(address));
}

/// Game memory at `address` as bytes, for copies (a reference to one byte would make fortified copies abort).
inline u8 *getBytes(GameAddr address) { return reinterpret_cast<u8 *>(static_cast<std::uintptr_t>(address)); }

/// Host address of a host object in game memory.
inline GameAddr getGameAddress(const void *pointer) {
    return static_cast<GameAddr>(reinterpret_cast<std::uintptr_t>(pointer));
}

/// How long GameLoop runs: it ends after `limit` frames (0: no limit), when stop is requested or once `ended` is set.
/// The hooks are the GameLoop patch's calls into the runtime; null ones do nothing.
struct GameRun {
    u32 frames = 0;  ///< GameLoop frames finished
    u32 limit = 0;
    std::stop_token stop;
    bool ended = false;
    void (*endDraw)(u32 frame) = nullptr;  ///< after GameLoop's DrawSync of frame `frame` (from 1)
    void (*beforePadUpdate)() = nullptr;   ///< before GameLoop's padUpdate
    void (*endFrame)(u32 frame) = nullptr;  ///< at the end of GameLoop frame `frame` (from 1)
    /// The driver script (driver/driver.c) GameLoop runs; none when empty. Its other files (result.txt)
    /// are in the working directory.
    std::string script;
    std::array<std::FILE *, 4> driverFiles{};  ///< the driver's open files by descriptor
    /// The runtime's interrupt mask, which smtMaskInterrupts takes; none outside a game run (the replay).
    InterruptMask *interruptMask = nullptr;
};
/// The process's run state, set by the game thread before main starts.
GameRun &getGameRun();

/// Copies the disc's EXE, overlay and (English disc) patch bytes into the game data and writes its pointer words.
/// @return what is wrong with the disc files for the player, empty on success
std::string fillGameData(const std::filesystem::path &disc, bool english);
/// Writes every game block and image as records of u64 host address, u64 size and the bytes (`data check`).
/// @return what failed, empty on success
std::string writeGameData(const std::filesystem::path &file);

/// Host address of PS1 address `ps1` in a block that is always present (not an overlay); aborts on other addresses.
GameAddr findGameAddress(u32 ps1);
/// Host address of PS1 window address `ps1` in overlay `overlay`'s block; aborts when it has none there.
GameAddr findOverlayAddress(u32 ps1, s32 overlay);
/// The integer entry of the game function named `name` in the IDB; aborts when there is none.
GameEntry findGameEntry(std::string_view name);
/// The game data block named `name` (smtTable_blocks), or null when the build has none.
const GameBlock *findGameBlock(std::string_view name);
/// A NUL-terminated game string at `address`, at most `limit` bytes.
std::string_view getGameString(GameAddr address, u32 limit = 256);

/// Whether the disc files in `disc` are the English patch disc's (its EXE reserves the patch's heap block).
bool isEnglishDisc(const std::string &disc);
/// Sets the text language (smtEnglishText) from the disc and language.text before the game starts.
/// @return an error message when the disc needs English and the build has no English patch, else empty
std::string setTextLanguage(const std::string &disc, TextLanguage text);
}
