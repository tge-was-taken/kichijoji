#include "log.h"
#include "movie.h"
#include "cd.h"
#include "audio.h"
#include "game.h"
#include "native_cpp.h"
#include "present.h"
#include "runtime.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>

namespace smt {
namespace {
constexpr u32 subheaderSize = 8;
constexpr u32 videoHeaderSize = 32;
constexpr u32 videoPayload = sectorSize - videoHeaderSize;
constexpr u8 submodeAudio = 1 << 2;
constexpr u16 strTypeVideo = 0x8001;
constexpr u32 xaGroups = 18, xaGroupSize = 128, xaSamplesPerUnit = 28;

// Sets the stream rate from the XA interleave, which the audio needs to play without gaps.
void setStreamRate(std::span<const u8> sectors, MovieStream &stream) {
    const std::vector<u32> &audio = stream.audioSectors;
    u32 interleave = audio.size() < 2 ? 0 : audio[1] - audio[0];
    for (std::size_t i = 1; i < audio.size(); ++i)
        if (audio[i] - audio[i - 1] != interleave)
            interleave = 0;
    if (interleave == 0) {
        logError("%s: no fixed XA interleave in %zu audio sectors", __func__, audio.size());
        std::abort();
    }
    const u8 coding = sectors[std::size_t{audio[0]} * modeTwoSectorSize + 3];
    const bool stereo = (coding & 3) == 1, eightBit = (coding >> 4 & 3) == 1;
    const u32 rate = coding & 4 ? 18900 : 37800;
    stream.rateNumerator = rate * interleave;
    stream.rateDenominator = xaGroups * (eightBit ? 4 : 8) * xaSamplesPerUnit / (stereo ? 2 : 1);
}

u16 readU16(const u8 *p) { return static_cast<u16>(p[0] | p[1] << 8); }
u32 readU32(const u8 *p) { return static_cast<u32>(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24); }

// The AC code book of libpress's DecDCTvlc: code with a 0 sign bit, its length with the sign, run and level.
struct VlcCode {
    u16 code;
    u8 bits, run, level;
};
constexpr VlcCode vlcCodes[] = {
    {0x6, 3, 0, 1}, {0x8, 5, 0, 2}, {0xa, 6, 0, 3}, {0xc, 8, 0, 4}, {0x4c, 9, 0, 5}, {0x42, 9, 0, 6},
    {0x14, 11, 0, 7}, {0x3a, 13, 0, 8}, {0x30, 13, 0, 9}, {0x26, 13, 0, 10}, {0x20, 13, 0, 11}, {0x34, 14, 0, 12},
    {0x32, 14, 0, 13}, {0x30, 14, 0, 14}, {0x2e, 14, 0, 15}, {0x3e, 15, 0, 16}, {0x3c, 15, 0, 17}, {0x3a, 15, 0, 18},
    {0x38, 15, 0, 19}, {0x36, 15, 0, 20}, {0x34, 15, 0, 21}, {0x32, 15, 0, 22}, {0x30, 15, 0, 23}, {0x2e, 15, 0, 24},
    {0x2c, 15, 0, 25}, {0x2a, 15, 0, 26}, {0x28, 15, 0, 27}, {0x26, 15, 0, 28}, {0x24, 15, 0, 29}, {0x22, 15, 0, 30},
    {0x20, 15, 0, 31}, {0x30, 16, 0, 32}, {0x2e, 16, 0, 33}, {0x2c, 16, 0, 34}, {0x2a, 16, 0, 35}, {0x28, 16, 0, 36},
    {0x26, 16, 0, 37}, {0x24, 16, 0, 38}, {0x22, 16, 0, 39}, {0x20, 16, 0, 40}, {0x6, 4, 1, 1}, {0xc, 7, 1, 2},
    {0x4a, 9, 1, 3}, {0x18, 11, 1, 4}, {0x36, 13, 1, 5}, {0x2c, 14, 1, 6}, {0x2a, 14, 1, 7}, {0x3e, 16, 1, 8},
    {0x3c, 16, 1, 9}, {0x3a, 16, 1, 10}, {0x38, 16, 1, 11}, {0x36, 16, 1, 12}, {0x34, 16, 1, 13}, {0x32, 16, 1, 14},
    {0x26, 17, 1, 15}, {0x24, 17, 1, 16}, {0x22, 17, 1, 17}, {0x20, 17, 1, 18}, {0xa, 5, 2, 1}, {0x8, 8, 2, 2},
    {0x16, 11, 2, 3}, {0x28, 13, 2, 4}, {0x28, 14, 2, 5}, {0xe, 6, 3, 1}, {0x48, 9, 3, 2}, {0x38, 13, 3, 3},
    {0x26, 14, 3, 4}, {0xc, 6, 4, 1}, {0x1e, 11, 4, 2}, {0x24, 13, 4, 3}, {0xe, 7, 5, 1}, {0x12, 11, 5, 2},
    {0x24, 14, 5, 3}, {0xa, 7, 6, 1}, {0x3c, 13, 6, 2}, {0x28, 17, 6, 3}, {0x8, 7, 7, 1}, {0x2a, 13, 7, 2},
    {0xe, 8, 8, 1}, {0x22, 13, 8, 2}, {0xa, 8, 9, 1}, {0x22, 14, 9, 2}, {0x4e, 9, 10, 1}, {0x20, 14, 10, 2},
    {0x46, 9, 11, 1}, {0x34, 17, 11, 2}, {0x44, 9, 12, 1}, {0x32, 17, 12, 2}, {0x40, 9, 13, 1}, {0x30, 17, 13, 2},
    {0x1c, 11, 14, 1}, {0x2e, 17, 14, 2}, {0x1a, 11, 15, 1}, {0x2c, 17, 15, 2}, {0x10, 11, 16, 1}, {0x2a, 17, 16, 2},
    {0x3e, 13, 17, 1}, {0x34, 13, 18, 1}, {0x32, 13, 19, 1}, {0x2e, 13, 20, 1}, {0x2c, 13, 21, 1}, {0x3e, 14, 22, 1},
    {0x3c, 14, 23, 1}, {0x3a, 14, 24, 1}, {0x38, 14, 25, 1}, {0x36, 14, 26, 1}, {0x3e, 17, 27, 1}, {0x3c, 17, 28, 1},
    {0x3a, 17, 29, 1}, {0x38, 17, 30, 1}, {0x36, 17, 31, 1},
};
constexpr u32 vlcWindowBits = 17;

// The code book by the next 17 bits: length (bits 0-4, 0 for no code), kind (5-6), run (8-13), level (16-31).
enum class VlcKind : u32 { code, endOfBlock, escape };

u32 packVlc(u32 bits, VlcKind kind, u32 run, s32 level) {
    return bits | static_cast<u32>(kind) << 5 | run << 8 | static_cast<u32>(level) << 16;
}

const std::vector<u32> &getVlcTable() {
    static const std::vector<u32> table = [] {
        std::vector<u32> t(1u << vlcWindowBits);
        auto fill = [&t](u32 code, u32 bits, u32 entry) {
            const u32 shift = vlcWindowBits - bits;
            std::fill_n(t.begin() + (code << shift), 1u << shift, entry);
        };
        fill(0x2, 2, packVlc(2, VlcKind::endOfBlock, 0, 0));
        fill(0x1, 6, packVlc(6, VlcKind::escape, 0, 0));
        for (const VlcCode &c : vlcCodes) {
            fill(c.code, c.bits, packVlc(c.bits, VlcKind::code, c.run, c.level));
            fill(c.code | 1, c.bits, packVlc(c.bits, VlcKind::code, c.run, -c.level));
        }
        return t;
    }();
    return table;
}

// Bits of little-endian halfwords, most significant first.
struct BitReader {
    std::span<const u8> in;
    u64 position = 0;

