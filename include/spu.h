#pragma once
#include "types.h"
#include <array>
#include <deque>
#include <map>
#include <mutex>
#include <span>
#include <vector>

namespace smt {
inline constexpr u32 spuRamSize = 0x80000;
/// The first bytes of SPU RAM belong to the capture buffers and the reverb is placed above the allocations.
inline constexpr u32 spuAllocStart = 0x1010;
inline constexpr u32 spuVoices = 24;
inline constexpr u32 spuSampleRate = 44100;
/// Spu::movieVolume of the game's own level, in percent.
inline constexpr u32 fullVolume = 100;
inline constexpr u32 adpcmBlockSize = 16;
inline constexpr u32 adpcmBlockSamples = 28;
/// The 15-bit envelope and volume levels.
inline constexpr s32 envelopeMax = 0x7FFF;

/// ADSR phase of a voice; off once the release has reached 0.
enum class EnvelopePhase : u8 { attack, decay, sustain, release, off };

/// One side of a volume: the word libspu writes (bit 15 clear: fixed level in bits 0-14; set: a sweep with mode bits
/// 12-14 and rate bits 0-6) and the level it gives, -0x8000..0x7FFE.
struct Volume {
    void set(u16 word);
    /// Advances a sweep by one sample.
    void step();
    u16 word = 0;
    s32 level = 0;
    u32 counter = 0;  ///< samples since the sweep's last step
};

/// ADPCM decode state of a voice: the block address, the samples of the current block and the filter history.
struct Adpcm {
    /// Decodes the 16-byte block at `block` into samples. @return the block's flag byte (1 end, 2 repeat, 4 loop start)
    u8 decodeBlock(const u8 *block);
    std::array<s16, adpcmBlockSamples> samples{};
    s32 history[2] = {};
};

/// A voice: the parameters libspu programs, in its encoding, and the playback state.
struct SpuVoice {
    Volume left, right;
    u16 pitch = 0;      ///< 0x1000 plays the sample at 44100 Hz
    u32 start = 0;      ///< SPU RAM byte address of the sample's first block
    u32 repeat = 0;     ///< byte address an end block with the repeat flag jumps to; a loop start block sets it
    u16 adsr1 = 0, adsr2 = 0;
    bool reverb = false, noise = false;
    u16 sampleNote = 0;  ///< libspu's note of the sample at pitch 0x1000, for SpuSetVoiceAttr's note

    u32 address = 0;    ///< SPU RAM byte address of the next block
    Adpcm adpcm;
    u32 sampleIndex = adpcmBlockSamples;  ///< next sample of adpcm.samples to take
    u8 blockFlags = 0;  ///< flags of the block being played
    std::array<s16, 4> window{};  ///< the last four decoded samples, oldest at windowPosition
    u32 windowPosition = 0;
    u32 counter = 0;    ///< pitch counter, 16.16 samples: whole samples owed to the window, fraction for the interpolation
    EnvelopePhase phase = EnvelopePhase::off;
    s32 envelope = 0;
};

/// libspu's reverb words in the order of the SPU's reverb registers (1DC0-1DFE), as SpuSetReverbModeParam's mask bits
/// and its preset tables give them. Offsets are in 8-byte units of the work area, coefficients signed /0x8000.
enum ReverbWord : u32 {
    fbSrcA, fbSrcB, iirAlpha, accCoefA, accCoefB, accCoefC, accCoefD, iirCoef, fbAlpha, fbX, iirDestA0, iirDestA1,
    accSrcA0, accSrcA1, accSrcB0, accSrcB1, iirSrcA0, iirSrcA1, iirDestB0, iirDestB1, accSrcC0, accSrcC1, accSrcD0,
    accSrcD1, iirSrcB1, iirSrcB0, mixDestA0, mixDestA1, mixDestB0, mixDestB1, inCoefL, inCoefR, reverbWordCount
};

/// SPU control flags libspu sets (SPUCNT).
enum SpuControl : u16 {
    spuControlCdAudio = 1 << 0,
    spuControlExtAudio = 1 << 1,
    spuControlCdReverb = 1 << 2,
    spuControlExtReverb = 1 << 3,
    spuControlReverb = 1 << 7,     ///< the reverb writes its work area
    spuControlNoiseClock = 0x3F00, ///< noise shift in bits 10-13, step in bits 8-9
    spuControlUnmute = 1 << 14,
    spuControlEnable = 1 << 15,
};

/// The reverb unit: 22050 Hz per side, alternating, over its work area at the top of SPU RAM.
struct Reverb {
    /// Sets the work area's start in 8-byte units, as libspu's `_spu_rev_startaddr`; 0xFFFF or 0x200 and below turn
    /// the reverb off.
    void setStart(u32 offset);
    /// Adds one 44100 Hz input pair and returns the wet output pair at that sample.
    std::array<s32, 2> mix(s32 left, s32 right, std::vector<u8> &ram, bool write);

