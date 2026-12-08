#include "card.h"
#include "log.h"
#include "game.h"
#include "native_cpp.h"
#include "runtime.h"
#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace smt {
namespace {
constexpr u8 stateFirst = 0x51, stateMiddle = 0x52, stateLast = 0x53, stateFree = 0xA0, stateDeleted = 0xA1;
constexpr u16 noNext = 0xFFFF;

u8 getChecksum(std::span<const u8> frame) {
    u8 sum = 0;
    for (u32 i = 0; i < cardFrameSize - 1; ++i)
        sum ^= frame[i];
    return sum;
}
}

Card::Card(std::filesystem::path path, u32 backupCount) : file(std::move(path)), store(file, backupCount) {
    if (file.empty())
        return;
    image.assign(cardSize, 0);
    inserted = true;
    store.onError = [this](const std::string &text) {
        std::lock_guard lock(noticeLock);
        if (!noticeShown)
            notice = text;
        noticeShown = true;
    };
    if (!store.lock()) {
        logWarning("%s: %s is in use by another process, the card is read only", __func__, file.string().c_str());
        std::lock_guard lock(noticeLock);
        notice = "Another copy of the game is using the memory card " + file.string() +
            "\nThis copy can load the card but not save to it.";
        noticeShown = true;
    }
    loadFile();
}

Card::~Card() { store.finish(); }

void Card::loadFile() {
    LoadedCard loaded = store.load();
    damaged = false;
    problem.clear();
    isNew = true;
    if (loaded.state == LoadState::loaded) {
        image = std::move(loaded.image);
    } else if (loaded.state == LoadState::damaged) {
        damaged = true;
        problem = std::move(loaded.problem);
        // Showing it as a blank card would get it formatted, which overwrites the file.
        logError("%s: the card file is damaged, %s", __func__, problem.c_str());
    } else {
        image.assign(cardSize, 0);
    }
}

bool Card::restoreBackup() {
    if (!damaged)
        return false;
    std::string error;
    const std::filesystem::path backup = store.restoreBackup(error);
    if (backup.empty()) {
        logError("%s: %s", __func__, error.c_str());
        problem = file.string() + ": restoring a backup failed: " + error;
        return false;
    }
    logInfo("%s: restored %s", __func__, backup.string().c_str());
    loadFile();
    return !damaged;
}

std::string Card::takeNotice() {
    std::lock_guard lock(noticeLock);
    return std::exchange(notice, {});
}

CardResult Card::checkExists() {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    return isNew ? CardResult::newCard : CardResult::ok;
}

CardResult Card::accept() {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    const bool wasNew = std::exchange(isNew, false);
    if (!isFormatted())
        return CardResult::notFormatted;
    return wasNew ? CardResult::newCard : CardResult::ok;
}

bool Card::isFormatted() const { return inserted && image[0] == 'M' && image[1] == 'C'; }

CardResult Card::checkWritable() const {
    if (damaged)
        return CardResult::damaged;
    return store.isReadOnly() ? CardResult::ioError : CardResult::ok;
}

void Card::settle() {
    if (!commitStarted)
        return;
    commitStarted = false;
    if (store.finish()) {
        std::lock_guard lock(noticeLock);
        noticeShown = false;
        return;
    }
    image = std::move(beforeCommit);
    failedResult = CardResult::ioError;
}

CardResult Card::finishCommit() {
    settle();
    return std::exchange(failedResult, CardResult::ok);
}

CardResult Card::commit(std::vector<u8> before) {
    settle();
    beforeCommit = std::move(before);
    commitStarted = true;
    store.commit(image);
    return CardResult::ok;
}

void Card::writeFrame(u32 block, u8 state, u32 size, u32 next, std::string_view name) {
    std::span<u8> frame(image.data() + block * cardFrameSize, cardFrameSize);
    std::ranges::fill(frame, 0);
    frame[0] = state;
    std::memcpy(&frame[4], &size, 4);
    const u16 link = static_cast<u16>(next);
    std::memcpy(&frame[8], &link, 2);
    std::memcpy(&frame[10], name.data(), std::min<std::size_t>(name.size(), cardNameSize - 1));
    frame[cardFrameSize - 1] = getChecksum(frame);
}

