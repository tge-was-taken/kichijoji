#pragma once
#include "renderer.h"
#include "spu.h"
#include "types.h"
#include <array>
#include <map>
#include <vector>

namespace smt {
struct Runtime;

/// The SPU fields libspu programs and the voices' playback state, as Spu::reset lists them. Not the CD audio queue
/// (movies), the movie volume (a setting) or the sample clock.
struct SpuSnapshot {
    std::vector<u8> ram;
    std::map<u32, u32> blocks;
    u32 transferAddress = 0;
    std::array<SpuVoice, spuVoices> voices;
    Volume mainLeft, mainRight;
    u16 cdVolumeLeft = 0, cdVolumeRight = 0, extVolumeLeft = 0, extVolumeRight = 0;
    u16 control = 0;
    Reverb reverb;
    u32 reverbOffset = 0, reverbMode = 0;
    s32 reverbDelay = 0, reverbFeedback = 0;
    bool reverbOn = false;
    u32 noiseCount = 0;
    u16 noiseLevel = 1;
};

/// The game state a restore needs to go on from the frame it was taken at: the game's RAM (every block of the game
/// data section), VRAM, the SPU and the GTE registers. Taken at a frame boundary on the game thread.
struct GameSnapshot {
    std::vector<u8> ram;   ///< the game blocks (smtTable_blocks) in table order
    /// 1024x512 at 1x. With vramOnGpu, only the CPU copy: the rest of VRAM is in the renderer's snapshot texture.
    std::vector<u16> vram;
    bool vramOnGpu = false;
    CellMask vramStale;  ///< vramOnGpu: the cells where the GPU's pixels differ from `vram`
    SpuSnapshot spu;
    std::array<u32, 64> gte{};
    bool taken = false;
};

/// How a snapshot holds VRAM: `gpu` keeps the drawn pixels on the GPU (one such snapshot at a time, lost with the
/// device or a settings change), `pixels` downloads them for a state file.
enum class VramCopy : u8 { gpu, pixels };

/// Copies the state into `snapshot`. Game thread, between frames.
void takeSnapshot(Runtime &runtime, GameSnapshot &snapshot, VramCopy vramCopy);
/// Puts the state of `snapshot` back, VRAM kept as it is when its GPU copy is gone; aborts when none was taken. Game thread, between frames.
void restoreSnapshot(Runtime &runtime, const GameSnapshot &snapshot);
}
