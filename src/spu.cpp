// Gaussian interpolation table, noise table and ADSR rates derive from PCSX-Redux
// (src/spu/gauss.h, noise.cc, adsr.cc), GPL-2.0-or-later. See LICENSE.

#include "log.h"
#include "spu.h"
#include "game.h"
#include "native_cpp.h"
#include "stall.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace smt {
namespace {
// The SPU's Gaussian interpolation table (psx-spx; PCSX-Redux src/spu/gauss.h): four taps per output sample.
constexpr s16 gaussTable[512] = {
    -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001, -0x0001,
    -0x0001, -0x0001, -0x0001, -0x0001, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0001,
    0x0001, 0x0001, 0x0001, 0x0002, 0x0002, 0x0002, 0x0003, 0x0003, 0x0003, 0x0004, 0x0004, 0x0005,
    0x0005, 0x0006, 0x0007, 0x0007, 0x0008, 0x0009, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E,
    0x000F, 0x0010, 0x0011, 0x0012, 0x0013, 0x0015, 0x0016, 0x0018, 0x0019, 0x001B, 0x001C, 0x001E,
    0x0020, 0x0021, 0x0023, 0x0025, 0x0027, 0x0029, 0x002C, 0x002E, 0x0030, 0x0033, 0x0035, 0x0038,
    0x003A, 0x003D, 0x0040, 0x0043, 0x0046, 0x0049, 0x004D, 0x0050, 0x0054, 0x0057, 0x005B, 0x005F,
    0x0063, 0x0067, 0x006B, 0x006F, 0x0074, 0x0078, 0x007D, 0x0082, 0x0087, 0x008C, 0x0091, 0x0096,
    0x009C, 0x00A1, 0x00A7, 0x00AD, 0x00B3, 0x00BA, 0x00C0, 0x00C7, 0x00CD, 0x00D4, 0x00DB, 0x00E3,
    0x00EA, 0x00F2, 0x00FA, 0x0101, 0x010A, 0x0112, 0x011B, 0x0123, 0x012C, 0x0135, 0x013F, 0x0148,
    0x0152, 0x015C, 0x0166, 0x0171, 0x017B, 0x0186, 0x0191, 0x019C, 0x01A8, 0x01B4, 0x01C0, 0x01CC,
    0x01D9, 0x01E5, 0x01F2, 0x0200, 0x020D, 0x021B, 0x0229, 0x0237, 0x0246, 0x0255, 0x0264, 0x0273,
    0x0283, 0x0293, 0x02A3, 0x02B4, 0x02C4, 0x02D6, 0x02E7, 0x02F9, 0x030B, 0x031D, 0x0330, 0x0343,
    0x0356, 0x036A, 0x037E, 0x0392, 0x03A7, 0x03BC, 0x03D1, 0x03E7, 0x03FC, 0x0413, 0x042A, 0x0441,
    0x0458, 0x0470, 0x0488, 0x04A0, 0x04B9, 0x04D2, 0x04EC, 0x0506, 0x0520, 0x053B, 0x0556, 0x0572,
    0x058E, 0x05AA, 0x05C7, 0x05E4, 0x0601, 0x061F, 0x063E, 0x065C, 0x067C, 0x069B, 0x06BB, 0x06DC,
    0x06FD, 0x071E, 0x0740, 0x0762, 0x0784, 0x07A7, 0x07CB, 0x07EF, 0x0813, 0x0838, 0x085D, 0x0883,
    0x08A9, 0x08D0, 0x08F7, 0x091E, 0x0946, 0x096F, 0x0998, 0x09C1, 0x09EB, 0x0A16, 0x0A40, 0x0A6C,
    0x0A98, 0x0AC4, 0x0AF1, 0x0B1E, 0x0B4C, 0x0B7A, 0x0BA9, 0x0BD8, 0x0C07, 0x0C38, 0x0C68, 0x0C99,
    0x0CCB, 0x0CFD, 0x0D30, 0x0D63, 0x0D97, 0x0DCB, 0x0E00, 0x0E35, 0x0E6B, 0x0EA1, 0x0ED7, 0x0F0F,
    0x0F46, 0x0F7F, 0x0FB7, 0x0FF1, 0x102A, 0x1065, 0x109F, 0x10DB, 0x1116, 0x1153, 0x118F, 0x11CD,
    0x120B, 0x1249, 0x1288, 0x12C7, 0x1307, 0x1347, 0x1388, 0x13C9, 0x140B, 0x144D, 0x1490, 0x14D4,
    0x1517, 0x155C, 0x15A0, 0x15E6, 0x162C, 0x1672, 0x16B9, 0x1700, 0x1747, 0x1790, 0x17D8, 0x1821,
    0x186B, 0x18B5, 0x1900, 0x194B, 0x1996, 0x19E2, 0x1A2E, 0x1A7B, 0x1AC8, 0x1B16, 0x1B64, 0x1BB3,
    0x1C02, 0x1C51, 0x1CA1, 0x1CF1, 0x1D42, 0x1D93, 0x1DE5, 0x1E37, 0x1E89, 0x1EDC, 0x1F2F, 0x1F82,
    0x1FD6, 0x202A, 0x207F, 0x20D4, 0x2129, 0x217F, 0x21D5, 0x222C, 0x2282, 0x22DA, 0x2331, 0x2389,
    0x23E1, 0x2439, 0x2492, 0x24EB, 0x2545, 0x259E, 0x25F8, 0x2653, 0x26AD, 0x2708, 0x2763, 0x27BE,
    0x281A, 0x2876, 0x28D2, 0x292E, 0x298B, 0x29E7, 0x2A44, 0x2AA1, 0x2AFF, 0x2B5C, 0x2BBA, 0x2C18,
    0x2C76, 0x2CD4, 0x2D33, 0x2D91, 0x2DF0, 0x2E4F, 0x2EAE, 0x2F0D, 0x2F6C, 0x2FCC, 0x302B, 0x308B,
    0x30EA, 0x314A, 0x31AA, 0x3209, 0x3269, 0x32C9, 0x3329, 0x3389, 0x33E9, 0x3449, 0x34A9, 0x3509,
    0x3569, 0x35C9, 0x3629, 0x3689, 0x36E8, 0x3748, 0x37A8, 0x3807, 0x3867, 0x38C6, 0x3926, 0x3985,
    0x39E4, 0x3A43, 0x3AA2, 0x3B00, 0x3B5F, 0x3BBD, 0x3C1B, 0x3C79, 0x3CD7, 0x3D35, 0x3D92, 0x3DEF,
    0x3E4C, 0x3EA9, 0x3F05, 0x3F62, 0x3FBD, 0x4019, 0x4074, 0x40D0, 0x412A, 0x4185, 0x41DF, 0x4239,
    0x4292, 0x42EB, 0x4344, 0x439C, 0x43F4, 0x444C, 0x44A3, 0x44FA, 0x4550, 0x45A6, 0x45FC, 0x4651,
    0x46A6, 0x46FA, 0x474E, 0x47A1, 0x47F4, 0x4846, 0x4898, 0x48E9, 0x493A, 0x498A, 0x49D9, 0x4A29,
    0x4A77, 0x4AC5, 0x4B13, 0x4B5F, 0x4BAC, 0x4BF7, 0x4C42, 0x4C8D, 0x4CD7, 0x4D20, 0x4D68, 0x4DB0,
    0x4DF7, 0x4E3E, 0x4E84, 0x4EC9, 0x4F0E, 0x4F52, 0x4F95, 0x4FD7, 0x5019, 0x505A, 0x509A, 0x50DA,
    0x5118, 0x5156, 0x5194, 0x51D0, 0x520C, 0x5247, 0x5281, 0x52BA, 0x52F3, 0x532A, 0x5361, 0x5397,
    0x53CC, 0x5401, 0x5434, 0x5467, 0x5499, 0x54CA, 0x54FA, 0x5529, 0x5558, 0x5585, 0x55B2, 0x55DE,
    0x5609, 0x5632, 0x565B, 0x5684, 0x56AB, 0x56D1, 0x56F6, 0x571B, 0x573E, 0x5761, 0x5782, 0x57A3,
    0x57C3, 0x57E2, 0x57FF, 0x581C, 0x5838, 0x5853, 0x586D, 0x5886, 0x589E, 0x58B5, 0x58CB, 0x58E0,
    0x58F4, 0x5907, 0x5919, 0x592A, 0x593A, 0x5949, 0x5958, 0x5965, 0x5971, 0x597C, 0x5986, 0x598F,
    0x5997, 0x599E, 0x59A4, 0x59A9, 0x59AD, 0x59B0, 0x59B2, 0x59B3,
};

// ADPCM prediction filters, in 1/64.
constexpr s32 adpcmFilters[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
constexpr u8 blockEnd = 1, blockRepeat = 2, blockLoopStart = 4;

// The pitch counter is 16.16 samples; key-on starts it four samples ahead, so the first output already has four
// decoded samples in the interpolation window (Redux, measured at pitches 0x2000, 0x1300 and 0x1500).
constexpr u32 counterUnit = 0x10000;
constexpr u32 keyOnCounter = 4 * counterUnit;
constexpr u16 maxPitch = 0x4000;

// ADSR and sweep rates (psx-spx; Redux src/spu/adsr.cc): a rate below 48 steps every sample by a shifted amount,
// a higher one steps by 7-(rate&3) or -8+(rate&3) every 2^(rate/4-11) samples. Steps land at a fixed phase of the
// sample count (Redux, measured).
constexpr u64 envelopeStepPhase = 79;
constexpr s32 exponentialKnee = 0x6000;  // above it an exponential increase steps 8 rates slower
constexpr u32 frozenRate = 0x7F;
constexpr u32 frozenReleaseRate = 0x1F;

s32 getRatePeriod(u32 rate) { return rate < 48 ? 1 : 1 << (std::min(rate >> 2, 26u) - 11); }
s32 getRateIncrease(u32 rate) { return rate < 48 ? (7 - static_cast<s32>(rate & 3)) << (11 - (rate >> 2)) : 7 - static_cast<s32>(rate & 3); }
s32 getRateDecrease(u32 rate) { return rate < 48 ? (-8 + static_cast<s32>(rate & 3)) * (1 << (11 - (rate >> 2))) : -8 + static_cast<s32>(rate & 3); }
bool isStepDue(u32 rate, u64 sample) {
    const u64 period = static_cast<u64>(getRatePeriod(rate));
    return ((sample + envelopeStepPhase) & (period - 1)) == period >> 1;
}

// The noise LFSR's feedback bit (bits 15, 12, 11, 10 and 1) by bits 15-10, and the eighths of the noise period on
// which it clocks for steps 0-3 (Redux src/spu/noise.cc, measured).
constexpr u8 noiseFeedback[64] = {1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1};
constexpr u8 noiseSlots[4] = {0x55, 0x57, 0x77, 0x7F};

// The reverb's 39-tap half-band filter, 44100 to 22050 Hz and back (Redux src/spu/reverb.cc).
constexpr std::array<s32, 39> reverbFilter = {-0x0001, 0x0000, 0x0002, 0x0000, -0x000A, 0x0000, 0x0023, 0x0000, -0x0067, 0x0000,
    0x010A, 0x0000, -0x0268, 0x0000, 0x0534, 0x0000, -0x0B90, 0x0000, 0x2806, 0x4000, 0x2806, 0x0000, -0x0B90, 0x0000,
    0x0534, 0x0000, -0x0268, 0x0000, 0x010A, 0x0000, -0x0067, 0x0000, 0x0023, 0x0000, -0x000A, 0x0000, 0x0002, 0x0000,
    -0x0001};
constexpr u32 reverbEnd = spuRamSize / 2;  // halfwords

s32 clamp16(s32 value) { return std::clamp(value, -0x8000, 0x7FFF); }
s32 multiply15(s32 a, s32 b) { return static_cast<s32>((static_cast<s64>(a) * b) >> 15); }

constexpr u32 initBlockAddress = 0x1000;
constexpr u16 initPitch = 0x3FFF;
}

void Volume::set(u16 value) {
    word = value;
    counter = 0;
    if (!(word & 0x8000)) {
        const s32 fixed = word & 0x7FFF;
        level = (fixed & 0x4000 ? fixed - 0x8000 : fixed) * 2;
    }
}

void Volume::step() {
    if (!(word & 0x8000))
        return;
    const bool exponential = word & 0x4000, decrease = word & 0x2000, negative = word & 0x1000;
    u32 shift = (word >> 2) & 31;
    const s32 rateStep = word & 3;
    if (shift == 31 && rateStep == 3)
        return;
    if (exponential && !decrease && level >= exponentialKnee)
        shift += 2;
    const u32 interval = shift > 11 ? 1u << (shift - 11) : 1;
    s32 delta = decrease != negative || (exponential && decrease) ? -8 + rateStep : 7 - rateStep;
    if (shift < 11)
        delta *= 1 << (11 - shift);
    if (++counter < interval)
        return;
    counter = 0;
    if (exponential && decrease)
        delta = (delta * level) >> 15;
    level += delta;
    if (!decrease)
        level = std::clamp(level, -0x8000, 0x7FFF);
    else
        level = negative ? std::clamp(level, -0x8000, 0) : std::clamp(level, 0, 0x7FFF);
}

u8 Adpcm::decodeBlock(const u8 *block) {
    const u32 filter = std::min<u32>(block[0] >> 4, 4);
    // Shifts 13-15 act as 9 (psx-spx).
    const u32 shift = (block[0] & 0xF) > 12 ? 9 : block[0] & 0xF;
    for (u32 i = 0; i < adpcmBlockSamples; ++i) {
        const s32 nibble = (block[2 + i / 2] >> (i & 1) * 4) & 0xF;
        const s32 raw = static_cast<s16>(nibble << 12) >> shift;
        const s32 predicted = (history[0] * adpcmFilters[filter][0] + history[1] * adpcmFilters[filter][1] + 32) >> 6;
        const s32 sample = clamp16(raw + predicted);
        samples[i] = static_cast<s16>(sample);
        history[1] = history[0];
        history[0] = sample;
    }
    return block[1];
}

void Reverb::setStart(u32 offset) {
    // Offsets 0x200 and below would reach the capture buffers; libspu's table gives none.
    const u32 halfwords = offset == 0xFFFF || offset <= 0x200 ? 0 : offset << 2;
    if (halfwords != start)
        start = current = halfwords;
}

std::array<s32, 2> Reverb::mix(s32 left, s32 right, std::vector<u8> &ram, bool write) {
    if (!start)
        return {0, 0};
    auto *buffer = reinterpret_cast<s16 *>(ram.data());
    const u32 size = reverbEnd - start;
    auto locate = [&](s32 offset, s32 extra) {
        const s64 position = static_cast<s64>(offset) * 4 + current + extra - start;
        const s64 length = size;
        return start + static_cast<u32>((position % length + length) % length);
    };
    auto read = [&](u32 word, s32 extra = 0) -> s32 { return buffer[locate(words[word], extra)]; };
    auto store = [&](u32 word, s32 value) {
        if (write)
            buffer[locate(words[word], 0)] = static_cast<s16>(clamp16(value));
    };
    std::copy_backward(inputLeft.begin(), inputLeft.end() - 1, inputLeft.end());
    std::copy_backward(inputRight.begin(), inputRight.end() - 1, inputRight.end());
    inputLeft[0] = left;
    inputRight[0] = right;
    const bool leftTick = ++ticks & 1;
    const auto &input = leftTick ? inputLeft : inputRight;
    s64 decimated = 0;
    for (u32 i = 0; i < input.size(); ++i)
        decimated += static_cast<s64>(reverbFilter[i]) * input[i];
    const s32 in = clamp16(static_cast<s32>(decimated >> 15));
    const u32 side = leftTick ? 0 : 1;
    const s32 inCoef = words[inCoefL + side];
    const s32 sameInput = clamp16(multiply15(read(iirSrcA0 + side), words[iirCoef]) + multiply15(in, inCoef));
    const s32 otherInput = clamp16(multiply15(read(iirSrcB0 - side), words[iirCoef]) + multiply15(in, inCoef));
    store(iirDestA0 + side, multiply15(sameInput, words[iirAlpha]) + multiply15(read(iirDestA0 + side, -1), 0x8000 - words[iirAlpha]));
    store(iirDestB0 + side, multiply15(otherInput, words[iirAlpha]) + multiply15(read(iirDestB0 + side, -1), 0x8000 - words[iirAlpha]));
    s32 out = clamp16(multiply15(read(accSrcA0 + side), words[accCoefA]) + multiply15(read(accSrcB0 + side), words[accCoefB]) +
        multiply15(read(accSrcC0 + side), words[accCoefC]) + multiply15(read(accSrcD0 + side), words[accCoefD]));
    const s32 tapA = buffer[locate(words[mixDestA0 + side] - words[fbSrcA], 0)];
    out = clamp16(out - multiply15(tapA, words[fbAlpha]));
    store(mixDestA0 + side, out);
    out = clamp16(multiply15(out, words[fbAlpha]) + tapA);
    const s32 tapB = buffer[locate(words[mixDestB0 + side] - words[fbSrcB], 0)];
    out = clamp16(out - multiply15(tapB, words[fbX]));
    store(mixDestB0 + side, out);
    out = clamp16(multiply15(out, words[fbX]) + tapB);
    auto &output = leftTick ? outputLeft : outputRight;
    std::copy_backward(output.begin(), output.end() - 1, output.end());
    output[0] = multiply15(out, leftTick ? volumeLeft : volumeRight);
    if (!leftTick && ++current >= reverbEnd)
        current = start;
    // The side computed now is interpolated back to 44100 Hz; the other one takes its delayed middle tap.
    auto interpolate = [](const std::array<s32, 20> &history) {
        s64 sum = 0;
        for (u32 i = 0; i < reverbFilter.size(); i += 2)
            sum += static_cast<s64>(reverbFilter[i]) * history[i / 2];
        return static_cast<s32>(sum >> 14);
    };
    return leftTick ? std::array{interpolate(outputLeft), outputRight[9]} : std::array{outputLeft[9], interpolate(outputRight)};
}

Spu::Spu() : ram(spuRamSize) { reset(); }

void Spu::reset() {
    for (SpuVoice &voice : voices) {
        voice = {};
        voice.pitch = initPitch;
        voice.start = voice.address = voice.repeat = initBlockAddress;
    }
    mainLeft.set(0);
    mainRight.set(0);
    cdVolumeLeft = cdVolumeRight = extVolumeLeft = extVolumeRight = 0;
    control = spuControlEnable | spuControlUnmute;
    reverb = {};
    reverbOffset = reverbMode = 0;
    reverbDelay = reverbFeedback = 0;
    reverbOn = false;
    noiseCount = 0;
    noiseLevel = 1;
    blocks.clear();
}

void Spu::initMalloc() { blocks.clear(); }

s32 Spu::allocate(u32 size) {
    size = (size + 7) & ~7u;
    u32 start = spuAllocStart;
    for (const auto &[address, length] : blocks) {
        if (address - start >= size)
            break;
        start = address + length;
    }
    if (size == 0 || spuRamSize - start < size)
        return -1;
    blocks[start] = size;
    return static_cast<s32>(start);
}

bool Spu::free(u32 address) { return blocks.erase(address) != 0; }

bool Spu::isAllocatedAbove(u32 address) const {
    return !blocks.empty() && std::prev(blocks.end())->first + std::prev(blocks.end())->second > address;
}

void Spu::write(const u8 *source, u32 size) {
    if (transferAddress > spuRamSize || size > spuRamSize - transferAddress) {
        logError("%s: %x+%x outside SPU RAM", __func__, transferAddress, size);
        std::abort();
    }
    std::memcpy(&ram[transferAddress], source, size);
    transferAddress += size;
}

void Spu::keyOn(u32 bits) {
    for (u32 i = 0; i < spuVoices; ++i) {
        if (!(bits >> i & 1))
            continue;
        SpuVoice &voice = voices[i];
        voice.address = voice.start;
        voice.adpcm.history[0] = voice.adpcm.history[1] = 0;
        voice.sampleIndex = adpcmBlockSamples;
        voice.blockFlags = 0;
        voice.window = {};
        voice.windowPosition = 0;
        voice.counter = keyOnCounter;
        voice.phase = EnvelopePhase::attack;
        voice.envelope = 0;
    }
}

void Spu::keyOff(u32 bits) {
    for (u32 i = 0; i < spuVoices; ++i)
        if (bits >> i & 1 && voices[i].phase != EnvelopePhase::off)
            voices[i].phase = EnvelopePhase::release;
}

void Spu::stepEnvelope(SpuVoice &voice) {
    s32 &level = voice.envelope;
    switch (voice.phase) {
    case EnvelopePhase::attack: {
        u32 rate = (voice.adsr1 >> 8) & 0x7F;
        if (rate == frozenRate)
            return;
        if (voice.adsr1 & 0x8000 && level >= exponentialKnee)
            rate = std::min(rate + 8, 0x7Fu);
        if (isStepDue(rate, sample))
            level += getRateIncrease(rate);
        if (level >= envelopeMax) {
            level = envelopeMax;
            voice.phase = EnvelopePhase::decay;
        }
        return;
    }
    case EnvelopePhase::decay: {
        const u32 rate = ((voice.adsr1 >> 4) & 0xF) * 4;
        if (!isStepDue(rate, sample))
            return;
        level = std::max(level + ((getRateDecrease(rate) * level) >> 15), 0);
        if (((level >> 11) & 0xF) <= (voice.adsr1 & 0xF))
            voice.phase = EnvelopePhase::sustain;
        return;
    }
    case EnvelopePhase::sustain: {
        u32 rate = (voice.adsr2 >> 6) & 0x7F;
        const bool exponential = voice.adsr2 & 0x8000;
        if (rate == frozenRate)
            return;
        if (!(voice.adsr2 & 0x4000)) {
            if (exponential && level >= exponentialKnee)
                rate = std::min(rate + 8, 0x7Fu);
            if (isStepDue(rate, sample))
                level = std::min(level + getRateIncrease(rate), envelopeMax);
        } else if (isStepDue(rate, sample)) {
            const s32 decrease = getRateDecrease(rate);
            level = std::max(level + (exponential ? (decrease * level) >> 15 : decrease), 0);
        }
        return;
    }
    case EnvelopePhase::release: {
        const u32 coarse = voice.adsr2 & 0x1F;
        if (coarse == frozenReleaseRate)
            return;
        const u32 rate = coarse * 4;
        if (isStepDue(rate, sample)) {
            const s32 decrease = getRateDecrease(rate);
            level += voice.adsr2 & 0x20 ? (decrease * level) >> 15 : decrease;
        }
        if (level <= 0) {
            level = 0;
            voice.phase = EnvelopePhase::off;
        }
        return;
    }
    case EnvelopePhase::off:
        return;
    }
}

void Spu::stepNoise() {
    const u32 clock = (control & spuControlNoiseClock) >> 8;
    const u32 period = 0x20000u >> (clock >> 2);
    noiseCount = (noiseCount + 1) % period;
    // The eighths of the period that start within this sample; the fastest rate puts two in one sample.
    const u32 first = (noiseCount * 8 + period - 1) / period;
    const u32 last = ((noiseCount + 1) * 8 + period - 1) / period;
    const u32 covered = ((1u << last) - 1) & ~((1u << first) - 1);
    if (noiseSlots[clock & 3] & covered)
        noiseLevel = static_cast<u16>(noiseLevel << 1 | noiseFeedback[(noiseLevel >> 10) & 63]);
}

s32 Spu::stepVoice(SpuVoice &voice, s32 noise) {
    while (voice.counter >= counterUnit) {
        if (voice.sampleIndex == adpcmBlockSamples) {
            if (voice.blockFlags & blockEnd) {
                // The end of a sample: a repeat continues at the repeat address, otherwise the voice falls silent.
                voice.address = voice.repeat;
                if (!(voice.blockFlags & blockRepeat)) {
                    voice.phase = EnvelopePhase::off;
                    voice.envelope = 0;
                    return 0;
                }
            }
            voice.blockFlags = voice.adpcm.decodeBlock(&ram[voice.address]);
            if (voice.blockFlags & blockLoopStart)
                voice.repeat = voice.address;
            voice.address = (voice.address + adpcmBlockSize) & (spuRamSize - 1);
            voice.sampleIndex = 0;
        }
        voice.window[voice.windowPosition] = voice.adpcm.samples[voice.sampleIndex++];
        voice.windowPosition = (voice.windowPosition + 1) & 3;
        voice.counter -= counterUnit;
    }
    s32 value = noise;
    if (!voice.noise) {
        const u32 i = (voice.counter >> 8) & 0xFF;
        const u32 p = voice.windowPosition;
        // Each product keeps one bit below its last, which the sum drops once all four are in (Redux, measured).
        value = (gaussTable[0x0FF - i] * voice.window[p]) >> 14;
        value += (gaussTable[0x1FF - i] * voice.window[(p + 1) & 3]) >> 14;
        value += (gaussTable[0x100 + i] * voice.window[(p + 2) & 3]) >> 14;
        value += (gaussTable[i] * voice.window[(p + 3) & 3]) >> 14;
        value >>= 1;
    }
    stepEnvelope(voice);
    voice.counter += static_cast<u32>(std::min(voice.pitch, maxPitch)) << 4;
    return (value * voice.envelope) >> 15;
}

void Spu::mix(std::span<s16> out) {
    std::lock_guard lock(mutex);
    const bool unmuted = control & spuControlUnmute;
    for (std::size_t n = 0; n + 1 < out.size(); n += 2, ++sample) {
        stepNoise();
        const s32 noise = static_cast<s16>(noiseLevel);
        s32 left = 0, right = 0, reverbLeft = 0, reverbRight = 0;
        for (SpuVoice &voice : voices) {
            voice.left.step();
            voice.right.step();
            if (voice.phase == EnvelopePhase::off)
                continue;
            s32 value = stepVoice(voice, noise);
            if (!unmuted)
                value = 0;
            const s32 voiceLeft = (value * voice.left.level) >> 15, voiceRight = (value * voice.right.level) >> 15;
            left += voiceLeft;
            right += voiceRight;
            if (voice.reverb) {
                reverbLeft += voiceLeft;
                reverbRight += voiceRight;
            }
        }
        // CD frames are taken whether or not the input is on.
        std::array<s16, 2> cd{};
        if (!cdInput.empty()) {
            cd = cdInput.front();
            cdInput.pop_front();
        }
        if (control & spuControlCdAudio) {
            s32 cdLeft = cd[0] * static_cast<s16>(cdVolumeLeft) / 0x8000, cdRight = cd[1] * static_cast<s16>(cdVolumeRight) / 0x8000;
            if (movieVolume != fullVolume) {
                cdLeft = cdLeft * static_cast<s32>(movieVolume) / static_cast<s32>(fullVolume);
                cdRight = cdRight * static_cast<s32>(movieVolume) / static_cast<s32>(fullVolume);
            }
            left += cdLeft;
            right += cdRight;
            if (control & spuControlCdReverb) {
                reverbLeft += cdLeft;
                reverbRight += cdRight;
            }
        }
        const auto wet = reverb.mix(reverbLeft, reverbRight, ram, control & spuControlReverb);
        mainLeft.step();
        mainRight.step();
        out[n] = static_cast<s16>(clamp16(multiply15(left + wet[0], mainLeft.level)));
        out[n + 1] = static_cast<s16>(clamp16(multiply15(right + wet[1], mainRight.level)));
    }
}

void Spu::setMovieVolume(u32 percent) {
    std::lock_guard hold(mutex);
    movieVolume = percent;
}

void Spu::queueCdAudio(std::span<const s16> frames) {
    std::lock_guard lock(mutex);
    for (std::size_t n = 0; n + 1 < frames.size(); n += 2)
        cdInput.push_back({frames[n], frames[n + 1]});
}

u16 getNotePitch(u16 sampleNote, u16 note, std::span<const u16, 12> notePitch, std::span<const u16, 128> finePitch) {
    const s32 fine = (note & 0xFF) + (sampleNote & 0xFF);
    const s32 key = static_cast<s16>((note >> 8) + (fine >> 7) - (sampleNote >> 8));
    s32 octave = key / 12 - 2;
    s32 tone = key % 12;
    if (tone < 0) {
        tone += 12;
        octave = key / 12 - 3;
    }
    if (octave >= 0)
        return 0x3FFF;
    const u32 pitch = (static_cast<u32>(notePitch[static_cast<u32>(tone)]) * finePitch[static_cast<u32>(fine & 0x7F)]) >> 16;
    return static_cast<u16>((pitch + (1u << (-octave - 1))) >> -octave);
}
}

