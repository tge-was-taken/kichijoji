#include "log.h"
#include "cd.h"
#include "game.h"
#include "native_cpp.h"
#include "runtime.h"
#include "stall.h"
#include "thread.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace smt {
namespace {
u32 decodeBcd(u8 value) { return (value >> 4) * 10 + (value & 15); }
u8 encodeBcd(u32 value) { return static_cast<u8>(value / 10 << 4 | value % 10); }
}

u32 getSectorOfPosition(u8 minute, u8 second, u8 frame) {
    return (decodeBcd(minute) * 60 + decodeBcd(second)) * 75 + decodeBcd(frame) - 150;
}

void getPosition(u32 sector, u8 &minute, u8 &second, u8 &frame) {
    sector += 150;
    minute = encodeBcd(sector / 75 / 60);
    second = encodeBcd(sector / 75 % 60);
    frame = encodeBcd(sector % 75);
}

Cd::Cd(const std::filesystem::path &disc) : directory(disc) {
    std::ifstream manifest(disc / "manifest.tsv");
    std::string line;
    std::getline(manifest, line);
    while (std::getline(manifest, line)) {
        std::istringstream fields(line);
        DiscFile file;
        if (!(fields >> file.name >> file.lba >> file.size))
            continue;
        std::string sha256;
        if (fields >> sha256 >> file.sectorBytes && file.sectorBytes != sectorSize && file.sectorBytes != modeTwoSectorSize) {
            logError("%s: %s has %u-byte sectors", __func__, file.name.c_str(), file.sectorBytes);
            std::abort();
        }
        files.push_back(file);
    }
    loadedFiles = std::make_unique<LoadedFile[]>(files.size());
}

void Cd::startLoading() {
    loader = std::jthread([this](std::stop_token stop) {
        setThreadName("cd");
        for (std::size_t i = 0; i < files.size() && !stop.stop_requested(); ++i) {
            std::ifstream stream(directory / files[i].name, std::ios::binary | std::ios::ate);
            if (!stream)
                continue;
            auto bytes = std::make_shared<std::vector<u8>>(static_cast<std::size_t>(stream.tellg()));
            stream.seekg(0);
            if (!stream.read(reinterpret_cast<char *>(bytes->data()), static_cast<std::streamsize>(bytes->size())))
                continue;
            loadedFiles[i].bytes = std::move(bytes);
            loadedFiles[i].loaded.store(true, std::memory_order_release);
        }
    });
}

std::string Cd::check() const {
    std::error_code error;
    if (files.empty())
        return "The game files were not found in " + directory.string() + " (no manifest.tsv). Put the extracted disc files in that folder.";
    for (const DiscFile &file : files)
        if (!std::filesystem::exists(directory / file.name, error))
            return "The game file " + file.name + " is missing from " + directory.string() + ".";
    return {};
}

const DiscFile *Cd::findFile(std::string_view name) const {
    if (name.starts_with('\\'))
        name.remove_prefix(1);
    if (name.ends_with(";1"))
        name.remove_suffix(2);
    for (const DiscFile &file : files)
        if (file.name == name)
            return &file;
    return nullptr;
}

void Cd::read(u32 lba, u32 sectors, GameAddr destination) {
    const StallTimer timer(StallKind::cd);
    const DiscFile *file = nullptr;
    std::size_t index = 0;
    for (std::size_t i = 0; i < files.size(); ++i)
        if (lba >= files[i].lba && lba - files[i].lba < (files[i].size + sectorSize - 1) / sectorSize) {
            file = &files[i];
            index = i;
        }
    failed = !file;
    if (failed)
        return;
    if (file->sectorBytes != sectorSize) {
        logError("%s: %s is a movie, read through movPlay", __func__, file->name.c_str());
        std::abort();
    }
    auto *to = &at<char>(destination);
    const u64 offset = static_cast<u64>(lba - file->lba) * sectorSize;
    const u64 bytes = static_cast<u64>(sectors) * sectorSize;
    if (const LoadedFile &loaded = loadedFiles[index]; loaded.loaded.load(std::memory_order_acquire)) {
        const std::vector<u8> &data = *loaded.bytes;
        const u64 count = offset < data.size() ? std::min<u64>(bytes, data.size() - offset) : 0;
        std::memcpy(to, data.data() + offset, count);
        std::fill(to + count, to + bytes, 0);
        return;
    }
    std::ifstream stream(directory / file->name, std::ios::binary);
    if (!stream) {
        logError("%s: %s is not extracted", __func__, file->name.c_str());
        std::abort();
    }
    stream.seekg(static_cast<std::streamoff>(offset));
    stream.read(to, static_cast<std::streamsize>(bytes));
    std::fill(to + stream.gcount(), to + bytes, 0);
}

