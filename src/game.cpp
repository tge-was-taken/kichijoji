#include "log.h"
#include "functions.h"
#include "game.h"
#include "vblank.h"
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>

/// The text language the game runs in (include/a2c.h), set before it starts.
extern "C" {
bool smtEnglishText = false;
}

namespace smt {
std::string fillGameData(const std::filesystem::path &disc, bool english) {
    for (u32 i = 0; i < smtTable_fillCount; ++i) {
        const DataFill &fill = smtTable_fills[i];
        if (fill.english && !english)
            continue;
        const std::filesystem::path path = disc / getName(fill.file);
        std::ifstream file(path, std::ios::binary);
        file.seekg(fill.fileOffset);
        file.read(reinterpret_cast<char *>(getBytes(fill.image)), fill.size);
        if (!file)
            return "The game file " + path.string() + " is missing or too short. Set up the game files again.";
        const DataFixup *fixups = reinterpret_cast<const DataFixup *>(static_cast<std::uintptr_t>(fill.fixups));
        for (u32 j = 0; j < fill.fixupCount; ++j)
            std::memcpy(getBytes(fill.image + fixups[j].offset), &fixups[j].value, sizeof(u32));
    }
    for (u32 i = 0; english && i < smtTable_englishFixupCount; ++i) {
        const EnglishFixup &fixup = smtTable_englishFixups[i];
        std::memcpy(getBytes(fixup.image + fixup.offset), &fixup.value, sizeof(u32));
    }
    for (u32 i = 0; i < smtTable_fillCount; ++i) {
        const DataFill &fill = smtTable_fills[i];
        if (fill.block && (english || !fill.english))
            std::memcpy(getBytes(fill.block), getBytes(fill.image), fill.size);
    }
    return {};
}

std::string writeGameData(const std::filesystem::path &path) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    auto write = [&](u32 host, u32 size) {
        const u64 header[2] = {host, size};
        file.write(reinterpret_cast<const char *>(header), sizeof header);
        file.write(reinterpret_cast<const char *>(getBytes(host)), size);
    };
    for (u32 i = 0; i < smtTable_blockCount; ++i)
        write(smtTable_blocks[i].host, smtTable_blocks[i].size);
    for (u32 i = 0; i < smtTable_fillCount; ++i)
        if (smtTable_fills[i].block)
            write(smtTable_fills[i].image, smtTable_fills[i].size);
    return file ? std::string() : std::format("{}: can't write {}", __func__, path.string());
}

GameAddr findGameAddress(u32 ps1) {
    for (u32 i = 0; i < smtTable_blockCount; ++i) {
        const GameBlock &block = smtTable_blocks[i];
        if (block.overlay < 0 && ps1 - block.game < block.size)
            return block.host + (ps1 - block.game);
    }
    logError("%s: %08x is in no block", __func__, ps1);
    std::abort();
}

const GameBlock *findGameBlock(std::string_view name) {
    for (u32 i = 0; i < smtTable_blockCount; ++i)
        if (getName(smtTable_blocks[i].name) == name)
            return &smtTable_blocks[i];
    return nullptr;
}

GameAddr findOverlayAddress(u32 ps1, s32 overlay) {
    for (u32 i = 0; i < smtTable_blockCount; ++i) {
        const GameBlock &block = smtTable_blocks[i];
        if (block.overlay == overlay && ps1 - block.game < block.size)
            return block.host + (ps1 - block.game);
    }
    logError("%s: %08x is in no block of overlay %d", __func__, ps1, overlay);
    std::abort();
}

GameEntry findGameEntry(std::string_view name) {
    for (u32 i = 0; i < smtTable_functionCount; ++i)
        if (name == getName(smtTable_functions[i].name) && smtTable_functions[i].call)
            return reinterpret_cast<GameEntry>(static_cast<std::uintptr_t>(smtTable_functions[i].call));
    logError("%s: no function %.*s", __func__, static_cast<s32>(name.size()), name.data());
    std::abort();
}