CardResult Card::format() {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    settle();
    if (const CardResult writable = checkWritable(); writable != CardResult::ok)
        return writable;
    std::vector<u8> backup = image;
    std::ranges::fill(image, 0);
    image[0] = 'M';
    image[1] = 'C';
    image[cardFrameSize - 1] = getChecksum({image.data(), cardFrameSize});
    for (u32 block = 1; block < cardBlocks; ++block)
        writeFrame(block, stateFree, 0, noNext, "");
    return commit(std::move(backup));
}

std::vector<CardEntry> Card::getEntries() const {
    std::vector<CardEntry> entries;
    if (!isFormatted())
        return entries;
    for (u32 block = 1; block < cardBlocks; ++block) {
        const u8 *frame = image.data() + block * cardFrameSize;
        if (frame[0] != stateFirst)
            continue;
        CardEntry entry;
        std::memcpy(&entry.size, frame + 4, 4);
        entry.name = reinterpret_cast<const char *>(frame + 10);
        entry.firstBlock = block;
        entries.push_back(entry);
    }
    return entries;
}

std::vector<u32> Card::getChain(u32 firstBlock) const {
    std::vector<u32> chain;
    for (u32 block = firstBlock; block < cardBlocks && chain.size() < cardBlocks;) {
        chain.push_back(block);
        u16 next;
        std::memcpy(&next, image.data() + block * cardFrameSize + 8, 2);
        if (next == noNext)
            break;
        block = next;
    }
    return chain;
}

const CardEntry *Card::findEntry(std::string_view name, std::vector<CardEntry> &entries) const {
    entries = getEntries();
    for (const CardEntry &entry : entries)
        if (entry.name == name)
            return &entry;
    return nullptr;
}

CardResult Card::createFile(std::string_view name, u32 blocks) {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    settle();
    if (!isFormatted())
        return CardResult::notFormatted;
    std::vector<CardEntry> entries;
    if (findEntry(name, entries))
        return CardResult::exists;
    std::vector<u32> chain;
    for (u32 block = 1; block < cardBlocks && chain.size() < blocks; ++block)
        if (image[block * cardFrameSize] == stateFree || image[block * cardFrameSize] == stateDeleted)
            chain.push_back(block);
    if (blocks == 0 || chain.size() < blocks)
        return CardResult::full;
    if (const CardResult writable = checkWritable(); writable != CardResult::ok)
        return writable;
    std::vector<u8> backup = image;
    for (u32 i = 0; i < blocks; ++i) {
        const u8 state = i == 0 ? stateFirst : i + 1 == blocks ? stateLast : stateMiddle;
        writeFrame(chain[i], state, i == 0 ? blocks * cardBlockSize : 0, i + 1 == blocks ? noNext : chain[i + 1],
            i == 0 ? name : "");
        std::fill_n(image.data() + chain[i] * cardBlockSize, cardBlockSize, 0);
    }
    return commit(std::move(backup));
}

CardResult Card::deleteFile(std::string_view name) {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    settle();
    std::vector<CardEntry> entries;
    const CardEntry *entry = findEntry(name, entries);
    if (!entry)
        return CardResult::noFile;
    if (const CardResult writable = checkWritable(); writable != CardResult::ok)
        return writable;
    std::vector<u8> backup = image;
    for (const u32 block : getChain(entry->firstBlock))
        writeFrame(block, stateFree, 0, noNext, "");
    return commit(std::move(backup));
}

CardResult Card::read(std::string_view name, u32 offset, std::span<u8> bytes) const {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    std::vector<CardEntry> entries;
    const CardEntry *entry = findEntry(name, entries);
    if (!entry)
        return CardResult::noFile;
    if (offset > entry->size || bytes.size() > entry->size - offset)
        return CardResult::badRange;
    const std::vector<u32> chain = getChain(entry->firstBlock);
    for (u32 done = 0; done < bytes.size();) {
        const u32 position = offset + done;
        const u32 count = std::min<u32>(cardBlockSize - position % cardBlockSize, static_cast<u32>(bytes.size()) - done);
        std::memcpy(&bytes[done], image.data() + chain[position / cardBlockSize] * cardBlockSize + position % cardBlockSize,
            count);
        done += count;
    }
    return CardResult::ok;
}