// Natives of libspu: replace.tsv rows "spu service". Each transcribes the libspu function and stores the values it
// would write to the SPU registers in Spu's fields, under spu.mutex.
using namespace smt;

namespace {
Spu &spu() { return getSpu(); }

// Takes spu.mutex, timing the wait when the mix holds it.
std::unique_lock<std::mutex> lockSpu(Spu &s) {
    std::unique_lock lock(s.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        const StallTimer timer(StallKind::spu);
        lock.lock();
    }
    return lock;
}

// libspu's tables in the game's data.
constexpr u32 reverbStartTable = 0x800ae8a4;   // _spu_rev_startaddr: 10 work area starts, 8-byte units
constexpr u32 reverbPresetTable = 0x800aea14;  // SpuSetReverbModeParam_tbl: 10 presets of a mask and 32 words
constexpr u32 reverbPresetSize = 68;
constexpr u32 notePitchTable = 0x800ae8f4;     // _spu_note_pitch
constexpr u32 finePitchTable = 0x800ae90c;     // _spu_fine_pitch
constexpr u32 initBlockTable = 0x800ae3c4;     // _spu_init_block: the silent block voices start at
constexpr u32 reverbModes = 10;
constexpr u32 voiceMask = 0xFFFFFF;

// libspu's SPU_OFF, SPU_ON and SPU_BIT for the voice bit functions.
constexpr s32 spuOff = 0, spuOn = 1, spuBit = 8;

u32 getReverbStart(u32 mode) { return at<u32>(findGameAddress(reverbStartTable) + mode * 4); }

// The volume word of a SpuVoiceAttr or SpuCommonAttr volume: modes 1-7 make a sweep with the volume (0..127) as its
// rate, anything else a fixed level.
u16 getVolumeWord(s16 volume, u16 mode, bool useMode) {
    if (!useMode || mode < 1 || mode > 7)
        return static_cast<u16>(volume) & 0x7FFF;
    const u16 sweep = static_cast<u16>(0x8000 + (mode - 1) * 0x1000);
    return sweep | static_cast<u16>(std::clamp<s16>(volume, 0, 127));
}

// Changes the voices with `flag` set as _SpuSetAnyVoice: on 0 clears bits, 1 sets them, 8 assigns them.
// @return the voices now set
u32 setVoiceFlags(bool SpuVoice::*flag, s32 on, u32 bits) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    for (u32 i = 0; i < spuVoices; ++i) {
        const bool bit = bits >> i & 1;
        if (on == spuBit)
            s.voices[i].*flag = bit;
        else if (bit && (on == spuOn || on == spuOff))
            s.voices[i].*flag = on == spuOn;
    }
    u32 set = 0;
    for (u32 i = 0; i < spuVoices; ++i)
        set |= static_cast<u32>(s.voices[i].*flag) << i;
    return set & voiceMask;
}