bool isEnglishDisc(const std::string &disc) {
    // str_DungeonSleep+4 (80010840): the size InitGame's English tail allocates, text on the Japanese disc.
    constexpr std::streamoff offset = 0x800 + 0x840;
    constexpr u32 englishWord = 0x8000;
    std::ifstream exe(disc + "/SLPS_031.70", std::ios::binary);
    u8 bytes[4] = {};
    exe.seekg(offset);
    exe.read(reinterpret_cast<char *>(bytes), sizeof bytes);
    return exe && (bytes[0] | bytes[1] << 8 | bytes[2] << 16 | static_cast<u32>(bytes[3]) << 24) == englishWord;
}

std::string setTextLanguage(const std::string &disc, TextLanguage text) {
    const bool english = isEnglishDisc(disc);
    if (text != TextLanguage::automatic && (text == TextLanguage::english) != english)
        logWarning("%s: language.text is %s, but the disc is the %s one, so the text is %s", __func__,
            text == TextLanguage::english ? "english" : "japanese", english ? "English patch" : "Japanese",
            english ? "English" : "Japanese");
#ifndef SMT_ENGLISH
    if (english)
        return "The disc in " + disc + " is the English patch disc, but this build has no English patch. Use the Japanese disc.";
#endif
    smtEnglishText = english;
    logInfo("text language: %s", english ? "English" : "Japanese");
    return {};
}

std::string_view getGameString(GameAddr address, u32 limit) {
    const char *text = &at<char>(address);
    u32 length = 0;
    while (length < limit && text[length])
        ++length;
    return {text, length};
}
}

namespace smt {
GameRun &getGameRun() {
    static GameRun run;
    return run;
}
}

extern "C" void smtMaskInterrupts(void) {
    if (smt::InterruptMask *mask = smt::getGameRun().interruptMask)
        mask->lock();
}

extern "C" void smtUnmaskInterrupts(void) {
    if (smt::InterruptMask *mask = smt::getGameRun().interruptMask)
        mask->unlock();
}

extern "C" [[noreturn]] void smtMissingCall(const char *name);
/// _SsInit's SPU register writes (the _SsInit patch row); the spu natives define it, programs without them abort.
extern "C" [[gnu::weak]] void spuSetCommonWords(smt::u32) { smtMissingCall(__func__); }

