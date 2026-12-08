#include "autosave.h"
#include "card.h"
#include "log.h"
#include "options.h"
#include "play.h"
#include "runtime.h"
#include <SDL3/SDL_stdinc.h>
#include <cstring>
#include <utility>

namespace smt {
namespace {
constexpr char autosaveMagic[8] = {'S', 'M', 'T', '1', 'A', 'U', 'T', 'O'};
constexpr char gameId[16] = "SLPS-03170";

u32 readU32(std::span<const u8> bytes, u32 offset) {
    u32 value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

void appendU32(std::vector<u8> &out, u32 value) {
    const u8 *bytes = reinterpret_cast<const u8 *>(&value);
    out.insert(out.end(), bytes, bytes + sizeof value);
}
}

std::vector<u8> encodeAutosaveFile(std::span<const u8> record) {
    std::vector<u8> out(autosaveMagic, autosaveMagic + sizeof autosaveMagic);
    appendU32(out, autosaveVersion);
    out.insert(out.end(), gameId, gameId + sizeof gameId);
    appendU32(out, static_cast<u32>(record.size()));
    appendU32(out, SDL_crc32(0, record.data(), record.size()));
    out.insert(out.end(), record.begin(), record.end());
    return out;
}

std::string checkAutosaveFile(std::span<const u8> bytes) {
    if (bytes.size() < autosaveHeaderSize)
        return "the file is " + std::to_string(bytes.size()) + " bytes, shorter than the header";
    if (std::memcmp(bytes.data(), autosaveMagic, sizeof autosaveMagic) != 0)
        return "the file is not an autosave";
    if (const u32 version = readU32(bytes, 8); version != autosaveVersion)
        return "format version " + std::to_string(version) + ", this build reads " + std::to_string(autosaveVersion);
    if (std::memcmp(bytes.data() + 12, gameId, sizeof gameId) != 0)
        return "the file is of another game";
    if (const u32 size = readU32(bytes, 28); size != autosaveRecordSize || size != bytes.size() - autosaveHeaderSize)
        return "the file is " + std::to_string(bytes.size()) + " bytes, the header says " +
            std::to_string(size + autosaveHeaderSize);
    if (SDL_crc32(0, bytes.data() + autosaveHeaderSize, autosaveRecordSize) != readU32(bytes, 32))
        return "the checksum is wrong";
    return {};
}

AutosaveSlot::AutosaveSlot(std::filesystem::path path)
    : file(std::move(path)), store(file, 0, checkAutosaveFile, "autosave file") {
    if (file.empty())
        return;
    store.onError = [this](const std::string &text) {
        std::lock_guard lock(noticeLock);
        notice = text;
    };
    if (!store.lock())
        logWarning("%s: %s is in use by another process, autosave is read only", __func__, file.string().c_str());
}

std::string AutosaveSlot::takeNotice() {
    std::lock_guard lock(noticeLock);
    return std::exchange(notice, {});
}

bool AutosaveSlot::save(std::vector<u8> record) {
    if (store.isReadOnly())
        return false;
    getWrites();
    writing = true;
    logInfo("autosave: %s", file.string().c_str());
    store.commit(encodeAutosaveFile(record));
    return true;
}

u32 AutosaveSlot::getWrites() {
    if (writing && !store.isCommitting()) {
        writing = false;
        if (store.finish())
            ++writes;
    }
    return writes;
}

u32 AutosaveSlot::waitWrites() {
    if (writing)
        store.finish();
    return getWrites();
}

bool AutosaveSlot::isWriting() {
    getWrites();
    return writing;
}

SlotState AutosaveSlot::load(std::span<u8> record) {
    if (file.empty())
        return SlotState::none;
    store.finish();
    const LoadedCard loaded = store.load();
    if (loaded.state == LoadState::missing)
        return SlotState::none;
    if (loaded.state == LoadState::damaged || record.size() != autosaveRecordSize) {
        logError("%s: the autosave is not loaded, %s", __func__, loaded.problem.c_str());
        return SlotState::damaged;
    }
    std::memcpy(record.data(), loaded.image.data() + autosaveHeaderSize, autosaveRecordSize);
    return SlotState::ready;
}
}

/// True when the game may write the autosave now: play.autosave is on, a card is configured, and neither the
/// options screen, a card command nor the last autosave's write is in progress (the game tries again next frame, so
/// it never waits for the write).
extern "C" smt::u32 smtCanAutosave(void) {
    using namespace smt;
    AutosaveSlot &autosave = getRuntime().autosave;
    return smtGetAutosave() && autosave.isAvailable() && !isOptionsOpen() && !isCardBusy() && !autosave.isWriting();
}

/// Writes `size` bytes of a savCardData_t record at `record` to the autosave file.
extern "C" void smtWriteAutosave(const smt::u8 *record, smt::u32 size) {
    smt::getRuntime().autosave.save(std::vector<smt::u8>(record, record + size));
}

/// Reads the autosave's record into `record`: 0 no file, 1 read, 2 damaged.
extern "C" smt::u32 smtReadAutosave(smt::u8 *record, smt::u32 size) {
    switch (smt::getRuntime().autosave.load(std::span<smt::u8>(record, size))) {
    case smt::SlotState::none: return 0;
    case smt::SlotState::ready: return 1;
    case smt::SlotState::damaged: break;
    }
    return 2;
}

/// True while an autosave file write is in progress.
extern "C" smt::u32 smtIsAutosaveWriting(void) {
    return smt::getRuntime().autosave.isWriting();
}

/// The driver's count of autosave files written. Waits for a write in progress so the count does not depend on disk speed.
extern "C" smt::u32 smtGetAutosaveWrites(void) {
    return smt::getRuntime().autosave.waitWrites();
}

/// True while --load-autosave waits for the title to load the autosave.
extern "C" smt::u32 smtIsAutosaveBootPending(void) {
    return smt::getRuntime().autosave.loadAtBoot;
}

/// The title has taken --load-autosave, whose smtReadAutosave gave `state`.
extern "C" void smtEndAutosaveBoot(smt::u32 state) {
    smt::getRuntime().autosave.loadAtBoot = false;
    using namespace smt;
    logInfo("%s: %s", __func__, state == 1 ? "loaded the autosave" : "no autosave loaded, the title stays");
}