u32 getVoiceFlags(bool SpuVoice::*flag) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    u32 set = 0;
    for (u32 i = 0; i < spuVoices; ++i)
        set |= static_cast<u32>(s.voices[i].*flag) << i;
    return set;
}

// _spu_setReverbAttr: writes word i of `words` when mask bit i is set, all of them for mask 0.
void setReverbWords(Spu &s, u32 mask, const s16 *words) {
    for (u32 i = 0; i < reverbWordCount; ++i)
        if (!mask || mask >> i & 1)
            s.reverb.words[i] = words[i];
}

// The SpuSetReverbModeParam working copy of a preset: a mask and the 32 reverb words.
struct ReverbPreset {
    u32 mask;
    s16 words[reverbWordCount];
};

ReverbPreset getReverbPreset(u32 mode) {
    ReverbPreset preset;
    const u8 *source = getBytes(findGameAddress(reverbPresetTable) + mode * reverbPresetSize);
    std::memcpy(&preset.mask, source, 4);
    std::memcpy(preset.words, source + 4, sizeof(preset.words));
    return preset;
}
}

extern "C" u32 _SpuInit(s32 p0) {
    (void)p0;
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.reset();
    std::memcpy(&s.ram[initBlockAddress], getBytes(findGameAddress(initBlockTable)), adpcmBlockSize);
    s.reverbOffset = getReverbStart(0);
    s.reverb.setStart(s.reverbOffset);
    return 0;
}