CardResult Card::write(std::string_view name, u32 offset, std::span<const u8> bytes) {
    if (!inserted)
        return CardResult::noCard;
    if (damaged)
        return CardResult::damaged;
    settle();
    std::vector<CardEntry> entries;
    const CardEntry *entry = findEntry(name, entries);
    if (!entry)
        return CardResult::noFile;
    if (offset > entry->size || bytes.size() > entry->size - offset)
        return CardResult::badRange;
    const std::vector<u32> chain = getChain(entry->firstBlock);
    if (const CardResult writable = checkWritable(); writable != CardResult::ok)
        return writable;
    std::vector<u8> backup = image;
    for (u32 done = 0; done < bytes.size();) {
        const u32 position = offset + done;
        const u32 count = std::min<u32>(cardBlockSize - position % cardBlockSize, static_cast<u32>(bytes.size()) - done);
        std::memcpy(image.data() + chain[position / cardBlockSize] * cardBlockSize + position % cardBlockSize, &bytes[done],
            count);
        done += count;
    }
    return commit(std::move(backup));
}
}

// Natives of libmcrd: replace.tsv rows "card service". Exist, Accept, ReadFile and WriteFile are asynchronous: they
// return 1 and MemCardSync reports the result, ready at once. GetDirentry, CreateFile, DeleteFile and Format return
// their result directly, after the commit of their change, and leave nothing for MemCardSync.
using namespace smt;

namespace {
// libmcrd's command ids as MemCardSync reports them, and its event results.
enum Command : u32 { cmdNone, cmdExist, cmdAccept, cmdReadFile, cmdWriteFile };
enum McResult : s32 { mcOk = 0, mcNoCard = 1, mcInvalid = 2, mcNewCard = 3, mcNotFormat = 4, mcNoFile = 5, mcExists = 6, mcFull = 7 };

struct Pending {
    Command command = cmdNone;
    s32 result = mcOk;
};
Pending pending;

s32 getMcResult(CardResult result) {
    switch (result) {
    case CardResult::ok: return mcOk;
    case CardResult::noCard: return mcNoCard;
    case CardResult::ioError:
    case CardResult::damaged: return mcInvalid;
    case CardResult::newCard: return mcNewCard;
    case CardResult::notFormatted: return mcNotFormat;
    case CardResult::exists: return mcExists;
    case CardResult::full: return mcFull;
    case CardResult::noFile:
    case CardResult::badRange: return mcNoFile;
    }
    return mcInvalid;
}

s32 getResult(CardResult result, s32 channel) { return getMcResult(channel == 0 ? result : CardResult::noCard); }

// Records an asynchronous command's outcome for MemCardSync. @return 1, the command was accepted
s32 finish(Command command, CardResult result, s32 channel) {
    pending = {command, getResult(result, channel)};
    return 1;
}

Card &card() { return getRuntime().card; }

// The result of a synchronous command: it waits for the commit of its change, as libmcrd's calls block until done.
s32 finishNow(CardResult result, s32 channel) {
    if (const CardResult committed = card().finishCommit(); result == CardResult::ok)
        result = committed;
    return getResult(result, channel);
}

bool matchesPattern(std::string_view pattern, std::string_view name) {
    if (pattern.empty())
        return name.empty();
    if (pattern[0] == '*')
        return matchesPattern(pattern.substr(1), name) || (!name.empty() && matchesPattern(pattern, name.substr(1)));
    return !name.empty() && (pattern[0] == '?' || pattern[0] == name[0]) &&
        matchesPattern(pattern.substr(1), name.substr(1));
}
}

bool smt::isCardBusy() { return pending.command != cmdNone || card().isCommitting(); }

/// The driver's `savestate card` waits for this.
extern "C" u32 smtIsCardBusy(void) { return isCardBusy(); }

