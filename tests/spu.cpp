#include "game.h"
#include "memory.h"
#include "native_cpp.h"
#include "spu.h"
#include <doctest.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace smt;

namespace {
Spu testSpu;
}

Spu &smt::getSpu() { return testSpu; }

namespace {
// A 16-byte ADPCM block: filter and shift, flags, 28 nibbles low first.
using Block = std::array<u8, adpcmBlockSize>;
constexpr u8 loopFlags = 7;  // loop start, repeat, end: plays itself forever

void putBlock(Spu &spu, u32 address, const Block &block) { std::memcpy(&spu.ram[address], block.data(), block.size()); }

// Starts voice 0 at `address` with `adsr1`/`adsr2`, full volume.
SpuVoice &startVoice(Spu &spu, u32 address, u16 pitch, u16 adsr1, u16 adsr2) {
    SpuVoice &voice = spu.voices[0];
    voice.start = address;
    voice.pitch = pitch;
    voice.adsr1 = adsr1;
    voice.adsr2 = adsr2;
    voice.left.set(0x3FFF);
    voice.right.set(0x3FFF);
    spu.keyOn(1);
    return voice;
}

std::vector<s16> mix(Spu &spu, u32 frames) {
    std::vector<s16> out(frames * 2);
    spu.mix(out);
    return out;
}

// Decoded samples voice 0 has taken from SPU RAM since key on at `start`, when no block ended.
u32 getConsumed(const SpuVoice &voice, u32 start) {
    return (voice.address - start) / adpcmBlockSize * adpcmBlockSamples - (adpcmBlockSamples - voice.sampleIndex);
}

// Game memory for the natives' attribute structs.
struct Attr {
    Memory memory;
    GameAddr address = memory.getAddress(memory.getHeap().data());
    Attr() { std::memset(getBytes(address), 0, 256); }
    template <typename T>
    void set(u32 offset, T value) { at<T>(address + offset) = value; }
};

const u16 *getGameTable(u32 ps1) { return reinterpret_cast<const u16 *>(getBytes(findGameAddress(ps1))); }
}

TEST_CASE("allocations are 8-byte aligned and reuse freed space") {
    Spu spu;
    const s32 first = spu.allocate(100);
    const s32 second = spu.allocate(16);
    CHECK(first == static_cast<s32>(spuAllocStart));
    CHECK(second == first + 104);
    CHECK(spu.free(static_cast<u32>(first)));
    CHECK_FALSE(spu.free(static_cast<u32>(first)));
    CHECK(spu.allocate(50) == first);
    CHECK(spu.allocate(spuRamSize) == -1);
    spu.initMalloc();
    CHECK(spu.allocate(8) == static_cast<s32>(spuAllocStart));
}

TEST_CASE("a write copies at the transfer address and advances it") {
    Spu spu;
    const u8 bytes[] = {1, 2, 3, 4};
    spu.transferAddress = 0x2000;
    spu.write(bytes, 4);
    spu.write(bytes, 2);
    CHECK(spu.ram[0x2000] == 1);
    CHECK(spu.ram[0x2003] == 4);
    CHECK(spu.ram[0x2005] == 2);
    CHECK(spu.transferAddress == 0x2006);
}