extern "C" void SpuInit(void) { _SpuInit(0); }

extern "C" s32 SpuStart(void) { return 0; }

extern "C" void SpuQuit(void) {}

extern "C" s32 SpuSetCommonAttr(u32 p0) {
    const u32 mask = at<u32>(p0);
    const bool all = mask == 0;
    auto has = [&](u32 bit) { return all || (mask & bit); };
    Spu &s = spu();
    const auto lock = lockSpu(s);
    if (has(1))
        s.mainLeft.set(getVolumeWord(at<s16>(p0 + 4), at<u16>(p0 + 8), has(4)));
    if (has(2))
        s.mainRight.set(getVolumeWord(at<s16>(p0 + 6), at<u16>(p0 + 10), has(8)));
    if (has(0x40))
        s.cdVolumeLeft = at<u16>(p0 + 16);
    if (has(0x80))
        s.cdVolumeRight = at<u16>(p0 + 18);
    if (has(0x400))
        s.extVolumeLeft = at<u16>(p0 + 28);
    if (has(0x800))
        s.extVolumeRight = at<u16>(p0 + 30);
    auto setControl = [&](u32 bit, u32 offset, u16 flag) {
        if (has(bit))
            s.control = at<u32>(p0 + offset) ? s.control | flag : s.control & ~flag;
    };
    setControl(0x100, 20, spuControlCdReverb);
    setControl(0x200, 24, spuControlCdAudio);
    setControl(0x1000, 32, spuControlExtReverb);
    setControl(0x2000, 36, spuControlExtAudio);
    return 0;
}