    u64 getWord(u64 index) const { return 2 * index + 1 < in.size() ? readU16(&in[2 * index]) : 0; }
    bool isOverrun() const { return position > 8 * (in.size() & ~std::size_t{1}); }
    u32 peek(u32 bits) const {
        const u64 word = position >> 4;
        const u64 window = getWord(word) << 32 | getWord(word + 1) << 16 | getWord(word + 2);
        return static_cast<u32>(((window << (position & 15)) & 0xFFFFFFFFFFFFull) >> (48 - bits));
    }
    u32 get(u32 bits) {
        const u32 value = peek(bits);
        position += bits;
        return value;
    }
};

struct DcSizeCode {
    u32 code, length;
};
// MPEG-1 DC size codes (luma, chroma) for version 3's differential DC.
constexpr DcSizeCode dcSizeLuma[9] = {{0b100, 3}, {0b00, 2}, {0b01, 2}, {0b101, 3}, {0b110, 3}, {0b1110, 4},
                                      {0b11110, 5}, {0b111110, 6}, {0b1111110, 7}};
constexpr DcSizeCode dcSizeChroma[9] = {{0b00, 2}, {0b01, 2}, {0b10, 2}, {0b110, 3}, {0b1110, 4}, {0b11110, 5},
                                        {0b111110, 6}, {0b1111110, 7}, {0b11111110, 8}};
constexpr u32 endOfFrameDc = 0x1FF;
constexpr u16 endOfBlock = 0xFE00;

// The MDEC's standard tables as libpress uploads them: quantization in zigzag order.
constexpr std::array<u8, 64> quantTable = {
    2,  16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26,
    27, 27, 27, 29, 29, 29, 34, 34, 34, 29, 29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38,
    37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83,
};
constexpr std::array<u8, 64> zigzag = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};
// AAN scale factors (Q20) by natural order.
constexpr std::array<s32, 64> aanScales = {
    1048576, 1454417, 1370031, 1232995, 1048576, 823861,  567485,  289301,  1454417, 2017334, 1900287,
    1710213, 1454417, 1142728, 787125,  401273,  1370031, 1900287, 1790031, 1610986, 1370031, 1076426,
    741455,  377991,  1232995, 1710213, 1610986, 1449849, 1232995, 968758,  667292,  340183,  1048576,
    1454417, 1370031, 1232995, 1048576, 823861,  567485,  289301,  823861,  1142728, 1076426, 968758,
    823861,  647303,  445870,  227303,  567485,  787125,  741455,  667292,  567485,  445870,  307121,
    156569,  289301,  401273,  377991,  340183,  289301,  227303,  156569,  79818,
};

constexpr s64 roundShift(s64 value, u32 shift) { return (value + ((s64{1} << shift) >> 1)) >> shift; }
constexpr s32 fix1_082392200 = static_cast<s32>(roundShift(18159528, 12));
constexpr s32 fix1_414213562 = static_cast<s32>(roundShift(23726566, 12));
constexpr s32 fix1_847759065 = static_cast<s32>(roundShift(31000253, 12));
constexpr s32 fix2_613125930 = static_cast<s32>(roundShift(43840978, 12));
constexpr u32 aanConstBits = 12, aanExtra = 12, aanPrescaleShift = 4;

s32 getPrescale(u32 index) { return static_cast<s32>(roundShift(aanScales[index], aanPrescaleShift)); }
s32 multiplyConst(s32 value, s32 constant) { return static_cast<s32>((s64{value} * constant) >> aanConstBits); }

// One 1-D pass of the AAN IDCT over 8 values `stride` apart.
void idctPass(s32 *p, u32 stride) {
    const s32 z10a = p[0] + p[4 * stride], z11a = p[0] - p[4 * stride], z13a = p[2 * stride] + p[6 * stride];
    const s32 z12a = multiplyConst(p[2 * stride] - p[6 * stride], fix1_414213562) - z13a;
    const s32 tmp0 = z10a + z13a, tmp3 = z10a - z13a, tmp1 = z11a + z12a, tmp2 = z11a - z12a;
    const s32 z13 = p[3 * stride] + p[5 * stride], z10 = p[3 * stride] - p[5 * stride];
    const s32 z11 = p[1 * stride] + p[7 * stride], z12 = p[1 * stride] - p[7 * stride];
    const s32 tmp7 = z11 + z13;
    const s64 z5 = s64{z12 - z10} * fix1_847759065;
    const s32 tmp6 = static_cast<s32>((s64{z10} * fix2_613125930 + z5) >> aanConstBits) - tmp7;
    const s32 tmp5 = multiplyConst(z11 - z13, fix1_414213562) - tmp6;
    const s32 tmp4 = static_cast<s32>((s64{z12} * fix1_082392200 - z5) >> aanConstBits) + tmp5;
    p[0] = tmp0 + tmp7;
    p[7 * stride] = tmp0 - tmp7;
    p[1 * stride] = tmp1 + tmp6;
    p[6 * stride] = tmp1 - tmp6;
    p[2 * stride] = tmp2 + tmp5;
    p[5 * stride] = tmp2 - tmp5;
    p[4 * stride] = tmp3 + tmp4;
    p[3 * stride] = tmp3 - tmp4;
}

// Columns, then rows; a column with only its DC fills with it, which is what the pass gives too.
void idct(s32 *block) {
    for (u32 x = 0; x < 8; ++x) {
        s32 *column = block + x;
        bool ac = false;
        for (u32 y = 1; y < 8; ++y)
            ac = ac || column[y * 8] != 0;
        if (ac)
            idctPass(column, 8);
        else
            for (u32 y = 1; y < 8; ++y)
                column[y * 8] = column[0];
    }
    for (u32 y = 0; y < 8; ++y)
        idctPass(block + y * 8, 1);
}

s32 getRunLevel(u16 word) { return static_cast<s32>(static_cast<u32>(word) << 22) >> 22; }

// An AC product past the 11-bit range saturates; the AAN path keeps it scaled by 8.
s32 saturateAc(s32 value) {
    const s32 eighth = (value + 4) / 8;
    if (eighth > 0x3FF)
        return 0x3FF * 8;
    if (eighth < -0x400)
        return -0x400 * 8;
    return value;
}

// Decodes block coefficients from rl at `position` (missing halfwords read as 0xFE00) and runs the IDCT.
void decodeBlock(std::span<const u16> rl, u32 &position, s32 *block) {
    auto next = [&] { return position < rl.size() ? rl[position++] : (++position, endOfBlock); };
    std::fill_n(block, 64, 0);
    const u16 dcWord = next();
    const s32 scale = dcWord >> 10, dc = getRunLevel(dcWord);
    const s32 spec = scale == 0 ? dc * 2 : dc * quantTable[0];
    const s32 saturated = std::clamp(spec, -0x400, 0x3FF);
    block[0] = static_cast<s32>(scale != 0 && saturated == spec
                                    ? roundShift(s64{quantTable[0]} * getPrescale(0) * dc, aanExtra - 3)
                                    : roundShift(s64{saturated} * getPrescale(0), aanExtra - 3));
    for (u32 k = 0;;) {
        const u16 word = next();
        if (word == endOfBlock)
            break;
        k += (word >> 10) + 1;
        if (k > 63)
            break;
        const s32 level = getRunLevel(word);
        if (scale == 0)
            block[k] = static_cast<s32>(roundShift(s64{level} * 16 * getPrescale(k), aanExtra));
        else
            block[zigzag[k]] = static_cast<s32>(
                roundShift(s64{saturateAc(level * quantTable[k] * scale)} * getPrescale(zigzag[k]), aanExtra));
    }
    idct(block);
}

u8 clampColor(s32 value) {
    const s32 c = static_cast<s32>(((value + (1 << 19) - 1) >> 20 & 0x1FF) ^ 0x100) - 0x100;
    return static_cast<u8>(std::clamp(c, -128, 127) + 128);
}

s32 clampColor15(s32 value) {
    const s32 c = static_cast<s32>(roundShift(value, 23));
    return c < -16 ? 0 : c > 15 ? 31 : c + 16;
}

// Decodes a macroblock's six blocks from rl and calls put(x, y, red, green, blue) with each pixel's sums (Q20).
// @return the halfwords read
template <typename Put>
u32 convertMacroblock(std::span<const u16> rl, Put put) {
    std::array<s32, 6 * 64> blocks;
    u32 position = 0;
    for (u32 i = 0; i < 6; ++i)
        decodeBlock(rl, position, blocks.data() + i * 64);
    const s32 *cr = blocks.data(), *cb = blocks.data() + 64;
    for (u32 y = 0; y < 16; ++y) {
        const s32 *luma = blocks.data() + 128 + (y >= 8 ? 128 : 0) + (y & 7) * 8;
        for (u32 x = 0; x < 16; ++x) {
            const u32 chroma = y / 2 * 8 + x / 2;
            const s32 value = luma[(x >= 8 ? 64 : 0) + (x & 7)] << 10;
            put(x, y, value + 1436 * cr[chroma], value - 352 * cb[chroma] - 731 * cr[chroma], value + 1818 * cb[chroma]);
        }
    }
    return position;
}
}