extern "C" void InitCARD(s32 p0) { (void)p0; }

extern "C" void InitCARD2(s32 p0) { InitCARD(p0); }

extern "C" s32 StartCARD(void) {
    InitCARD(0);
    return 0;
}

extern "C" s32 StartCARD2(void) {
    InitCARD(0);
    return 0;
}

extern "C" void _bu_init(void) { InitCARD(0); }

extern "C" u32 MemCardCallback(u32 p0) {
    (void)p0;
    InitCARD(0);
    return 0;
}

// Returns VSyncCallbacks' previous callback, none.
extern "C" s32 MemCardStart(void) {
    pending = {};
    return 0;
}

extern "C" s32 MemCardStop(void) { return MemCardStart(); }

extern "C" s32 _card_close(void) { return MemCardStart(); }

extern "C" s32 MemCardExist(s32 p0) { return finish(cmdExist, card().checkExists(), p0); }

extern "C" s32 MemCardAccept(s32 p0) { return finish(cmdAccept, card().accept(), p0); }

extern "C" s32 MemCardFormat(s32 p0) { return finishNow(card().format(), p0); }

extern "C" s32 MemCardCreateFile(s32 p0, u32 p1, s32 p2) {
    return finishNow(card().createFile(getGameString(p1), p2), p0);
}

extern "C" s32 MemCardDeleteFile(s32 p0, u32 p1) {
    return finishNow(card().deleteFile(getGameString(p1)), p0);
}

extern "C" s32 MemCardReadFile(s32 p0, u32 p1, u32 p2, s32 p3, s32 p4) {
    const std::span<u8> bytes(getBytes(p2), static_cast<std::size_t>(p4));
    return finish(cmdReadFile, card().read(getGameString(p1), p3, bytes), p0);
}

extern "C" s32 MemCardWriteFile(s32 p0, u32 p1, u32 p2, s32 p3, s32 p4) {
    const std::span<const u8> bytes(getBytes(p2), static_cast<std::size_t>(p4));
    return finish(cmdWriteFile, card().write(getGameString(p1), p3, bytes), p0);
}

extern "C" s32 MemCardGetDirentry(s32 p0, u32 p1, u32 p2, u32 p3, s32 p4, s32 p5) {
    constexpr u32 entrySize = 40, nameSize = 20, sizeOffset = 24;
    const u32 skip = static_cast<u32>(p4), limit = static_cast<u32>(p5);
    const std::string_view pattern = getGameString(p1);
    u32 matched = 0;
    for (const CardEntry &entry : card().getEntries()) {
        if (!matchesPattern(pattern, entry.name) || matched++ < skip)
            continue;
        if (matched - skip > limit)
            break;
        u8 *out = getBytes(p2 + (matched - skip - 1) * entrySize);
        std::memset(out, 0, entrySize);
        std::memcpy(out, entry.name.data(), std::min<std::size_t>(entry.name.size(), nameSize - 1));
        std::memcpy(getBytes(p2 + (matched - skip - 1) * entrySize + sizeOffset), &entry.size, 4);
    }
    at<s32>(p3) = static_cast<s32>(matched > skip ? std::min(matched - skip, limit) : 0);
    return getResult(!card().isInserted() ? CardResult::noCard : card().isDamaged() ? CardResult::damaged : CardResult::ok, p0);
}

// mode 0 waits and mode 1 polls; a command is done at issue but for the commit of a change to the card file.
extern "C" s32 MemCardSync(s32 p0, u32 p1, u32 p2) {
    if (pending.command == cmdNone)
        return -1;
    // The command's commit to the card file runs on a worker; a poll reports it still busy. Headless runs wait for
    // it, so the frames a save takes do not depend on the disk.
    if (p0 == 1 && card().isCommitting() && !getRuntime().config.headless)
        return 0;
    if (card().finishCommit() == CardResult::ioError)
        pending.result = mcInvalid;
    at<s32>(p1) = static_cast<s32>(pending.command);
    at<s32>(p2) = pending.result;
    pending = {};
    return 1;
}