extern "C" void SpuSetVoiceAttr(u32 p0) {
    const u32 voiceBits = at<u32>(p0);
    const u32 mask = at<u32>(p0 + 4);
    const bool all = mask == 0;
    auto has = [&](u32 bit) { return all || (mask & bit); };
    const u16 note = at<u16>(p0 + 22), sampleNote = at<u16>(p0 + 24);
    const s16 volumeLeft = at<s16>(p0 + 8), volumeRight = at<s16>(p0 + 10);
    const u16 volumeModeLeft = at<u16>(p0 + 12), volumeModeRight = at<u16>(p0 + 14);
    const u32 address = at<u32>(p0 + 28), loopAddress = at<u32>(p0 + 32);
    const u32 attackMode = at<u32>(p0 + 36), sustainMode = at<u32>(p0 + 40), releaseMode = at<u32>(p0 + 44);
    const u16 attack = std::min<u16>(at<u16>(p0 + 48), 0x7F), decay = std::min<u16>(at<u16>(p0 + 50), 0xF);
    const u16 sustain = std::min<u16>(at<u16>(p0 + 52), 0x7F), release = std::min<u16>(at<u16>(p0 + 54), 0x1F);
    const u16 sustainLevel = std::min<u16>(at<u16>(p0 + 56), 0xF);
    const std::span<const u16, 12> notePitch(reinterpret_cast<const u16 *>(getBytes(findGameAddress(notePitchTable))), 12);
    const std::span<const u16, 128> finePitch(reinterpret_cast<const u16 *>(getBytes(findGameAddress(finePitchTable))), 128);
    Spu &s = spu();
    const auto lock = lockSpu(s);
    for (u32 i = 0; i < spuVoices; ++i) {
        if (!(voiceBits >> i & 1))
            continue;
        SpuVoice &voice = s.voices[i];
        if (has(0x10))
            voice.pitch = at<u16>(p0 + 20);
        if (has(0x40))
            voice.sampleNote = sampleNote;
        if (has(0x20))
            voice.pitch = getNotePitch(voice.sampleNote, note, notePitch, finePitch);
        if (has(1))
            voice.left.set(getVolumeWord(volumeLeft, volumeModeLeft, has(4)));
        if (has(2))
            voice.right.set(getVolumeWord(volumeRight, volumeModeRight, has(8)));
        if (has(0x80))
            voice.start = address & ~7u;
        if (has(0x10000))
            voice.repeat = loopAddress & ~7u;
        if (has(0x20000))
            voice.adsr1 = at<u16>(p0 + 58);
        if (has(0x40000))
            voice.adsr2 = at<u16>(p0 + 60);
        if (has(0x800)) {
            const u16 exponential = attackMode == 5 && has(0x100) ? 0x80 : 0;
            voice.adsr1 = static_cast<u16>((voice.adsr1 & 0xFF) | (attack | exponential) << 8);
        }
        if (has(0x1000))
            voice.adsr1 = static_cast<u16>((voice.adsr1 & 0xFF0F) | decay << 4);
        if (has(0x2000)) {
            u16 modeBits = 0x100;
            if (has(0x200)) {
                switch (sustainMode) {
                case 1: modeBits = 0; break;
                case 5: modeBits = 0x200; break;
                case 7: modeBits = 0x300; break;
                default: break;
                }
            }
            voice.adsr2 = static_cast<u16>((voice.adsr2 & 0x3F) | (sustain | modeBits) << 6);
        }
        if (has(0x4000)) {
            const u16 exponential = releaseMode == 7 && has(0x400) ? 0x20 : 0;
            voice.adsr2 = static_cast<u16>((voice.adsr2 & 0xFFC0) | release | exponential);
        }
        if (has(0x8000))
            voice.adsr1 = static_cast<u16>((voice.adsr1 & 0xFFF0) | sustainLevel);
    }
}

