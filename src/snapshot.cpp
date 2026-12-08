#include "snapshot.h"
#include "game.h"
#include "gte.h"
#include "log.h"
#include "runtime.h"
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace smt {
namespace {
u32 getRamSize() {
    u32 size = 0;
    for (u32 i = 0; i < smtTable_blockCount; ++i)
        size += smtTable_blocks[i].size;
    return size;
}

// The fields SpuSnapshot lists, which Spu has under the same names.
template <typename From, typename To>
void copySpu(const From &from, To &to) {
    to.ram = from.ram;
    to.blocks = from.blocks;
    to.transferAddress = from.transferAddress;
    to.voices = from.voices;
    to.mainLeft = from.mainLeft;
    to.mainRight = from.mainRight;
    to.cdVolumeLeft = from.cdVolumeLeft;
    to.cdVolumeRight = from.cdVolumeRight;
    to.extVolumeLeft = from.extVolumeLeft;
    to.extVolumeRight = from.extVolumeRight;
    to.control = from.control;
    to.reverb = from.reverb;
    to.reverbOffset = from.reverbOffset;
    to.reverbMode = from.reverbMode;
    to.reverbDelay = from.reverbDelay;
    to.reverbFeedback = from.reverbFeedback;
    to.reverbOn = from.reverbOn;
    to.noiseCount = from.noiseCount;
    to.noiseLevel = from.noiseLevel;
}
}

void takeSnapshot(Runtime &runtime, GameSnapshot &snapshot, VramCopy vramCopy) {
    std::lock_guard masked(runtime.interruptMask);
    snapshot.ram.resize(getRamSize());
    u8 *out = snapshot.ram.data();
    for (u32 i = 0; i < smtTable_blockCount; ++i) {
        const GameBlock &block = smtTable_blocks[i];
        std::memcpy(out, getBytes(block.host), block.size);
        out += block.size;
    }
    snapshot.vramOnGpu = vramCopy == VramCopy::gpu && runtime.renderer.takeVramSnapshot(snapshot.vram, snapshot.vramStale);
    if (!snapshot.vramOnGpu)
        snapshot.vram = runtime.renderer.readVram({0, 0, vramWidth, vramHeight});
    {
        std::lock_guard lock(runtime.spu.mutex);
        copySpu(runtime.spu, snapshot.spu);
    }
    snapshot.gte = getGte().registers;
    snapshot.taken = true;
}

void restoreSnapshot(Runtime &runtime, const GameSnapshot &snapshot) {
    if (!snapshot.taken) {
        logError("%s: no snapshot", __func__);
        std::abort();
    }
    std::lock_guard masked(runtime.interruptMask);
    const u8 *in = snapshot.ram.data();
    for (u32 i = 0; i < smtTable_blockCount; ++i) {
        const GameBlock &block = smtTable_blocks[i];
        std::memcpy(getBytes(block.host), in, block.size);
        in += block.size;
    }
    if (snapshot.vramOnGpu) {
        if (!runtime.renderer.restoreVramSnapshot(snapshot.vram, snapshot.vramStale))
            logWarning("%s: the GPU copy of VRAM is gone, VRAM kept", __func__);
    } else {
        // The upload carries the mask bits in the pixels; the draw state's mask test does not apply to it.
        const DrawState state = runtime.renderer.state;
        runtime.renderer.state.setMask = runtime.renderer.state.checkMask = false;
        runtime.renderer.loadImage({0, 0, vramWidth, vramHeight}, snapshot.vram);
        runtime.renderer.state = state;
    }
    {
        std::lock_guard lock(runtime.spu.mutex);
        copySpu(snapshot.spu, runtime.spu);
    }
    getGte().registers = snapshot.gte;
}
}

/// Retry battle (patch.c): the snapshot at a battle's start, taken and put back at GameLoop's frame start.
extern "C" void smtTakeBattleSnapshot() {
    smt::Runtime &runtime = smt::getRuntime();
    smt::takeSnapshot(runtime, runtime.battleSnapshot, smt::VramCopy::gpu);
}

extern "C" void smtRestoreBattleSnapshot() {
    smt::Runtime &runtime = smt::getRuntime();
    smt::restoreSnapshot(runtime, runtime.battleSnapshot);
}