    std::array<s16, reverbWordCount> words{};
    s16 volumeLeft = 0, volumeRight = 0;
    u32 start = 0;    ///< work area start in halfwords; 0: no work area
    u32 current = 0;  ///< position in halfwords
    std::array<s32, 39> inputLeft{}, inputRight{};    ///< 44100 Hz input history, newest first
    std::array<s32, 20> outputLeft{}, outputRight{};  ///< 22050 Hz wet output history, newest first
    u64 ticks = 0;
};

/// The sound unit at libspu's level: SPU RAM and its allocator, 24 voices with ADPCM, Gaussian
/// interpolation, pitch, ADSR and volume, noise, reverb, main and CD volume, CD audio input, mixed at 44100 Hz. Thread safe: the
/// libspu natives hold `mutex` while they read or change the fields; mix takes it itself.
struct Spu {
    Spu();
    /// The state libspu's SpuInit leaves: voices silent at the init block, volumes 0, control enable and unmute.
    void reset();
    /// Gives the allocator `count` blocks; frees every allocation.
    void initMalloc();
    /// @return the SPU RAM address of a block of `size` bytes (rounded up to 8), or -1 when none fits
    s32 allocate(u32 size);
    /// Frees the block at `address`. @return whether there was one
    bool free(u32 address);
    /// @return whether an allocation reaches into [address, the end of SPU RAM)
    bool isAllocatedAbove(u32 address) const;
    /// Copies `size` bytes of the host buffer to SPU RAM at the transfer address, which moves past them.
    void write(const u8 *source, u32 size);
    /// Starts the voices of `bits` (bit n: voice n).
    void keyOn(u32 bits);
    /// Releases the voices of `bits`.
    void keyOff(u32 bits);
    /// Writes `frames` stereo samples (left, right interleaved) to `out` and advances every voice by them. Locks mutex.
    void mix(std::span<s16> out);
    /// Scales the CD audio (movies) by `percent`; 100 is the game's level. Locks mutex.
    void setMovieVolume(u32 percent);
    /// Queues CD audio at 44100 Hz (left, right interleaved); mix takes one frame per sample. Locks mutex.
    void queueCdAudio(std::span<const s16> frames);

    std::mutex mutex;
    std::vector<u8> ram;
    std::map<u32, u32> blocks;  ///< allocations: start, size
    u32 transferAddress = 0;
    std::array<SpuVoice, spuVoices> voices;
    Volume mainLeft, mainRight;
    u16 cdVolumeLeft = 0, cdVolumeRight = 0, extVolumeLeft = 0, extVolumeRight = 0;
    u16 control = 0;
    std::deque<std::array<s16, 2>> cdInput;  ///< CD audio not yet mixed
    u32 movieVolume = fullVolume;
    Reverb reverb;
    u32 reverbOffset = 0;  ///< libspu's reverb work area start in 8-byte units (_spu_rev_offsetaddr)
    u32 reverbMode = 0;
    s32 reverbDelay = 0, reverbFeedback = 0;
    bool reverbOn = false;
    u64 sample = 0;   ///< samples mixed since start: the ADSR step phase
    u32 noiseCount = 0;
    u16 noiseLevel = 1;  ///< noise LFSR

private:
    s32 stepVoice(SpuVoice &voice, s32 noise);
    void stepEnvelope(SpuVoice &voice);
    void stepNoise();
};

/// The spu service the libspu natives run on: the runtime's.
Spu &getSpu();

/// libspu's pitch for `note` (high byte the key, low byte 1/128 steps) of a sample recorded at `sampleNote`
/// (_spu_note2pitch over the game's `_spu_note_pitch` and `_spu_fine_pitch` tables).
u16 getNotePitch(u16 sampleNote, u16 note, std::span<const u16, 12> notePitch, std::span<const u16, 128> finePitch);
}
