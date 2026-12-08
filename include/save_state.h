#pragma once
#include "card_store.h"
#include "snapshot.h"
#include <atomic>
#include <chrono>
#include <mutex>

namespace smt {
inline constexpr u32 saveStateVersion = 1;
inline constexpr u32 saveStateHeaderSize = 40;
inline constexpr const char *saveStateFileName = "savestate.state";

/// The save state file of `snapshot`: a header (magic, format version, layout check, game id, payload size, CRC-32 of
/// the payload), then the snapshot's parts.
std::vector<u8> encodeSaveStateFile(const GameSnapshot &snapshot);
/// The first failed check of a save state file's header and checksum, empty when it is sound.
std::string checkSaveStateFile(std::span<const u8> bytes);
/// Reads a file checkSaveStateFile accepted into `snapshot`; returns the problem when the payload does not parse.
std::string decodeSaveStateFile(std::span<const u8> bytes, GameSnapshot &snapshot);

enum class SlotState : u8 { none, damaged, ready };

/// The save state slot: one file beside the memory card, written and checked as the card is (CardStore, no backups).
class SaveStateSlot {
public:
    /// An empty path: no slot.
    explicit SaveStateSlot(std::filesystem::path file);
    SaveStateSlot(const SaveStateSlot &) = delete;
    SaveStateSlot &operator=(const SaveStateSlot &) = delete;
    bool isAvailable() const { return !file.empty(); }
    const std::filesystem::path &getFile() const { return file; }
    /// Starts writing `snapshot`, encoded on the worker thread. A failure is logged and kept for takeNotice.
    /// @return false when another copy of the game holds the file
    bool save(GameSnapshot snapshot);
    /// Writes that have succeeded so far. Game thread.
    u32 getWrites();
    /// Reads and checks the file into `snapshot`; a damaged file is logged and kept for takeNotice.
    SlotState load(GameSnapshot &snapshot);
    /// The text for the player of the last failure, empty when none.
    std::string takeNotice();
    /// The first line of the last load's problem, for the on-screen notice.
    std::string getLoadProblem() const { return loadProblem; }

private:
    void setNotice(const std::string &text);
    std::filesystem::path file;
    CardStore store;
    std::mutex noticeLock;
    std::string notice;
    std::string loadProblem;
    bool writing = false;
    u32 writes = 0;
};

/// A save state hotkey's request, from the window or the driver to the game thread's next frame start; the values
/// match driver/driver_io.h's STATE_REQUEST_ values.
enum class StateRequest : u8 { none, save, load };

/// A line of text shown over the picture for a few seconds: save state results. Any thread.
struct ScreenNotice {
    void show(std::string line);
    /// The line while it shows, else empty.
    std::string get();

    std::mutex lock;
    std::string text;
    std::chrono::steady_clock::time_point until;
};

/// The driver's save state counts, in the order of driver/driver_io.h's STATE_COUNT_ values.
enum class StateCount : u32 { taken, loaded, refused, writes };

/// Save state counts for the driver: states taken, states loaded, requests refused.
struct SaveStateCounts {
    std::atomic<u32> taken{0}, loaded{0}, refused{0};
};

struct Runtime;
/// Refuses a pending request with a notice, where the game thread runs no GameLoop frame start (movies).
void refuseStateRequest(Runtime &runtime, const char *reason);
}
