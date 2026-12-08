#pragma once
#include "card_store.h"
#include "save_state.h"
#include <mutex>

namespace smt {
inline constexpr u32 autosaveVersion = 1;
inline constexpr u32 autosaveHeaderSize = 36;
inline constexpr const char *autosaveFileName = "autosave.auto";
/// savCardData_t: the record the game writes to a card file.
inline constexpr u32 autosaveRecordSize = 0x1A80;

/// The autosave file of `record`: a header (magic, format version, game id, record size, CRC-32 of the record), then
/// the record.
std::vector<u8> encodeAutosaveFile(std::span<const u8> record);
/// The first failed check of an autosave file, empty when it is sound.
std::string checkAutosaveFile(std::span<const u8> bytes);

/// The autosave: one file beside the memory card, written and checked as the card is (CardStore, no backups).
class AutosaveSlot {
public:
    /// An empty path: no slot.
    explicit AutosaveSlot(std::filesystem::path file);
    AutosaveSlot(const AutosaveSlot &) = delete;
    AutosaveSlot &operator=(const AutosaveSlot &) = delete;
    bool isAvailable() const { return !file.empty(); }
    /// Starts writing `record` on the worker thread. A failure is logged and kept for takeNotice.
    /// @return false when another copy of the game holds the file
    bool save(std::vector<u8> record);
    /// Writes that have succeeded so far. Game thread.
    u32 getWrites();
    /// Waits for a write in progress, then returns the writes. Game thread.
    u32 waitWrites();
    /// A write is in progress. Game thread.
    bool isWriting();
    /// Reads and checks the file; the record goes to `record` when ready.
    SlotState load(std::span<u8> record);
    /// The text for the player of the last write failure, empty when none.
    std::string takeNotice();

    /// --load-autosave: the title has yet to load the autosave. Game thread.
    bool loadAtBoot = false;

private:
    std::filesystem::path file;
    CardStore store;
    std::mutex noticeLock;
    std::string notice;
    bool writing = false;
    u32 writes = 0;
};
}