// Expected samples by the no$psx formula: sample = clamp(nibble << 12 >> shift + (h0 * f0 + h1 * f1 + 32) >> 6).
// Block B's first: 1 + (-20480 * 60 + 32) >> 6 = 1 - 19200; block C's (filter 4, shift 13 acts as 9):
// 0x7000 >> 9 + (-3374 * 122 + -3595 * -60 + 32) >> 6 = 56 - 3061.
TEST_CASE("ADPCM blocks decode to the recorded samples, history carried across blocks") {
    Adpcm adpcm;
    const Block a = {0x00, 0x00, 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA};
    const Block b = {0x1C, 0x02, 0x21, 0x43, 0x65, 0x87, 0xA9, 0xCB, 0xED, 0x0F, 0x21, 0x43, 0x65, 0x87, 0xA9, 0xCB};
    const Block c = {0x4D, 0x01, 0x77, 0x88, 0x00, 0x11, 0xF0, 0x0F, 0x7F, 0x80, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
    const std::array<s16, 28> expectA = {0, 4096, 8192, 12288, 16384, 20480, 24576, 28672, -32768, -28672, -24576,
        -20480, -16384, -12288, -8192, -4096, 0, 4096, 8192, 12288, 16384, 20480, 24576, 28672, -32768, -28672, -24576,
        -20480};
    const std::array<s16, 28> expectB = {-19199, -17997, -16869, -15811, -14818, -13886, -13011, -12206, -11450,
        -10740, -10074, -9448, -8860, -8308, -7790, -7303, -6846, -6416, -6012, -5632, -5275, -4939, -4623, -4342,
        -4078, -3829, -3595, -3374};
    const std::array<s16, 28> expectC = {-3005, -2509, -2030, -1581, -1111, -636, -163, 294, 713, 1076, 1375, 1612,
        1776, 1930, 2014, 1966, 1876, 1741, 1592, 1427, 1276, 1135, 903, 713, 465, 162, -159, -495};
    CHECK(adpcm.decodeBlock(a.data()) == 0);
    CHECK(adpcm.samples == expectA);
    CHECK(adpcm.decodeBlock(b.data()) == 2);
    CHECK(adpcm.samples == expectB);
    CHECK(adpcm.decodeBlock(c.data()) == 1);
    CHECK(adpcm.samples == expectC);
}

TEST_CASE("a voice plays its blocks at the pitch, capped at 0x4000") {
    // Key on fills the four-sample window; each later output advances by pitch / 0x1000 samples.
    for (const auto [pitch, perOutput] : {std::pair<u16, u32>{0x1000, 1}, {0x2000, 2}, {0x0800, 0}, {0x4000, 4}, {0x5000, 4}}) {
        Spu spu;
        SpuVoice &voice = startVoice(spu, 0x2000, pitch, 0x007F, 0x1FC0);
        mix(spu, 101);
        if (perOutput)
            CHECK(getConsumed(voice, 0x2000) == 4 + 100 * perOutput);
        else
            CHECK(getConsumed(voice, 0x2000) == 4 + 50);
    }
}

TEST_CASE("an end block without repeat silences the voice") {
    Spu spu;
    putBlock(spu, 0x2000, {0x00, 0x01, 0x77, 0x77});
    SpuVoice &voice = startVoice(spu, 0x2000, 0x1000, 0x0000, 0x1FC0);
    mix(spu, 25);
    CHECK(voice.phase != EnvelopePhase::off);
    mix(spu, 1);
    CHECK(voice.phase == EnvelopePhase::off);
    CHECK(voice.envelope == 0);
}

TEST_CASE("a repeat block loops to the loop start") {
    Spu spu;
    putBlock(spu, 0x2000, {0x00, 0x04});
    putBlock(spu, 0x2010, {0x00, 0x03});
    SpuVoice &voice = startVoice(spu, 0x2000, 0x4000, 0x0000, 0x1FC0);
    mix(spu, 100);
    CHECK(voice.phase != EnvelopePhase::off);
    CHECK(voice.repeat == 0x2000);
    CHECK(voice.address >= 0x2000);
    CHECK(voice.address <= 0x2020);
}

TEST_CASE("ADSR: attack, decay to the sustain level, frozen sustain, release") {
    Spu spu;
    putBlock(spu, 0x2000, {0x00, loopFlags});
    // Attack rate 0 adds 7 << 11 per sample; decay rate 0 halves; sustain level 7 stops it at or below 0x3FFF.
    SpuVoice &voice = startVoice(spu, 0x2000, 0x1000, 0x0007, 0x1FC0);
    mix(spu, 1);
    CHECK(voice.envelope == 0x3800);
    mix(spu, 1);
    CHECK(voice.envelope == 0x7000);
    mix(spu, 1);
    CHECK(voice.envelope == envelopeMax);
    CHECK(voice.phase == EnvelopePhase::decay);
    mix(spu, 1);
    CHECK(voice.envelope == 0x3FFF);
    CHECK(voice.phase == EnvelopePhase::sustain);
    mix(spu, 1000);
    CHECK(voice.envelope == 0x3FFF);
    // Linear release rate 0 takes 8 << 11 per sample.
    spu.keyOff(1);
    mix(spu, 1);
    CHECK(voice.phase == EnvelopePhase::off);
    CHECK(voice.envelope == 0);
}

TEST_CASE("ADSR: a frozen attack stays at 0 and a slow one steps every 2^(rate/4-11) samples") {
    Spu spu;
    putBlock(spu, 0x2000, {0x00, loopFlags});
    SpuVoice &voice = startVoice(spu, 0x2000, 0x1000, 0x7F00, 0x1FC0);
    mix(spu, 500);
    CHECK(voice.envelope == 0);
    CHECK(voice.phase == EnvelopePhase::attack);
    // Rate 52: +7 every 4 samples.
    startVoice(spu, 0x2000, 0x1000, 52 << 8, 0x1FC0);
    mix(spu, 400);
    CHECK(voice.envelope == 700);
}

TEST_CASE("ADSR: exponential release scales the level down to 0") {
    Spu spu;
    putBlock(spu, 0x2000, {0x00, loopFlags});
    SpuVoice &voice = startVoice(spu, 0x2000, 0x1000, 0x000F, 0x1FC0 | 0x20);
    mix(spu, 3);
    CHECK(voice.envelope == envelopeMax);
    spu.keyOff(1);
    // Rate 0 removes half the level per sample: 0x7FFF, 0x3FFF, ... 1, 0.
    mix(spu, 1);
    CHECK(voice.envelope == 0x3FFF);
    mix(spu, 13);
    CHECK(voice.envelope == 1);
    mix(spu, 1);
    CHECK(voice.phase == EnvelopePhase::off);
}

TEST_CASE("volumes: fixed levels and a linear sweep") {
    Volume volume;
    volume.set(0x3FFF);
    CHECK(volume.level == 0x7FFE);
    volume.set(0x4000);
    CHECK(volume.level == -0x8000);
    // A sweep starts from the current level. Linear increase, rate 0: 7 << 11 per sample.
    volume.set(0);
    volume.set(0x8000);
    volume.step();
    CHECK(volume.level == 0x3800);
    volume.step();
    volume.step();
    CHECK(volume.level == 0x7FFF);
}

TEST_CASE("a voice's output is its sample times envelope and volume") {
    Spu spu;
    // Filter 0, shift 0, every nibble 1: every sample 0x1000.
    Block block{0x00, loopFlags};
    std::fill(block.begin() + 2, block.end(), u8{0x11});
    putBlock(spu, 0x2000, block);
    startVoice(spu, 0x2000, 0x1000, 0x7F00, 0x1FC0).envelope = envelopeMax;
    spu.voices[0].phase = EnvelopePhase::sustain;
    spu.voices[0].adsr2 = 0x1FC0;  // sustain frozen
    spu.mainLeft.set(0x3FFF);
    spu.mainRight.set(0x2000);
    const std::vector<s16> out = mix(spu, 8);
    // The Gaussian taps sum to about 1 for a constant input; volume 0x7FFE and main 0x7FFE each scale by ~1.
    CHECK(out[14] >= 0x0FE0);
    CHECK(out[14] <= 0x1000);
    // Main right 0x2000 is half of 0x3FFF.
    CHECK(std::abs(out[15] - out[14] / 2) <= 1);
}

TEST_CASE("reverb: silent input stays silent, an impulse comes back") {
    Spu spu;
    Attr attr;
    attr.set<u32>(0, 1);  // mode
    attr.set<u32>(4, 3);
    CHECK(SpuSetReverbModeParam(attr.address) == 0);
    spu.reverb = testSpu.reverb;
    spu.control |= spuControlReverb;
    spu.reverb.volumeLeft = spu.reverb.volumeRight = 0x4000;
    spu.mainLeft.set(0x3FFF);
    spu.mainRight.set(0x3FFF);
    std::vector<s16> out = mix(spu, 20000);
    CHECK(std::all_of(out.begin(), out.end(), [](s16 v) { return v == 0; }));
    Block block{0x00, 0x01, 0x07};  // one loud sample, then the end
    putBlock(spu, 0x2000, block);
    startVoice(spu, 0x2000, 0x1000, 0x0000, 0x1FC0).reverb = true;
    mix(spu, 64);
    out = mix(spu, 20000);
    CHECK(std::any_of(out.begin(), out.end(), [](s16 v) { return v != 0; }));
}

TEST_CASE("getNotePitch transcribes _spu_note2pitch over the game's tables") {
    Memory memory;
    const std::span<const u16, 12> notePitch(getGameTable(0x800ae8f4), 12);
    const std::span<const u16, 128> finePitch(getGameTable(0x800ae90c), 128);
    CHECK(getNotePitch(0x3C00, 0x3C00, notePitch, finePitch) == 0x1000);
    CHECK(getNotePitch(0x3C00, 0x4800, notePitch, finePitch) == 0x2000);
    CHECK(getNotePitch(0x3C00, 0x3000, notePitch, finePitch) == 0x0800);
    // A fifth: _spu_note_pitch[7] 0xBFC8 * 0x8000 >> 16 = 0x5FE4, rounded >> 2.
    CHECK(getNotePitch(0x3C00, 0x4300, notePitch, finePitch) == 0x17F9);
    // A semitone down: tone 11 (0xF1A1) three octaves down.
    CHECK(getNotePitch(0x3C00, 0x3B00, notePitch, finePitch) == 0x0F1A);
    // Fine parts carry into the key: 0x40 + 0x40 is one semitone, _spu_note_pitch[1] 0x879C.
    CHECK(getNotePitch(0x3C40, 0x3C40, notePitch, finePitch) == 0x10F4);
    CHECK(getNotePitch(0x3C00, 0x5400, notePitch, finePitch) == 0x3FFF);
}

TEST_CASE("SpuSetVoiceAttr encodes volumes, pitch by note, addresses and ADSR as libspu") {
    Attr attr;
    SpuInit();
    attr.set<u32>(0, 0x5);  // voices 0 and 2
    attr.set<u32>(4, 0x1 | 0x2 | 0x8 | 0x20 | 0x40 | 0x80 | 0x10000 | 0x800 | 0x100 | 0x1000 | 0x2000 | 0x200 | 0x4000 | 0x400 | 0x8000);
    attr.set<s16>(8, 0x3FFF);
    attr.set<s16>(10, 200);
    attr.set<u16>(14, 1);  // right: linear increase sweep, rate clamped to 127
    attr.set<u16>(22, 0x4800);
    attr.set<u16>(24, 0x3C00);
    attr.set<u32>(28, 0x2008);
    attr.set<u32>(32, 0x2400);
    attr.set<u32>(36, 5);  // exponential attack
    attr.set<u32>(40, 7);  // exponential decrease sustain
    attr.set<u32>(44, 7);  // exponential release
    attr.set<u16>(48, 0x30);
    attr.set<u16>(50, 0x1F);
    attr.set<u16>(52, 0x40);
    attr.set<u16>(54, 0x0A);
    attr.set<u16>(56, 0x0C);
    SpuSetVoiceAttr(attr.address);
    for (const u32 v : {0u, 2u}) {
        const SpuVoice &voice = testSpu.voices[v];
        CHECK(voice.left.word == 0x3FFF);
        CHECK(voice.right.word == (0x8000 | 127));
        CHECK(voice.sampleNote == 0x3C00);
        CHECK(voice.pitch == 0x2000);
        CHECK(voice.start == 0x2008);
        CHECK(voice.repeat == 0x2400);
        CHECK(voice.adsr1 == ((0x80 | 0x30) << 8 | 0xF << 4 | 0xC));
        CHECK(voice.adsr2 == ((0x300 | 0x40) << 6 | 0x20 | 0x0A));
    }
    CHECK(testSpu.voices[1].pitch == 0x3FFF);
}

TEST_CASE("SpuSetKey and SpuGetVoiceEnvelope") {
    Attr attr;
    SpuInit();
    putBlock(testSpu, 0x2000, {0x00, loopFlags});
    testSpu.voices[3].start = 0x2000;
    testSpu.voices[3].pitch = 0x1000;
    CHECK(SpuSetKey(1, 1 << 3) == 1 << 3);
    mix(testSpu, 1);
    SpuGetVoiceEnvelope(3, attr.address);
    CHECK(at<s16>(attr.address) == 0x3800);
    SpuSetKey(0, 1 << 3);
    CHECK(testSpu.voices[3].phase == EnvelopePhase::release);
}

TEST_CASE("SpuSetCommonAttr sets main and CD volume; SpuGetCommonCDVolume reads them back") {
    Attr attr;
    SpuInit();
    attr.set<u32>(0, 0x1 | 0x2 | 0x40 | 0x80 | 0x200);
    attr.set<s16>(4, 0x3FFF);
    attr.set<s16>(6, 0x1000);
    attr.set<s16>(16, 0x7FFF);
    attr.set<s16>(18, 0x2000);
    attr.set<u32>(24, 1);  // CD mix on
    SpuSetCommonAttr(attr.address);
    CHECK(testSpu.mainLeft.word == 0x3FFF);
    CHECK(testSpu.mainRight.word == 0x1000);
    CHECK((testSpu.control & spuControlCdAudio) != 0);
    SpuGetCommonCDVolume(attr.address + 64, attr.address + 66);
    CHECK(at<s16>(attr.address + 64) == 0x7FFF);
    CHECK(at<s16>(attr.address + 66) == 0x2000);
    SpuSetCommonCDVolume(0x1234, 0x0567);
    SpuGetCommonCDVolume(attr.address + 64, attr.address + 66);
    CHECK(at<s16>(attr.address + 64) == 0x1234);
    CHECK(at<s16>(attr.address + 66) == 0x0567);
}

TEST_CASE("SpuSetReverbModeParam loads a preset, the echo delay and feedback, and the depth") {
    Attr attr;
    SpuInit();
    const GameAddr preset = findGameAddress(0x800aea14) + 7 * 68;
    const u32 start = at<u32>(findGameAddress(0x800ae8a4) + 7 * 4);
    attr.set<u32>(0, 0x1 | 0x8 | 0x10);
    attr.set<u32>(4, 7);
    attr.set<u32>(12, 64);
    attr.set<u32>(16, 32);
    CHECK(SpuSetReverbModeParam(attr.address) == 0);
    const auto word = [&](u32 i) { return at<s16>(preset + 4 + i * 2); };
    CHECK(testSpu.reverbMode == 7);
    CHECK(testSpu.reverb.start == start << 2);
    CHECK(testSpu.reverb.words[fbSrcA] == word(fbSrcA));
    CHECK(testSpu.reverb.words[iirDestA0] == static_cast<s16>((64 << 13) / 127 - word(fbSrcA)));
    CHECK(testSpu.reverb.words[mixDestA0] == static_cast<s16>(word(mixDestB0) + (64 << 12) / 127));
    CHECK(testSpu.reverb.words[iirCoef] == static_cast<s16>(0x8100 * 32 / 127));
    attr.set<u32>(0, 0x2 | 0x4);
    attr.set<s16>(8, 0x3000);
    attr.set<s16>(10, 0x2800);
    SpuSetReverbModeParam(attr.address);
    CHECK(testSpu.reverb.volumeLeft == 0x3000);
    CHECK(testSpu.reverb.volumeRight == 0x2800);
    CHECK(SpuSetReverb(1) == 1);
    CHECK((testSpu.control & spuControlReverb) != 0);
    CHECK(SpuSetReverb(0) == 0);
    CHECK(testSpu.reverb.volumeLeft == 0);
}

TEST_CASE("Spu{Set,Get}{Reverb,Noise}Voice set, clear and assign bits") {
    SpuInit();
    CHECK(SpuSetReverbVoice(1, 0x5) == 0x5);
    CHECK(SpuSetReverbVoice(1, 0x2) == 0x7);
    CHECK(SpuSetReverbVoice(0, 0x1) == 0x6);
    CHECK(SpuGetReverbVoice() == 0x6);
    CHECK(SpuSetNoiseVoice(8, 0x10) == 0x10);
    CHECK(SpuGetNoiseVoice() == 0x10);
    CHECK(testSpu.voices[4].noise);
}

TEST_CASE("SpuSetNoiseClock clamps to 0..63 in control bits 8-13") {
    SpuInit();
    CHECK(SpuSetNoiseClock(100) == 0x3F);
    CHECK((testSpu.control & spuControlNoiseClock) == 0x3F00);
    SpuSetNoiseClock(5);
    CHECK((testSpu.control & spuControlNoiseClock) == 0x0500);
}