MovieStream splitMovie(std::span<const u8> sectors) {
    MovieStream stream;
    const u32 count = static_cast<u32>(sectors.size() / modeTwoSectorSize);
    MovieFrame frame;
    u32 seen = 0;
    for (u32 i = 0; i < count; ++i) {
        const u8 *sector = sectors.data() + std::size_t{i} * modeTwoSectorSize;
        if (sector[2] & submodeAudio) {
            stream.audioSectors.push_back(i);
            continue;
        }
        const u8 *header = sector + subheaderSize;
        if (readU16(header + 2) != strTypeVideo)
            continue;
        const u16 index = readU16(header + 4), total = readU16(header + 6);
        const u32 number = readU32(header + 8), bytes = readU32(header + 12);
        if (index == 0 || number != frame.number) {
            frame = {number, readU16(header + 16), readU16(header + 18), 0, std::vector<u8>(std::size_t{total} * videoPayload)};
            seen = 0;
        }
        if (index >= total || frame.bitstream.size() != std::size_t{total} * videoPayload)
            continue;
        std::memcpy(frame.bitstream.data() + std::size_t{index} * videoPayload, header + videoHeaderSize, videoPayload);
        frame.lastSector = i;
        if (++seen == total) {
            frame.bitstream.resize(std::min<std::size_t>(bytes, frame.bitstream.size()));
            stream.frames.push_back(std::move(frame));
            frame = {};
            seen = 0;
        }
    }
    setStreamRate(sectors, stream);
    return stream;
}