extern "C" s32 SpuSetReverb(s32 p0) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    if (p0 == spuOff) {
        s.reverbOn = false;
        s.control &= ~spuControlReverb;
        s.reverb.volumeLeft = s.reverb.volumeRight = 0;
    } else if (p0 == spuOn) {
        s.reverbOn = !s.isAllocatedAbove(s.reverbOffset * 8);
        s.control = s.reverbOn ? s.control | spuControlReverb : s.control & ~spuControlReverb;
    }
    return s.reverbOn;
}

extern "C" s32 SpuSetReverbModeParam(u32 p0) {
    const u32 mask = at<u32>(p0);
    const bool all = mask == 0;
    auto has = [&](u32 bit) { return all || (mask & bit); };
    Spu &s = spu();
    const auto lock = lockSpu(s);
    ReverbPreset preset{};
    bool modeSet = false, delaySet = false, feedbackSet = false, clear = false;
    if (has(1)) {
        u32 mode = at<u32>(p0 + 4);
        if (mode & 0x100) {
            mode &= ~0x100u;
            clear = true;
        }
        if (mode >= reverbModes || s.isAllocatedAbove(getReverbStart(mode) * 8))
            return -1;
        modeSet = true;
        s.reverbMode = mode;
        s.reverbOffset = getReverbStart(mode);
        preset = getReverbPreset(mode);
        s.reverbFeedback = mode == 7 ? 127 : 0;
        s.reverbDelay = mode == 7 || mode == 8 ? 127 : 0;
    }
    const bool echo = s.reverbMode == 7 || s.reverbMode == 8;
    if (has(8) && echo) {
        delaySet = true;
        if (!modeSet) {
            preset = getReverbPreset(s.reverbMode);
            preset.mask = 0x0C011C00;
        }
        s.reverbDelay = at<s32>(p0 + 12);
        const s32 delay = (s.reverbDelay << 13) / 127;
        const s32 step = (s.reverbDelay << 12) / 127;
        auto &w = preset.words;
        w[iirDestA0] = static_cast<s16>(delay - w[fbSrcA]);
        w[iirDestA1] = static_cast<s16>(step - w[fbSrcB]);
        w[iirSrcA0] = static_cast<s16>(w[iirSrcA1] + step);
        w[accSrcA0] = static_cast<s16>(w[accSrcA1] + step);
        w[mixDestA1] = static_cast<s16>(w[mixDestB1] + step);
        w[mixDestA0] = static_cast<s16>(w[mixDestB0] + step);
    }
    if (has(0x10) && echo) {
        feedbackSet = true;
        if (!modeSet) {
            if (delaySet)
                preset.mask |= 0x80;
            else {
                preset = getReverbPreset(s.reverbMode);
                preset.mask = 0x80;
            }
        }
        s.reverbFeedback = at<s32>(p0 + 16);
        preset.words[iirCoef] = static_cast<s16>(0x8100 * s.reverbFeedback / 127);
    }
    bool reverbWasOn = false;
    if (modeSet) {
        reverbWasOn = s.control & spuControlReverb;
        s.control &= ~spuControlReverb;
        s.reverb.volumeLeft = s.reverb.volumeRight = 0;
    } else {
        if (has(2))
            s.reverb.volumeLeft = at<s16>(p0 + 8);
        if (has(4))
            s.reverb.volumeRight = at<s16>(p0 + 10);
    }
    if (modeSet || delaySet || feedbackSet)
        setReverbWords(s, preset.mask, preset.words);
    if (clear) {
        const u32 from = s.reverbMode ? s.reverbOffset * 8 : spuRamSize - 0x80;
        std::fill(s.ram.begin() + from, s.ram.end(), u8{0});
    }
    if (modeSet) {
        s.reverb.setStart(s.reverbOffset);
        if (reverbWasOn)
            s.control |= spuControlReverb;
    }
    return 0;
}

