#include "card_store.h"
#include "card.h"
#include "log.h"
#include "stall.h"
#include <algorithm>
#include <fstream>

namespace smt {
namespace {
constexpr u8 stateFirst = 0x51, stateMiddle = 0x52, stateLast = 0x53, stateFreeFirst = 0xA0, stateDeletedLast = 0xA3;
constexpr u16 noNext = 0xFFFF;

u8 getChecksum(std::span<const u8> frame) {
    u8 sum = 0;
    for (u32 i = 0; i < cardFrameSize - 1; ++i)
        sum ^= frame[i];
    return sum;
}

u16 getLink(std::span<const u8> image, u32 block) {
    return static_cast<u16>(image[block * cardFrameSize + 8] | image[block * cardFrameSize + 9] << 8);
}

u32 getSize(std::span<const u8> image, u32 block) {
    const u8 *p = image.data() + block * cardFrameSize + 4;
    return p[0] | p[1] << 8 | p[2] << 16 | static_cast<u32>(p[3]) << 24;
}
}

std::string checkCardImage(std::span<const u8> image) {
    if (image.size() != cardSize)
        return "size is " + std::to_string(image.size()) + " bytes, not " + std::to_string(cardSize);
    if (image[0] != 'M' || image[1] != 'C')
        return "the header does not start with MC";
    if (getChecksum(image.first(cardFrameSize)) != image[cardFrameSize - 1])
        return "the header checksum is wrong";
    for (u32 block = 1; block < cardBlocks; ++block) {
        const std::span<const u8> frame = image.subspan(block * cardFrameSize, cardFrameSize);
        if (getChecksum(frame) != frame[cardFrameSize - 1])
            return "the directory checksum of block " + std::to_string(block) + " is wrong";
        const u8 state = frame[0];
        if (state != stateFirst && state != stateMiddle && state != stateLast && (state < stateFreeFirst || state > stateDeletedLast))
            return "block " + std::to_string(block) + " has the unknown state " + std::to_string(state);
    }
    u32 used = 0;  // bit per block
    for (u32 first = 1; first < cardBlocks; ++first) {
        if (image[first * cardFrameSize] != stateFirst)
            continue;
        u32 length = 0;
        for (u32 block = first;;) {
            if (used >> block & 1)
                return "block " + std::to_string(block) + " is in a loop or in two files";
            used |= 1u << block;
            ++length;
            const u16 next = getLink(image, block);
            if (next == noNext) {
                if (block != first && image[block * cardFrameSize] != stateLast)
                    return "the chain of block " + std::to_string(first) + " ends in block " + std::to_string(block) + " that is not a last block";
                break;
            }
            if (next < 1 || next >= cardBlocks)
                return "block " + std::to_string(block) + " links to block " + std::to_string(next) + " outside the card";
            const u8 nextState = image[next * cardFrameSize];
            if (nextState != stateMiddle && nextState != stateLast)
                return "block " + std::to_string(block) + " links to block " + std::to_string(next) + " that is not part of a file";
            block = next;
        }
        if (getSize(image, first) != length * cardBlockSize)
            return "the file at block " + std::to_string(first) + " has size " + std::to_string(getSize(image, first)) +
                " but a chain of " + std::to_string(length) + " blocks";
    }
    for (u32 block = 1; block < cardBlocks; ++block) {
        const u8 state = image[block * cardFrameSize];
        if ((state == stateMiddle || state == stateLast) && !(used >> block & 1))
            return "block " + std::to_string(block) + " belongs to no file";
    }
    return {};
}

CardStore::CardStore(std::filesystem::path path, u32 count, FileCheck fileCheck, std::string fileLabel)
    : file(std::move(path)), backupCount(count), check(std::move(fileCheck)), label(std::move(fileLabel)) {}

CardStore::~CardStore() { finish(); }

std::filesystem::path CardStore::getTmpPath() const { return file.string() + ".tmp"; }

std::filesystem::path CardStore::getLockPath() const { return file.string() + ".lock"; }

std::filesystem::path CardStore::getBackupPath(u32 index) const {
    return file.parent_path() / "backup" / (file.stem().string() + "." + std::to_string(index) + file.extension().string());
}

bool CardStore::lock() {
    std::error_code ignored;
    if (file.has_parent_path())
        std::filesystem::create_directories(file.parent_path(), ignored);
    std::string error;
    switch (fileLock.acquire(getLockPath(), error)) {
    case LockResult::acquired: return true;
    case LockResult::busy: readOnly = true; break;
    case LockResult::failed: logWarning("%s: can't lock %s (%s), writing without the lock", __func__, getLockPath().string().c_str(), error.c_str()); return true;
    }
    return false;
}

bool CardStore::readFile(const std::filesystem::path &path, std::vector<u8> &bytes) const {
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error)
        return false;
    std::ifstream stream(path, std::ios::binary);
    bytes.resize(size);
    stream.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(size));
    return static_cast<std::uintmax_t>(stream.gcount()) == size;
}