std::vector<u16> decodeBitstream(std::span<const u8> frame) {
    std::vector<u16> rl;
    if (frame.size() < 8 || readU16(&frame[2]) != 0x3800)
        return rl;
    const u32 target = u32{readU16(&frame[0])} * 2, quant = readU16(&frame[4]), version = readU16(&frame[6]);
    if (version == 0 || version > 3)
        return rl;
    const std::vector<u32> &table = getVlcTable();
    BitReader bits{frame.subspan(8)};
    std::array<s32, 3> lastDc{};
    u32 blockInMacroblock = 0;
    rl.reserve(target);
    while (rl.size() < target && !bits.isOverrun()) {
        const std::size_t blockStart = rl.size();
        u32 dc = 0;
        if (version != 3) {
            dc = bits.get(10);
        } else {
            const bool luma = blockInMacroblock >= 2;
            const DcSizeCode *book = luma ? dcSizeLuma : dcSizeChroma;
            u32 size = 9;
            for (u32 s = 0; s < 9 && size == 9; ++s)
                if (bits.peek(book[s].length) == book[s].code)
                    size = s;
            if (size == 9)
                break;
            bits.get(book[size].length);
            s32 delta = 0;
            if (size > 0) {
                const u32 raw = bits.get(size);
                delta = raw & 1u << (size - 1) ? static_cast<s32>(raw) : static_cast<s32>(raw) - ((1 << size) - 1);
            }
            s32 &predictor = lastDc[luma ? 2 : blockInMacroblock];
            predictor += delta * 4;
            dc = static_cast<u32>(predictor) & 0x3FF;
            blockInMacroblock = (blockInMacroblock + 1) % 6;
        }
        if (bits.isOverrun() || (version != 3 && dc == endOfFrameDc))
            break;
        rl.push_back(static_cast<u16>((quant & 0x3F) << 10 | dc));
        bool closed = false;
        while (!closed) {
            if (rl.size() >= target)
                break;
            const u32 entry = table[bits.peek(vlcWindowBits)];
            const u32 length = entry & 31;
            bits.position += length;
            if (length == 0 || bits.isOverrun())
                break;
            switch (static_cast<VlcKind>(entry >> 5 & 3)) {
            case VlcKind::endOfBlock:
                rl.push_back(endOfBlock);
                closed = true;
                break;
            case VlcKind::escape:
                rl.push_back(static_cast<u16>(bits.get(16)));
                break;
            case VlcKind::code:
                rl.push_back(static_cast<u16>((entry >> 8 & 0x3F) << 10 | (entry >> 16 & 0x3FF)));
                break;
            }
        }
        if (!closed) {
            rl.resize(blockStart);
            break;
        }
    }
    rl.resize(std::max<std::size_t>(rl.size(), target), endOfBlock);
    return rl;
}

u32 decodeMacroblock(std::span<const u16> rl, std::span<u8, 16 * 16 * 3> rgb) {
    return convertMacroblock(rl, [&rgb](u32 x, u32 y, s32 red, s32 green, s32 blue) {
        u8 *pixel = rgb.data() + (y * 16 + x) * 3;
        pixel[0] = clampColor(red);
        pixel[1] = clampColor(green);
        pixel[2] = clampColor(blue);
    });
}

