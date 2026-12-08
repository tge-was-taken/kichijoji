#pragma once
#include "card_store.h"
#include "types.h"
#include <array>
#include <memory>
#include <mutex>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace smt {
inline constexpr u32 cardBlocks = 16;
inline constexpr u32 cardBlockSize = 8192;
inline constexpr u32 cardFrameSize = 128;
inline constexpr u32 cardSize = cardBlocks * cardBlockSize;
inline constexpr u32 cardNameSize = 21;

/// Results of the card calls (libmcrd's event codes); ioError: the image file could not be written (or the card is
/// read only); damaged: the image file failed validation, which the game sees as a card error.
enum class CardResult : u8 { ok, noCard, newCard, notFormatted, noFile, exists, full, badRange, ioError, damaged };

/// One file of the card directory.
struct CardEntry {
    std::string name;
    u32 size = 0;        ///< bytes, a multiple of the block size
    u32 firstBlock = 0;  ///< 1-15
};

/// A 128 KiB PS1 memory card image: block 0 holds the directory, one 128-byte frame per block 1-15. The image is
/// loaded from a file and validated; every change is committed to the file on a worker thread (CardStore). A card
/// with no path is not inserted; a file that fails validation is a damaged card, never an unformatted one.
struct Card {
    /// An empty path leaves the card out.
    explicit Card(std::filesystem::path file, u32 backupCount = 5);
    ~Card();
    Card(const Card &) = delete;
    Card &operator=(const Card &) = delete;
    bool isInserted() const { return inserted; }
    bool isDamaged() const { return damaged; }
    /// Another process has the card: reads work, every change returns ioError.
    bool isReadOnly() const { return store.isReadOnly(); }
    /// The failed check and the file path of a damaged card, empty otherwise.
    const std::string &getProblem() const { return problem; }
    /// MemCardExist: nonzero until the game has accepted the card (a new card), then checks it is formatted.
    CardResult checkExists();
    /// MemCardAccept: notFormatted, else newCard the first time after the card was inserted, then ok.
    CardResult accept();
    bool isFormatted() const;
    /// Erases everything and writes the header and an empty directory.
    CardResult format();
    std::vector<CardEntry> getEntries() const;
    /// Creates a file of `blocks` blocks.
    CardResult createFile(std::string_view name, u32 blocks);
    CardResult deleteFile(std::string_view name);
    /// Reads or writes inside the file's blocks. A change starts a commit; its result is finishCommit's.
    CardResult read(std::string_view name, u32 offset, std::span<u8> bytes) const;
    CardResult write(std::string_view name, u32 offset, std::span<const u8> bytes);
    bool isCommitting() const { return store.isCommitting(); }
    /// Waits for the commit of the last change. When it failed, the image goes back to what it was before and the
    /// result is ioError.
    CardResult finishCommit();
    /// A damaged card: puts the newest sound backup in the file's place and loads it. False sets getProblem's text
    /// to the reason.
    bool restoreBackup();
    bool hasBackup() const { return store.hasBackup(); }
    /// The text for the player of a failed commit, once until a commit succeeds; empty when none.
    std::string takeNotice();
    CardStore &getStore() { return store; }
    const std::filesystem::path &getFile() const { return file; }

private:
    const CardEntry *findEntry(std::string_view name, std::vector<CardEntry> &entries) const;
    std::vector<u32> getChain(u32 firstBlock) const;
    void writeFrame(u32 block, u8 state, u32 size, u32 next, std::string_view name);
    void loadFile();
    /// Starts the commit of the image after a change; `before` is the image the change started from.
    CardResult commit(std::vector<u8> before);
    CardResult checkWritable() const;
    /// Ends the running commit; a failed one puts the image back.
    void settle();
    std::filesystem::path file;
    CardStore store;
    bool inserted = false;
    bool damaged = false;
    bool isNew = true;  ///< not accepted since it was inserted
    std::string problem;
    std::vector<u8> image;
    std::vector<u8> beforeCommit;  ///< the image the running commit's change started from
    bool commitStarted = false;
    CardResult failedResult = CardResult::ok;  ///< a failed commit, until finishCommit reports it
    std::mutex noticeLock;
    std::string notice;
    bool noticeShown = false;
};

/// A libmcrd command was issued and MemCardSync has not reported it yet.
bool isCardBusy();
}