LoadedCard CardStore::load() {
    LoadedCard loaded;
    std::error_code ignored;
    const std::filesystem::path tmp = getTmpPath();
    const bool fileExists = std::filesystem::exists(file, ignored);
    std::string problem;
    if (fileExists) {
        if (!readFile(file, loaded.image))
            problem = "can't read the file";
        else
            problem = check(loaded.image);
        if (problem.empty()) {
            loaded.state = LoadState::loaded;
            if (!readOnly && std::filesystem::remove(tmp, ignored))
                logWarning("%s: removed %s left by an interrupted save", __func__, tmp.string().c_str());
            return loaded;
        }
    }
    std::vector<u8> tmpImage;
    if (std::filesystem::exists(tmp, ignored) && readFile(tmp, tmpImage) && check(tmpImage).empty()) {
        logWarning("%s: using %s, left by an interrupted save", __func__, tmp.string().c_str());
        if (!readOnly) {
            std::string error;
            if (fileExists)
                std::filesystem::rename(file, file.string() + ".damaged", ignored);
            if (!replaceFile(tmp, file, error))
                logError("%s: can't move %s to %s: %s", __func__, tmp.string().c_str(), file.string().c_str(), error.c_str());
        }
        loaded.image = std::move(tmpImage);
        loaded.state = LoadState::loaded;
        return loaded;
    }
    loaded.image.clear();
    if (!fileExists)
        return loaded;
    loaded.state = LoadState::damaged;
    loaded.problem = file.string() + ": " + problem;
    return loaded;
}

void CardStore::commit(std::vector<u8> image) {
    commit([image = std::move(image)]() mutable { return std::move(image); });
}

void CardStore::commit(std::function<std::vector<u8>()> build) {
    finish();
    done = false;
    worker = std::thread([this, build = std::move(build)] {
        succeeded = runCommit(build());
        done = true;
    });
}

bool CardStore::finish() {
    if (worker.joinable()) {
        const StallTimer timer(StallKind::card);
        worker.join();
    }
    return succeeded;
}

CardStore::Rotation CardStore::rotateBackups() {
    std::vector<u8> current, newest;
    if (backupCount == 0 || !readFile(file, current) || !check(current).empty())
        return Rotation::done;
    if (readFile(getBackupPath(1), newest) && newest == current)
        return Rotation::done;
    std::error_code error;
    std::filesystem::create_directories(getBackupPath(1).parent_path(), error);
    u32 index = 0;
    for (u32 i = backupCount - 1; i >= 1; --i) {
        if (!std::filesystem::exists(getBackupPath(i), error))
            continue;
        if (fault && fault(CommitStep::rotateBackups, index++))
            return Rotation::stopped;
        std::filesystem::rename(getBackupPath(i), getBackupPath(i + 1), error);
        if (error) {
            logWarning("%s: %s: %s", __func__, getBackupPath(i).string().c_str(), error.message().c_str());
            return Rotation::failed;
        }
    }
    if (fault && fault(CommitStep::rotateBackups, index))
        return Rotation::stopped;
    const std::filesystem::path first = getBackupPath(1), firstTmp = first.string() + ".tmp";
    std::string text;
    if (!writeFile(firstTmp, current, text) || !syncFile(firstTmp, text) || !replaceFile(firstTmp, first, text)) {
        logWarning("%s: %s: %s", __func__, first.string().c_str(), text.c_str());
        return Rotation::failed;
    }
    return Rotation::done;
}

bool CardStore::runCommit(const std::vector<u8> &image) {
    const std::filesystem::path tmp = getTmpPath();
    std::string error;
    std::error_code ignored;
    if (file.has_parent_path())
        std::filesystem::create_directories(file.parent_path(), ignored);
    if (fault && fault(CommitStep::writeTmp, 0)) {
        writeFile(tmp, std::span<const u8>(image).first(image.size() / 2), error);
        return false;
    }
    const auto fail = [&](const char *call) {
        const std::string text = std::string(call) + ": " + error;
        logError("%s: %s: %s", __func__, file.string().c_str(), text.c_str());
        std::filesystem::remove(tmp, ignored);
        if (onError)
            onError("Could not write the " + label + " " + file.string() + "\n" + text);
        return false;
    };
    if (!writeFile(tmp, image, error))
        return fail("write");
    if (fault && fault(CommitStep::flushTmp, 0))
        return false;
    if (!syncFile(tmp, error))
        return fail("flush");
    if (rotateBackups() == Rotation::stopped)
        return false;
    if (fault && fault(CommitStep::replace, 0))
        return false;
    if (!replaceFile(tmp, file, error))
        return fail("replace");
    return !(fault && fault(CommitStep::afterReplace, 0));
}

bool CardStore::hasBackup() const {
    std::vector<u8> bytes;
    for (u32 i = 1; i <= backupCount; ++i)
        if (readFile(getBackupPath(i), bytes) && check(bytes).empty())
            return true;
    return false;
}

std::filesystem::path CardStore::restoreBackup(std::string &error) {
    finish();
    std::vector<u8> bytes;
    for (u32 i = 1; i <= backupCount; ++i) {
        if (!readFile(getBackupPath(i), bytes) || !check(bytes).empty())
            continue;
        std::error_code ignored;
        const std::filesystem::path damaged = file.string() + ".damaged";
        if (std::filesystem::exists(file, ignored))
            std::filesystem::rename(file, damaged, ignored);
        const std::filesystem::path tmp = getTmpPath();
        if (!writeFile(tmp, bytes, error) || !syncFile(tmp, error) || !replaceFile(tmp, file, error))
            return {};
        return getBackupPath(i);
    }
    error = "no sound backup in " + getBackupPath(1).parent_path().string();
    return {};
}
}