void decodeFrame(std::span<const u16> rl, u32 width, u32 height, bool rgb24, std::vector<u16> &pixels) {
    const u32 rowWords = rgb24 ? width * 3 / 2 : width;
    pixels.assign(std::size_t{rowWords} * height, 0);
    u32 position = 0;
    for (u32 mx = 0; mx < width / 16; ++mx)
        for (u32 my = 0; my < height / 16; ++my) {
            const std::span<const u16> rest = rl.subspan(std::min<std::size_t>(position, rl.size()));
            u16 *corner = pixels.data() + std::size_t{my * 16} * rowWords;
            if (rgb24)
                position += convertMacroblock(rest, [&](u32 x, u32 y, s32 red, s32 green, s32 blue) {
                    u8 *pixel = reinterpret_cast<u8 *>(corner + std::size_t{y} * rowWords) + (mx * 16 + x) * 3;
                    pixel[0] = clampColor(red);
                    pixel[1] = clampColor(green);
                    pixel[2] = clampColor(blue);
                });
            else
                position += convertMacroblock(rest, [&](u32 x, u32 y, s32 red, s32 green, s32 blue) {
                    corner[std::size_t{y} * rowWords + mx * 16 + x] =
                        static_cast<u16>(0x8000 | clampColor15(blue) << 10 | clampColor15(green) << 5 | clampColor15(red));
                });
        }
}

namespace {
constexpr std::array<s32, 4> xaFilterPositive = {0, 60, 115, 98};
constexpr std::array<s32, 4> xaFilterNegative = {0, 0, -52, -55};

// One sound unit of a group: 28 samples written `stride` apart.
void decodeXaUnit(const u8 *group, u32 unit, bool eightBit, std::array<s32, 2> &history, s16 *out, u32 stride) {
    const u8 parameter = group[4 + unit];
    const u32 filter = parameter >> 4 & 3;
    u32 shift = parameter & 15;
    if (shift > 12)
        shift = 9;
    for (u32 n = 0; n < xaSamplesPerUnit; ++n) {
        const u8 *data = group + 16 + n * 4;
        const s16 raw = eightBit ? static_cast<s16>(data[unit] << 8) : static_cast<s16>((data[unit / 2] >> (unit & 1) * 4 & 15) << 12);
        const s32 sample = std::clamp((raw >> shift) + ((history[0] * xaFilterPositive[filter] + history[1] * xaFilterNegative[filter] + 32) >> 6), -32768, 32767);
        history[1] = history[0];
        history[0] = sample;
        out[n * stride] = static_cast<s16>(sample);
    }
}

// The zigzag filter tables of the drive's 37800 to 44100 Hz conversion, one per output phase.
constexpr s16 zigzagTables[7][29] = {
    {0, 0, 0, 0, 0, -0x0002, 0x000a, -0x0022, 0x0041, -0x0054, 0x0034, 0x0009, -0x010a, 0x0400, -0x0a78, 0x234c,
     0x6794, -0x1780, 0x0bcd, -0x0623, 0x0350, -0x016d, 0x006b, 0x000a, -0x0010, 0x0011, -0x0008, 0x0003, -0x0001},
    {0, 0, 0, -0x0002, 0, 0x0003, -0x0013, 0x003c, -0x004b, 0x00a2, -0x00e3, 0x0132, -0x0043, -0x0267, 0x0c9d,
     0x74bb, -0x11b4, 0x09b8, -0x05bf, 0x0372, -0x01a8, 0x00a6, -0x001b, 0x0005, 0x0006, -0x0008, 0x0003, -0x0001, 0},
    {0, 0, -0x0001, 0x0003, -0x0002, -0x0005, 0x001f, -0x004a, 0x00b3, -0x0192, 0x02b1, -0x039e, 0x04f8, -0x05a6,
     0x7939, -0x05a6, 0x04f8, -0x039e, 0x02b1, -0x0192, 0x00b3, -0x004a, 0x001f, -0x0005, -0x0002, 0x0003, -0x0001, 0, 0},
    {0, -0x0001, 0x0003, -0x0008, 0x0006, 0x0005, -0x001b, 0x00a6, -0x01a8, 0x0372, -0x05bf, 0x09b8, -0x11b4, 0x74bb,
     0x0c9d, -0x0267, -0x0043, 0x0132, -0x00e3, 0x00a2, -0x004b, 0x003c, -0x0013, 0x0003, 0, -0x0002, 0, 0, 0},
    {-0x0001, 0x0003, -0x0008, 0x0011, -0x0010, 0x000a, 0x006b, -0x016d, 0x0350, -0x0623, 0x0bcd, -0x1780, 0x6794,
     0x234c, -0x0a78, 0x0400, -0x010a, 0x0009, 0x0034, -0x0054, 0x0041, -0x0022, 0x000a, -0x0001, 0, 0x0001, 0, 0, 0},
    {0x0002, -0x0008, 0x0010, -0x0023, 0x002b, 0x001a, -0x00eb, 0x027b, -0x0548, 0x0afa, -0x16fa, 0x53e0, 0x3c07,
     -0x1249, 0x080e, -0x0347, 0x015b, -0x0044, -0x0017, 0x0046, -0x0023, 0x0011, -0x0005, 0, 0, 0, 0, 0, 0},
    {-0x0005, 0x0011, -0x0023, 0x0046, -0x0017, -0x0044, 0x015b, -0x0347, 0x080e, -0x1249, 0x3c07, 0x53e0, -0x16fa,
     0x0afa, -0x0548, 0x027b, -0x00eb, 0x001a, 0x002b, -0x0023, 0x0010, -0x0008, 0x0002, 0, 0, 0, 0, 0, 0},
};
constexpr s64 cdAttenuationUnity = 0x80;

s32 filterZigzag(const std::array<s16, 32> &ring, u32 position, u32 table) {
    s32 sum = 0;
    for (u32 i = 1; i <= 29; ++i)
        sum += (s32{ring[(position - i) & 31]} * zigzagTables[table][i - 1]) >> 15;
    return std::clamp(sum, -0x8000, 0x7FFF);
}
}

