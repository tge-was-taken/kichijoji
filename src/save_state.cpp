#include "save_state.h"
#include "card.h"
#include "config.h"
#include "game.h"
#include "log.h"
#include "options.h"
#include "play.h"
#include "renderer.h"
#include "runtime.h"
#include <SDL3/SDL_stdinc.h>
#include <chrono>
#include <cstring>
#include <type_traits>
#include <utility>

namespace smt {
namespace {
constexpr char saveStateMagic[8] = {'S', 'M', 'T', '1', 'S', 'T', 'A', 'T'};
constexpr char gameId[16] = "SLPS-03170";
constexpr u32 vramBytes = vramPixels * 2;
constexpr u32 maxSpuBlocks = spuRamSize / 16;
const std::string otherBuildProblem = "the file was written by another build of the port";
constexpr auto noticeTime = std::chrono::seconds(3);

void appendBytes(std::vector<u8> &out, const void *data, std::size_t size) {
    const u8 *bytes = static_cast<const u8 *>(data);
    out.insert(out.end(), bytes, bytes + size);
}

template <typename T>
void append(std::vector<u8> &out, const T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    appendBytes(out, &value, sizeof value);
}

u32 getRamSize() {
    u32 size = 0;
    for (u32 i = 0; i < smtTable_blockCount; ++i)
        size += smtTable_blocks[i].size;
    return size;
}

// Game memory holds host addresses (data and functions), so a file is only valid for a build with the same blocks,
// functions and part sizes.
u32 getLayout() {
    std::vector<u8> layout;
    for (u32 i = 0; i < smtTable_blockCount; ++i)
        append(layout, smtTable_blocks[i]);
    for (u32 i = 0; i < smtTable_functionCount; ++i) {
        append(layout, smtTable_functions[i].game);
        append(layout, smtTable_functions[i].host);
        append(layout, smtTable_functions[i].call);
    }
    const u32 sizes[] = {vramBytes, spuRamSize, spuVoices, sizeof(SpuVoice), sizeof(Volume), sizeof(Reverb),
        sizeof(GameSnapshot::gte)};
    append(layout, sizes);
    return SDL_crc32(0, layout.data(), layout.size());
}

u32 readU32(std::span<const u8> bytes, u32 offset) {
    u32 value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

class Reader {
public:
    explicit Reader(std::span<const u8> data) : bytes(data) {}
    bool read(void *out, std::size_t size) {
        if (size > bytes.size() - offset)
            return false;
        std::memcpy(out, bytes.data() + offset, size);
        offset += size;
        return true;
    }
    template <typename T>
    bool read(T &value) {
        static_assert(std::is_trivially_copyable_v<T>);
        return read(&value, sizeof value);
    }
    bool isEnd() const { return offset == bytes.size(); }

private:
    std::span<const u8> bytes;
    std::size_t offset = 0;
};
}

std::vector<u8> encodeSaveStateFile(const GameSnapshot &snapshot) {
    std::vector<u8> out;
    out.reserve(saveStateHeaderSize + snapshot.ram.size() + vramBytes + spuRamSize + 0x10000);
    appendBytes(out, saveStateMagic, sizeof saveStateMagic);
    append(out, saveStateVersion);
    append(out, getLayout());
    appendBytes(out, gameId, sizeof gameId);
    append(out, u32{0});  // payload size
    append(out, u32{0});  // payload CRC-32
    appendBytes(out, snapshot.ram.data(), snapshot.ram.size());
    appendBytes(out, snapshot.vram.data(), snapshot.vram.size() * sizeof(u16));
    const SpuSnapshot &spu = snapshot.spu;
    appendBytes(out, spu.ram.data(), spu.ram.size());
    append(out, static_cast<u32>(spu.blocks.size()));
    for (const auto &[start, size] : spu.blocks) {
        append(out, start);
        append(out, size);
    }
    append(out, spu.transferAddress);
    append(out, spu.voices);
    append(out, spu.mainLeft);
    append(out, spu.mainRight);
    const u16 words[] = {spu.cdVolumeLeft, spu.cdVolumeRight, spu.extVolumeLeft, spu.extVolumeRight, spu.control,
        spu.noiseLevel};
    append(out, words);
    append(out, spu.reverb);
    append(out, spu.reverbOffset);
    append(out, spu.reverbMode);
    append(out, spu.reverbDelay);
    append(out, spu.reverbFeedback);
    append(out, static_cast<u8>(spu.reverbOn));
    append(out, spu.noiseCount);
    append(out, snapshot.gte);
    const u32 payloadSize = static_cast<u32>(out.size() - saveStateHeaderSize);
    const u32 crc = SDL_crc32(0, out.data() + saveStateHeaderSize, payloadSize);
    std::memcpy(out.data() + 32, &payloadSize, sizeof payloadSize);
    std::memcpy(out.data() + 36, &crc, sizeof crc);
    return out;
}

std::string checkSaveStateFile(std::span<const u8> bytes) {
    if (bytes.size() < saveStateHeaderSize)
        return "the file is " + std::to_string(bytes.size()) + " bytes, shorter than the header";
    if (std::memcmp(bytes.data(), saveStateMagic, sizeof saveStateMagic) != 0)
        return "the file is not a save state";
    if (const u32 version = readU32(bytes, 8); version != saveStateVersion)
        return otherBuildProblem + " (format version " + std::to_string(version) + ", this build reads " +
            std::to_string(saveStateVersion) + ")";
    if (std::memcmp(bytes.data() + 16, gameId, sizeof gameId) != 0)
        return "the file is of another game";
    if (readU32(bytes, 12) != getLayout())
        return otherBuildProblem;
    if (const u32 size = readU32(bytes, 32); size != bytes.size() - saveStateHeaderSize)
        return "the file is " + std::to_string(bytes.size()) + " bytes, the header says " +
            std::to_string(size + saveStateHeaderSize);
    if (SDL_crc32(0, bytes.data() + saveStateHeaderSize, bytes.size() - saveStateHeaderSize) != readU32(bytes, 36))
        return "the checksum is wrong";
    return {};
}

std::string decodeSaveStateFile(std::span<const u8> bytes, GameSnapshot &snapshot) {
    Reader in(bytes.subspan(saveStateHeaderSize));
    SpuSnapshot &spu = snapshot.spu;
    snapshot.ram.resize(getRamSize());
    snapshot.vram.resize(vramPixels);
    spu.ram.resize(spuRamSize);
    spu.blocks.clear();
    u32 blockCount = 0;
    bool sound = in.read(snapshot.ram.data(), snapshot.ram.size()) &&
        in.read(snapshot.vram.data(), vramBytes) && in.read(spu.ram.data(), spu.ram.size()) &&
        in.read(blockCount) && blockCount <= maxSpuBlocks;
    for (u32 i = 0; sound && i < blockCount; ++i) {
        u32 start = 0, size = 0;
        sound = in.read(start) && in.read(size);
        spu.blocks[start] = size;
    }
    u16 words[6] = {};
    u8 reverbOn = 0;
    sound = sound && in.read(spu.transferAddress) && in.read(spu.voices) && in.read(spu.mainLeft) &&
        in.read(spu.mainRight) && in.read(words) && in.read(spu.reverb) && in.read(spu.reverbOffset) &&
        in.read(spu.reverbMode) && in.read(spu.reverbDelay) && in.read(spu.reverbFeedback) && in.read(reverbOn) &&
        in.read(spu.noiseCount) && in.read(snapshot.gte) && in.isEnd();
    if (!sound)
        return "the snapshot in the file does not parse";
    spu.cdVolumeLeft = words[0];
    spu.cdVolumeRight = words[1];
    spu.extVolumeLeft = words[2];
    spu.extVolumeRight = words[3];
    spu.control = words[4];
    spu.noiseLevel = words[5];
    spu.reverbOn = reverbOn != 0;
    snapshot.taken = true;
    return {};
}

SaveStateSlot::SaveStateSlot(std::filesystem::path path)
    : file(std::move(path)), store(file, 0, checkSaveStateFile, "save state file") {
    if (file.empty())
        return;
    store.onError = [this](const std::string &text) { setNotice(text); };
    if (!store.lock())
        logWarning("%s: %s is in use by another process, save states are read only", __func__, file.string().c_str());
}

void SaveStateSlot::setNotice(const std::string &text) {
    std::lock_guard lock(noticeLock);
    notice = text;
}

std::string SaveStateSlot::takeNotice() {
    std::lock_guard lock(noticeLock);
    return std::exchange(notice, {});
}

bool SaveStateSlot::save(GameSnapshot snapshot) {
    if (store.isReadOnly())
        return false;
    getWrites();
    writing = true;
    store.commit([path = file, snapshot = std::move(snapshot)] {
        const auto start = std::chrono::steady_clock::now();
        std::vector<u8> bytes = encodeSaveStateFile(snapshot);
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
        logInfo("save state: %s, %zu bytes, encoded in %.1f ms", path.string().c_str(), bytes.size(), elapsed.count());
        return bytes;
    });
    return true;
}

u32 SaveStateSlot::getWrites() {
    if (writing && !store.isCommitting()) {
        writing = false;
        if (store.finish())
            ++writes;
    }
    return writes;
}

SlotState SaveStateSlot::load(GameSnapshot &snapshot) {
    loadProblem.clear();
    if (file.empty())
        return SlotState::none;
    store.finish();
    LoadedCard loaded = store.load();
    std::string problem = loaded.problem;
    if (loaded.state == LoadState::missing)
        return SlotState::none;
    if (loaded.state == LoadState::loaded) {
        problem = decodeSaveStateFile(loaded.image, snapshot);
        if (problem.empty())
            return SlotState::ready;
        problem = file.string() + ": " + problem;
    }
    logError("%s: the save state is not loaded, %s", __func__, problem.c_str());
    loadProblem = problem.find(otherBuildProblem) != std::string::npos ? "State is from another version"
                                                                        : "State file is damaged";
    return SlotState::damaged;
}

void ScreenNotice::show(std::string line) {
    std::lock_guard hold(lock);
    text = std::move(line);
    until = std::chrono::steady_clock::now() + noticeTime;
}

std::string ScreenNotice::get() {
    std::lock_guard hold(lock);
    if (text.empty() || std::chrono::steady_clock::now() >= until)
        return {};
    return text;
}

void refuseStateRequest(Runtime &runtime, const char *reason) {
    if (runtime.stateRequest.exchange(StateRequest::none) == StateRequest::none)
        return;
    logInfo("save state: refused, %s", reason);
    runtime.notice.show(reason);
    ++runtime.stateCounts.refused;
}
}

/// GameLoop's frame start: takes or loads a state the hotkeys or the driver requested.
/// @return 1 after a load, which starts the port's C state outside the game blocks over
extern "C" smt::u32 smtUpdateSaveState(void) {
    using namespace smt;
    Runtime &runtime = getRuntime();
    if (runtime.stateRequest.load(std::memory_order_relaxed) == StateRequest::none)
        return 0;
    if (!areSaveStatesOn() || !runtime.saveState.isAvailable()) {
        refuseStateRequest(runtime, "Save states are off");
        return 0;
    }
    if (isOptionsOpen()) {
        refuseStateRequest(runtime, "Not in the options");
        return 0;
    }
    // The pending command and the card file are outside the snapshot.
    if (isCardBusy()) {
        refuseStateRequest(runtime, "Not during card access");
        return 0;
    }
    const StateRequest request = runtime.stateRequest.exchange(StateRequest::none);
    if (request == StateRequest::save) {
        GameSnapshot snapshot;
        takeSnapshot(runtime, snapshot, VramCopy::pixels);
        if (!runtime.saveState.save(std::move(snapshot))) {
            runtime.notice.show("State file in use by another copy");
            ++runtime.stateCounts.refused;
            return 0;
        }
        runtime.notice.show("State saved");
        ++runtime.stateCounts.taken;
        return 0;
    }
    GameSnapshot snapshot;
    switch (runtime.saveState.load(snapshot)) {
    case SlotState::none:
        runtime.notice.show("No saved state");
        ++runtime.stateCounts.refused;
        return 0;
    case SlotState::damaged:
        runtime.notice.show(runtime.saveState.getLoadProblem());
        ++runtime.stateCounts.refused;
        return 0;
    case SlotState::ready: break;
    }
    restoreSnapshot(runtime, snapshot);
    logInfo("save state: loaded %s", runtime.saveState.getFile().string().c_str());
    runtime.notice.show("State loaded");
    ++runtime.stateCounts.loaded;
    return 1;
}

/// The driver's save state request (driver/driver_io.h STATE_REQUEST_ values match StateRequest).
extern "C" void smtRequestSaveState(smt::u32 request) {
    smt::getRuntime().stateRequest.store(static_cast<smt::StateRequest>(request));
}

/// The driver's save state counts, by its STATE_COUNT_ values.
extern "C" smt::u32 smtGetSaveStateCount(smt::u32 which) {
    smt::Runtime &runtime = smt::getRuntime();
    switch (static_cast<smt::StateCount>(which)) {
    case smt::StateCount::taken: return runtime.stateCounts.taken.load();
    case smt::StateCount::loaded: return runtime.stateCounts.loaded.load();
    case smt::StateCount::refused: return runtime.stateCounts.refused.load();
    case smt::StateCount::writes: break;
    }
    return runtime.saveState.getWrites();
}