/// Retry battle's snapshot (snapshot.cpp); programs without the runtime (the replay) abort.
extern "C" [[gnu::weak]] void smtTakeBattleSnapshot() { smtMissingCall(__func__); }
extern "C" [[gnu::weak]] void smtRestoreBattleSnapshot() { smtMissingCall(__func__); }
/// Save states (save_state.cpp, card.cpp): programs without the runtime have no slot.
extern "C" [[gnu::weak]] smt::u32 smtUpdateSaveState() { return 0; }
extern "C" [[gnu::weak]] void smtRequestSaveState(smt::u32) {}
extern "C" [[gnu::weak]] smt::u32 smtGetSaveStateCount(smt::u32) { return 0; }
extern "C" [[gnu::weak]] smt::u32 smtIsCardBusy() { return 0; }
/// Autosave (autosave.cpp): programs without the runtime have no file.
extern "C" [[gnu::weak]] smt::u32 smtCanAutosave() { return 0; }
extern "C" [[gnu::weak]] void smtWriteAutosave(const smt::u8 *, smt::u32) {}
extern "C" [[gnu::weak]] smt::u32 smtReadAutosave(smt::u8 *, smt::u32) { return 0; }
extern "C" [[gnu::weak]] smt::u32 smtGetAutosaveWrites() { return 0; }
extern "C" [[gnu::weak]] smt::u32 smtIsAutosaveWriting() { return 0; }
extern "C" [[gnu::weak]] smt::u32 smtIsAutosaveBootPending() { return 0; }
extern "C" [[gnu::weak]] void smtEndAutosaveBoot(smt::u32) {}
/// The options screen's port pages (options.cpp): programs without the runtime show the game's page only.
extern "C" [[gnu::weak]] smt::u32 smtOpenOptions(smt::u32) { return 0; }
extern "C" [[gnu::weak]] void smtUpdateOptions(smt::s32, smt::s32, smt::s32, smt::u32) {}
extern "C" [[gnu::weak]] void smtSetMessageSpeed(smt::u32) {}
extern "C" [[gnu::weak]] void smtCloseOptions() {}
extern "C" [[gnu::weak]] smt::s32 smtGetOptionsPage() { return 0; }
extern "C" [[gnu::weak]] smt::s32 smtGetOptionsRow() { return -1; }
extern "C" [[gnu::weak]] smt::s32 smtGetOptionsValue() { return -1; }
extern "C" [[gnu::weak]] void smtToggleScreenMode() {}
extern "C" [[gnu::weak]] smt::u32 smtSetSetting(const char *) { return 0; }
/// The device loss of the driver's losedevice (gpu.cpp): programs without the runtime have no device.
extern "C" [[gnu::weak]] void smtLoseGpuDevice() {}
/// The quit prompt (runtime.cpp): programs without the runtime never ask.
extern "C" [[gnu::weak]] smt::u32 smtIsQuitAsked() { return 0; }
extern "C" [[gnu::weak]] void smtAnswerQuit(smt::u32) {}
extern "C" [[gnu::weak]] void smtRequestClose() {}
/// Rumble (pad.cpp): programs without the runtime have no pad.
extern "C" [[gnu::weak]] void smtRumble(smt::u32, smt::u32) {}
/// The wide view of the 2D map and the frame art (gpu.cpp): programs without the renderer have none.
extern "C" [[gnu::weak]] smt::s32 smtGetWideMargin() { return 0; }
extern "C" [[gnu::weak]] void smtAddWideRange(smt::u32, smt::u32) {}
extern "C" [[gnu::weak]] void smtAddWidePanel(smt::u32, smt::u32) {}
extern "C" [[gnu::weak]] void smtAddWideSpreadRange(smt::u32, smt::u32) {}
extern "C" [[gnu::weak]] void smtAddWideFrameRange(smt::u32, smt::u32, smt::s32, smt::u32) {}
extern "C" [[gnu::weak]] void smtAddWideDraws(smt::u32, const smt::u32 *, smt::u32) {}
/// Near clipping of dropped polygons (near_clip.cpp): programs without the services draw none.
extern "C" [[gnu::weak]] smt::u32 smtClipNearPolygons(smt::u32, smt::u32, smt::u32, smt::u32, smt::u32, smt::u32 packet,
    smt::u32, smt::u32, smt::u32, smt::u32, smt::s32, smt::u32) {
    return packet;
}
extern "C" [[gnu::weak]] void smtSetNearHiddenArea(smt::u32, smt::u32) {}

/// GameLoop after its DrawSync, before the VSync wait.
extern "C" void smtEndDraw() {
    if (const smt::GameRun &run = smt::getGameRun(); run.endDraw)
        run.endDraw(run.frames + 1);
}

/// GameLoop before its padUpdate.
extern "C" void smtBeforePadUpdate() {
    if (const smt::GameRun &run = smt::getGameRun(); run.beforePadUpdate)
        run.beforePadUpdate();
}

/// Whether GameLoop runs the driver (a --script was given).
extern "C" smt::u32 smtHasScript() { return !smt::getGameRun().script.empty(); }

/// GameLoop's frame end (the GameLoop patch row): counts the frame.
/// @return nonzero when the run is over
extern "C" smt::u32 smtEndFrame() {
    smt::GameRun &run = smt::getGameRun();
    ++run.frames;
    if (run.endFrame)
        run.endFrame(run.frames);
    return (run.limit != 0 && run.frames >= run.limit) || run.ended || run.stop.stop_requested();
}