extern "C" s32 SpuClearReverbWorkArea(u32 p0) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    if (p0 >= reverbModes || s.isAllocatedAbove(getReverbStart(p0) * 8))
        return -1;
    const u32 from = p0 ? getReverbStart(p0) * 8 : spuRamSize - 0x80;
    std::fill(s.ram.begin() + from, s.ram.end(), u8{0});
    return 0;
}

extern "C" s32 SpuSetNoiseClock(s32 p0) {
    const s32 clock = std::clamp(p0, 0, 0x3F);
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.control = static_cast<u16>((s.control & 0xC0FF) | clock << 8);
    return clock;
}

extern "C" s32 SpuSetTransferMode(s32 p0) {
    (void)p0;
    return 0;
}

extern "C" u32 SpuSetKey(s32 p0, s32 p1) {
    const u32 bits = static_cast<u32>(p1) & voiceMask;
    Spu &s = spu();
    const auto lock = lockSpu(s);
    if (p0 == spuOn)
        s.keyOn(bits);
    else if (p0 == spuOff)
        s.keyOff(bits);
    return bits;
}

extern "C" s32 SpuInitMalloc(s32 p0, u32 p1) {
    (void)p0, (void)p1;
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.initMalloc();
    return 0;
}

extern "C" s32 SpuMalloc(s32 p0) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    return s.allocate(static_cast<u32>(p0));
}