void XaDecoder::decodeSector(std::span<const u8> sector, std::vector<s16> &pcm) {
    const u8 sectorCoding = sector[3];
    if (sectorCoding != coding)
        history = {};
    coding = sectorCoding;
    const bool stereo = (coding & 3) == 1, eightBit = (coding >> 4 & 3) == 1;
    const u32 units = eightBit ? 4 : 8;
    for (u32 g = 0; g < xaGroups; ++g) {
        const u8 *group = sector.data() + subheaderSize + g * xaGroupSize;
        for (u32 unit = 0; unit < units; unit += stereo ? 2 : 1) {
            const std::size_t start = pcm.size();
            pcm.resize(start + 2 * xaSamplesPerUnit);
            s16 *out = pcm.data() + start;
            if (stereo) {
                decodeXaUnit(group, unit, eightBit, history[0], out, 2);
                decodeXaUnit(group, unit + 1, eightBit, history[1], out + 1, 2);
                continue;
            }
            decodeXaUnit(group, unit, eightBit, history[0], out, 2);
            for (u32 n = 0; n < xaSamplesPerUnit; ++n)
                out[2 * n + 1] = out[2 * n];
        }
    }
}

void XaResampler::resample(std::span<const s16> pcm, u32 rate, std::vector<s16> &out) {
    const u32 repeat = rate == 18900 ? 2 : 1;
    for (std::size_t n = 0; n + 1 < pcm.size(); n += 2) {
        const std::array<s16, 2> sample = {pcm[n], pcm[n + 1]};
        for (u32 k = 0; k < repeat; ++k) {
            for (u32 side = 0; side < 2; ++side)
                ring[side][position & 31] = repeat == 2 && k == 0 ? static_cast<s16>((s32{last[side]} + sample[side]) >> 1) : sample[side];
            ++position;
            if (--step > 0)
                continue;
            step = 6;
            for (u32 table = 0; table < 7; ++table) {
                const s64 left = filterZigzag(ring[0], position, table), right = filterZigzag(ring[1], position, table);
                const s32 mixedLeft = std::clamp(static_cast<s32>((left * cdAttenuationUnity * 33617) >> 22), -0x8000, 0x7FFF);
                const s32 mixedRight = std::clamp(static_cast<s32>((right * cdAttenuationUnity * 33617) >> 22), -0x8000, 0x7FFF);
                out.push_back(static_cast<s16>((mixedLeft * 31880) >> 15));
                out.push_back(static_cast<s16>((mixedRight * 31880) >> 15));
            }
        }
        last = sample;
    }
}
}

// Natives of the movie service: replace.tsv rows "movie service".
using namespace smt;

/// The driver's movReadPads (driver/hooks.h): START while its script skips movies.
extern "C" u32 driver_movie_pads();

namespace {
// libgpu's RECT and DISPENV, in host statics below 4 GiB that the libgpu natives read as game memory.
struct GameRect {
    s16 x, y, w, h;
};
struct GameDispEnv {
    GameRect disp, screen;
    u8 isinter, isrgb24, pad0, pad1;
};
static_assert(sizeof(GameDispEnv) == 0x14);

GameDispEnv savedDispEnv;
std::array<GameDispEnv, 2> movieDispEnvs;  // by buffer: 0 at y 0, 1 at y 240
GameRect clearRect;
u32 moviePresents = 0;                     // presented movie frames since start, for --dump-movie

// movPlay's return: 0 played to the end, 1 skipped by START (flags bit 0), 2 by START and SELECT (flags bit 5).
enum class MovieEnd : s32 { played = 0, start = 1, startSelect = 2 };

constexpr u32 movieSkipStart = 0x800, movieSkipBoth = 0x900;

// Clears the 24-bit movie area to black and hides the display (movOpen and movClose).
void clearScreen() {
    clearRect = {0, 0, 480, 480};
    ClearImage(getGameAddress(&clearRect), 0, 0, 0);
    DrawSync(0);
}

struct MoviePlayer {
    Runtime &runtime;
    const std::vector<u8> &sectors;
    const MovieStream &stream;
    u32 start = 0;          // vblank count when the stream started
    u32 audioQueued = 0;    // audio sectors handed to the spu
    XaDecoder decoder;
    XaResampler resampler;
    std::vector<s16> pcm, resampled;

    // The stream's position by the spu's output clock, so the pictures follow the audio.
    u32 getSectorsNow() const {
        return stream.getStreamPosition(getVblankSampleTime(static_cast<u32>(VSync(-1)) - start), spuSampleRate);
    }

    // Hands the audio sectors the stream has reached to the spu's CD input.
    void queueAudio() {
        const u32 reached = getSectorsNow();
        for (; audioQueued < stream.audioSectors.size() && stream.audioSectors[audioQueued] < reached; ++audioQueued) {
            const u32 index = stream.audioSectors[audioQueued];
            pcm.clear();
            resampled.clear();
            decoder.decodeSector(std::span(sectors).subspan(std::size_t{index} * modeTwoSectorSize, modeTwoSectorSize), pcm);
            resampler.resample(pcm, decoder.getRate(), resampled);
            runtime.spu.queueCdAudio(resampled);
        }
    }