std::shared_ptr<const std::vector<u8>> Cd::readModeTwoFile(const DiscFile &file) const {
    const StallTimer timer(StallKind::cd);
    const u64 bytes = static_cast<u64>((file.size + sectorSize - 1) / sectorSize) * modeTwoSectorSize;
    const LoadedFile &loaded = loadedFiles[static_cast<std::size_t>(&file - files.data())];
    if (file.sectorBytes == modeTwoSectorSize && loaded.loaded.load(std::memory_order_acquire) && loaded.bytes->size() >= bytes)
        return loaded.bytes;
    std::ifstream stream(directory / file.name, std::ios::binary);
    auto sectors = std::make_shared<std::vector<u8>>(bytes);
    if (file.sectorBytes != modeTwoSectorSize || !stream.read(reinterpret_cast<char *>(sectors->data()), static_cast<std::streamsize>(bytes))) {
        logError("%s: %s is not extracted in %u-byte sectors (rerun build disc)", __func__, file.name.c_str(), modeTwoSectorSize);
        std::abort();
    }
    return sectors;
}

s32 Cd::getRemaining() const { return failed ? -1 : 0; }
}

// Natives of libds: replace.tsv rows "cd service". The game reads DATA.BIN through DsRead and polls DsReadSync.
using namespace smt;

namespace {
// libds' DslLOC: BCD minute, second and frame, then the track.
struct Location {
    u8 minute, second, frame, track;
};
// libds' DslFILE: location, size, name.
struct File {
    Location position;
    u32 size;
    char name[16];
};
}

extern "C" s32 DsInit(void) { return 1; }

extern "C" s32 DsReset(void) { return DsInit(); }

extern "C" s32 DsSystemStatus(void) { return 0; }

extern "C" u32 DsSearchFile(u32 p0, u32 p1) {
    const DiscFile *found = getRuntime().cd.findFile(getGameString(p1));
    if (!found)
        return 0;
    auto &file = at<File>(p0);
    getPosition(found->lba, file.position.minute, file.position.second, file.position.frame);
    file.position.track = 0;
    file.size = found->size;
    std::strncpy(file.name, found->name.c_str(), sizeof file.name - 1);
    file.name[sizeof file.name - 1] = 0;
    return p0;
}

extern "C" s32 DsPosToInt(u32 p0) {
    const auto &position = at<Location>(p0);
    return static_cast<s32>(getSectorOfPosition(position.minute, position.second, position.frame));
}

extern "C" u32 DsIntToPos(s32 p0, u32 p1) {
    auto &position = at<Location>(p1);
    getPosition(static_cast<u32>(p0), position.minute, position.second, position.frame);
    position.track = 0;
    return p1;
}

extern "C" s32 DsRead(u32 p0, s32 p1, u32 p2, s32) {
    const auto &position = at<Location>(p0);
    const u32 sector = getSectorOfPosition(position.minute, position.second, position.frame);
    getRuntime().cd.read(sector, static_cast<u32>(p1), p2);
    return 1;
}

extern "C" s32 DsReadSync(u32 p0) {
    if (p0)
        std::memset(getBytes(p0), 0, 8);
    return getRuntime().cd.getRemaining();
}

extern "C" s32 DsReadBreak(void) { return 0; }