extern "C" void SpuFree(u32 p0) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    (void)s.free(p0);
}

extern "C" u32 SpuSetTransferStartAddr(u32 p0) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.transferAddress = p0;
    return p0;
}

extern "C" u32 SpuWrite(u32 p0, u32 p1) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.write(getBytes(p0), p1);
    return p1;
}

extern "C" u32 SpuWritePartly(u32 p0, u32 p1) { return SpuWrite(p0, p1); }

extern "C" s32 SpuIsTransferCompleted(s32 p0) {
    (void)p0;
    return 1;
}

extern "C" void SpuGetVoiceEnvelope(s32 p0, u32 p1) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    at<s16>(p1) = static_cast<s16>(s.voices[static_cast<u32>(p0) % spuVoices].envelope);
}

extern "C" s32 _spu_setInTransfer(s32 p0) {
    (void)p0;
    return 0;
}

extern "C" s32 _spu_getInTransfer(void) { return 0; }

extern "C" u32 SpuSetReverbVoice(s32 p0, u32 p1) { return setVoiceFlags(&SpuVoice::reverb, p0, p1); }

extern "C" u32 SpuSetNoiseVoice(s32 p0, u32 p1) { return setVoiceFlags(&SpuVoice::noise, p0, p1); }

extern "C" u32 SpuGetReverbVoice(void) { return getVoiceFlags(&SpuVoice::reverb); }

extern "C" u32 SpuGetNoiseVoice(void) { return getVoiceFlags(&SpuVoice::noise); }

extern "C" u32 SpuSetCommonCDVolume(u16 p0, u16 p1) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.cdVolumeLeft = p0;
    s.cdVolumeRight = p1;
    return 0;
}

extern "C" void SpuGetCommonCDVolume(u32 p0, u32 p1) {
    Spu &s = spu();
    const auto lock = lockSpu(s);
    at<s16>(p0) = static_cast<s16>(s.cdVolumeLeft);
    at<s16>(p1) = static_cast<s16>(s.cdVolumeRight);
}

// _SsInit's writes to SPU registers 1D80-1D9E from the 16 halfwords at `table`: main volume, reverb volume, key on,
// key off, FM (not modelled), noise and reverb voices; ENDX is read only.
extern "C" void spuSetCommonWords(u32 table) {
    auto word = [&](u32 i) { return at<u16>(table + i * 2); };
    auto pair = [&](u32 i) { return (word(i) | static_cast<u32>(word(i + 1)) << 16) & voiceMask; };
    Spu &s = spu();
    const auto lock = lockSpu(s);
    s.mainLeft.set(word(0));
    s.mainRight.set(word(1));
    s.reverb.volumeLeft = static_cast<s16>(word(2));
    s.reverb.volumeRight = static_cast<s16>(word(3));
    s.keyOn(pair(4));
    s.keyOff(pair(6));
    for (u32 i = 0; i < spuVoices; ++i) {
        s.voices[i].noise = pair(10) >> i & 1;
        s.voices[i].reverb = pair(12) >> i & 1;
    }
}