    // Waits until the stream reaches `count` sectors, feeding the audio as it arrives.
    void waitForSectors(u32 count) {
        queueAudio();
        while (getSectorsNow() < count) {
            VSync(0);
            queueAudio();
        }
    }
};

// The English patch's movie subtitles. Its movOpen hook picks a line table by the fifth character of the file name and
// reads the game's 4-bit English font from VRAM; its LoadImage hook in movDctOutCallback draws the lines whose frame
// range holds the frame into each decoded 24-bit slice. Table, widths and shades are the patch's data.
constexpr u32 subtitleTableOffset = 0x341C;  // per table: line count, then the address of 12-byte lines
constexpr u32 glyphWidthOffset = 0x34AC;     // a width per character from 0x20
constexpr u32 glyphShadeOffset = 0x78D8;     // a gray level per 4-bit pixel value, 0 transparent
constexpr std::string_view subtitleMovies = "12V";  // OP01, OP02_A and G_OVER00
constexpr u32 glyphSize = 12, glyphsPerRow = 21, glyphCount = 105;
constexpr VramRect englishFontRect{896, 256, 128, 60};
constexpr s16 centeredX = -1;
constexpr s32 centerX = 160;  // the patch centers on a 320-pixel frame

struct SubtitleLine {
    s16 first, last;  // the frame range, counted from 0
    s16 x, y;         // x -1: centered
    GameAddr text;
};
static_assert(sizeof(SubtitleLine) == 12);

struct Subtitles {
    std::span<const SubtitleLine> lines;
    const u8 *widths = nullptr;
    const u8 *shades = nullptr;
    std::vector<u16> font;  // englishFontRect

    u32 getWidth(char c) const { return widths[static_cast<u8>(c) - 0x20]; }

    u32 getTextWidth(std::string_view text) const {
        u32 width = 0;
        for (const char c : text)
            if (static_cast<u8>(c) >= 0x20 && static_cast<u8>(c) < 0x80)
                width += getWidth(c);
        return width;
    }

    void drawGlyph(u32 glyph, s32 x, s32 y, u32 width, u32 frameWidth, u32 frameHeight, std::span<u8> rgb) const {
        const auto *fontBytes = reinterpret_cast<const u8 *>(font.data());
        const u32 cellX = glyph % glyphsPerRow * glyphSize, cellY = glyph / glyphsPerRow * glyphSize;
        for (u32 column = 0; column < width; ++column) {
            const s32 px = x + static_cast<s32>(column);
            if (px < 0 || px >= static_cast<s32>(frameWidth))
                continue;
            for (u32 row = 0; row < glyphSize; ++row) {
                const s32 py = y + static_cast<s32>(row);
                if (py < 0 || py >= static_cast<s32>(frameHeight))
                    continue;
                const u32 x4 = cellX + column;
                const u8 byte = fontBytes[(cellY + row) * englishFontRect.w * 2 + x4 / 2];
                const u8 shade = shades[x4 & 1 ? byte >> 4 : byte & 0xF];
                if (shade == 0)
                    continue;
                u8 *pixel = &rgb[(static_cast<std::size_t>(py) * frameWidth + static_cast<u32>(px)) * 3];
                pixel[0] = pixel[1] = pixel[2] = shade;
            }
        }
    }

    // Draws the lines of frame `frame` (from 0) into a decoded 24-bit frame.
    void draw(s32 frame, u32 frameWidth, u32 frameHeight, std::span<u8> rgb) const {
        for (const SubtitleLine &line : lines) {
            if (frame < line.first || frame > line.last)
                continue;
            const std::string_view text = getGameString(line.text);
            s32 x = line.x == centeredX ? centerX - static_cast<s32>(getTextWidth(text)) / 2 : line.x;
            for (const char c : text) {
                const u32 glyph = static_cast<u8>(c) - 0x20u;
                if (glyph >= glyphCount)
                    continue;
                const u32 width = getWidth(c);
                if (c != ' ')
                    drawGlyph(glyph, x, line.y, width, frameWidth, frameHeight, rgb);
                x += static_cast<s32>(width);
            }
        }
    }
};

// The patch's subtitles of movie `name` ("\\OP01.STR;1"), or nothing when it has none or they are off.
std::optional<Subtitles> loadSubtitles(Runtime &runtime, std::string_view name, bool rgb24) {
    if (!smtEnglishText || !runtime.config.language.subtitles || !rgb24 || name.size() < 5)
        return std::nullopt;
    const std::size_t table = subtitleMovies.find(name[4]);
    const GameBlock *block = findGameBlock("enpatch");
    if (table == std::string_view::npos || !block)
        return std::nullopt;
    const GameAddr entry = block->host + subtitleTableOffset + static_cast<u32>(table) * 8;
    Subtitles subtitles;
    subtitles.lines = {&at<SubtitleLine>(at<u32>(entry + 4)), at<u32>(entry)};
    subtitles.widths = getBytes(block->host + glyphWidthOffset);
    subtitles.shades = getBytes(block->host + glyphShadeOffset);
    subtitles.font.resize(static_cast<std::size_t>(englishFontRect.w) * englishFontRect.h);
    runtime.renderer.storeImage(englishFontRect, subtitles.font);
    logInfo("%s: %.*s, %zu lines", __func__, static_cast<s32>(name.size()), name.data(), subtitles.lines.size());
    return subtitles;
}

void dumpMovieFrame(Runtime &runtime, std::string_view name, u32 number, u32 vblank) {
    ++moviePresents;
    if (!runtime.config.dumpMovie || moviePresents % runtime.config.dumpMovie)
        return;
    const std::string path = "movie-" + std::to_string(moviePresents) + ".bin";
    writeVram(runtime.renderer, path);
    if (runtime.config.dumpScreen)
        writeScreen(runtime.renderer, "movie-" + std::to_string(moviePresents) + ".png");
    if (runtime.config.dumpWindow)
        writeWindow(runtime.renderer, runtime.config.display, runtime.config.dumpWindowWidth,
            runtime.config.dumpWindowHeight, "movie-window-" + std::to_string(moviePresents) + ".png", runtime.notice.get());
    logInfo("movie %u: %.*s frame %u vblank %u, wrote %s", moviePresents, static_cast<s32>(name.size()),
                 name.data(), number, vblank, path.c_str());
}
}

