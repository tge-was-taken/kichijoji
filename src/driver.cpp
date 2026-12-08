// The driver's files (driver/driver_io.h, src/driver_file.c): script.txt is the --script file, other names are in the
// working directory, as PCSX-Redux's PCdrv root holds both.
#include "game.h"
#include "log.h"
#include "memory.h"
#include <string_view>

namespace {
constexpr std::string_view scriptName = "script.txt";

std::FILE *getFile(smt::s32 fd) {
    const auto &files = smt::getGameRun().driverFiles;
    return fd >= 0 && static_cast<std::size_t>(fd) < files.size() ? files[fd] : nullptr;
}
}

/// Opens the driver's file `name` (a game address), for writing from empty when `create` is set.
/// @return its descriptor, or -1
extern "C" smt::s32 smtOpenDriverFile(smt::u32 name, smt::u32 create) {
    smt::GameRun &run = smt::getGameRun();
    const std::string_view text = smt::getGameString(name);
    const std::string path = text == scriptName ? run.script : std::string(text);
    for (std::size_t fd = 0; fd < run.driverFiles.size(); ++fd) {
        if (run.driverFiles[fd])
            continue;
        run.driverFiles[fd] = std::fopen(path.c_str(), create ? "wb" : "rb");
        if (!run.driverFiles[fd]) {
            logError("%s: can't open %s", __func__, path.c_str());
            return -1;
        }
        return static_cast<smt::s32>(fd);
    }
    logError("%s: no free descriptor for %s", __func__, path.c_str());
    return -1;
}

extern "C" void smtCloseDriverFile(smt::s32 fd) {
    if (std::FILE *file = getFile(fd)) {
        std::fclose(file);
        smt::getGameRun().driverFiles[fd] = nullptr;
    }
}

/// @return the bytes read into game address `buffer`, or -1
extern "C" smt::s32 smtReadDriverFile(smt::s32 fd, smt::u32 buffer, smt::u32 size) {
    std::FILE *file = getFile(fd);
    return file ? static_cast<smt::s32>(std::fread(smt::getBytes(buffer), 1, size, file)) : -1;
}

/// Writes `size` bytes at game address `buffer` and flushes them, so a crash keeps every result line.
extern "C" void smtWriteDriverFile(smt::s32 fd, smt::u32 buffer, smt::u32 size) {
    if (std::FILE *file = getFile(fd)) {
        std::fwrite(smt::getBytes(buffer), 1, size, file);
        std::fflush(file);
    }
}

/// Whether `address` lies in the game data section.
extern "C" smt::u32 smtIsGameAddress(smt::u32 address) {
    const std::span<smt::u8> section = smt::getGameSection();
    return address - smt::getGameAddress(section.data()) < section.size();
}

/// The driver's exit: GameLoop ends after this frame.
extern "C" void smtEndRun() { smt::getGameRun().ended = true; }