// Plays an STR file from the disc at the stream's own rate (MovieStream::rateNumerator) by the spu's output clock:
// XA sectors go to the spu's CD input as the stream reaches them, and a frame shows at the first vblank after the
// stream has passed the next one, where the original decodes it. The DISPENV, clears and CD volume steps are
// movPlay's, movOpen's and movClose's.
extern "C" s32 movPlay(u32 p0, s32 p1, s32 p2, s32 p3, s32 p4, s32 p5, s32 p6) {
    (void)p5;
    Runtime &runtime = getRuntime();
    const std::string_view name = getGameString(p0);
    const s32 endFrame = p1, flags = p6;
    const bool rgb24 = p2 != 0;
    const DiscFile *file = runtime.cd.findFile(name);
    if (!file) {
        logError("%s: no %.*s on the disc", __func__, static_cast<s32>(name.size()), name.data());
        std::abort();
    }
    const std::shared_ptr<const std::vector<u8>> sectors = runtime.cd.readModeTwoFile(*file);
    const MovieStream stream = splitMovie(*sectors);
    u16 savedLeft, savedRight;
    {
        std::lock_guard lock(runtime.spu.mutex);
        savedLeft = runtime.spu.cdVolumeLeft;
        savedRight = runtime.spu.cdVolumeRight;
    }
    GetDispEnv(getGameAddress(&savedDispEnv));
    if (rgb24 && !(flags & 2)) {
        clearScreen();
        VSync(0);
        SetDispMask(0);
    }
    for (u32 i = 0; i < 2; ++i)
        movieDispEnvs[i] = {{0, static_cast<s16>(240 * i), 320, 240}, {}, 0, rgb24, 0, 0};
    u32 buffer = savedDispEnv.disp.y != 0;
    // movStartRead waits 3 vblanks after the seek before the stream starts.
    VSync(3);
    MoviePlayer player{runtime, *sectors, stream, static_cast<u32>(VSync(-1)), 0, {}, {}, {}, {}};
    MovieEnd end = MovieEnd::played;
    std::vector<u16> pixels;
    const std::optional<Subtitles> subtitles = loadSubtitles(runtime, name, rgb24);
    if (!stream.frames.empty())
        player.waitForSectors(stream.frames[0].lastSector + 1);
    for (std::size_t k = 0; k < stream.frames.size(); ++k) {
        const MovieFrame &frame = stream.frames[k];
        decodeFrame(decodeBitstream(frame.bitstream), frame.width, frame.height, rgb24, pixels);
        if (subtitles)
            subtitles->draw(static_cast<s32>(k), frame.width, frame.height,
                {reinterpret_cast<u8 *>(pixels.data()), pixels.size() * sizeof(u16)});
        const VramRect rect{p3, p4 + 240 * static_cast<s32>(buffer), rgb24 ? frame.width * 3 / 2 : frame.width, frame.height};
        runtime.renderer.loadImage(rect, pixels);
        const u32 shown = buffer;
        buffer ^= 1;
        // A run told to stop ends at its next frame, and a movie runs no GameLoop frame until it ends.
        if (k + 1 >= stream.frames.size() || static_cast<s32>(stream.frames[k + 1].number) >= endFrame ||
            end != MovieEnd::played || getGameRun().stop.stop_requested())
            break;
        player.waitForSectors(stream.frames[k + 1].lastSector + 1);
        VSync(0);
        player.queueAudio();
        PutDispEnv(getGameAddress(&movieDispEnvs[shown]));
        SetDispMask(1);
        DrawSync(0);
        dumpMovieFrame(runtime, name, frame.number, static_cast<u32>(VSync(-1)));
        static const GameEntry movReadPads = findGameEntry("movReadPads");
        u32 pads = runtime.config.script.empty() ? movReadPads(nullptr) : driver_movie_pads();
        if (runtime.autosave.loadAtBoot)
            pads |= movieSkipStart;
        if (flags & 0x20 && ((pads & movieSkipBoth) == movieSkipBoth || (pads >> 16 & movieSkipBoth) == movieSkipBoth))
            end = MovieEnd::startSelect;
        if (flags & 1 && pads & movieSkipStart)
            end = MovieEnd::start;
        // A movie runs no GameLoop frame start, where a state is taken or put back.
        refuseStateRequest(runtime, "Not during a movie");
    }
    {
        std::lock_guard lock(runtime.spu.mutex);
        runtime.spu.cdVolumeLeft = runtime.spu.cdVolumeRight = 0;
    }
    if (rgb24 && !(flags & 4)) {
        VSync(0);
        SetDispMask(0);
        clearScreen();
        VSync(0);
    }
    VSync(3);
    DrawSync(0);
    if (rgb24) {
        if (!(flags & 0x10)) {
            VSync(0);
            PutDispEnv(getGameAddress(&savedDispEnv));
        }
        SetDispMask(1);
    }
    VSync(4);
    std::lock_guard lock(runtime.spu.mutex);
    runtime.spu.cdInput.clear();
    runtime.spu.cdVolumeLeft = savedLeft;
    runtime.spu.cdVolumeRight = savedRight;
    return static_cast<s32>(end);
}
