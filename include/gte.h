#pragma once
#include "types.h"
#include <array>
#include <vector>

namespace smt {
/// Bits of the GTE's FLAG register (control 31). Each error bit also sets bit 31, as the hardware sums them.
namespace gteFlag {
constexpr u32 error = 1u << 31;
constexpr u32 mac1Positive = error | 1u << 30;
constexpr u32 mac2Positive = error | 1u << 29;
constexpr u32 mac3Positive = error | 1u << 28;
constexpr u32 mac1Negative = error | 1u << 27;
constexpr u32 mac2Negative = error | 1u << 26;
constexpr u32 mac3Negative = error | 1u << 25;
constexpr u32 ir1Saturated = error | 1u << 24;
constexpr u32 ir2Saturated = error | 1u << 23;
constexpr u32 ir3Saturated = 1u << 22;
constexpr u32 redSaturated = 1u << 21;
constexpr u32 greenSaturated = 1u << 20;
constexpr u32 blueSaturated = 1u << 19;
constexpr u32 szSaturated = error | 1u << 18;
constexpr u32 divideOverflow = error | 1u << 17;
constexpr u32 mac0Positive = error | 1u << 16;
constexpr u32 mac0Negative = error | 1u << 15;
constexpr u32 sxSaturated = error | 1u << 14;
constexpr u32 sySaturated = error | 1u << 13;
constexpr u32 ir0Saturated = 1u << 12;
constexpr u32 errorBits = 0x7F87E000u;
}

/// GTE command codes (bits 0-5 of a `cop2` command word).
enum class GteCommand : u8 {
    rtps = 0x01,
    nclip = 0x06,
    op = 0x0C,
    dpcs = 0x10,
    intpl = 0x11,
    mvmva = 0x12,
    ncds = 0x13,
    cdp = 0x14,
    ncdt = 0x16,
    nccs = 0x1B,
    cc = 0x1C,
    ncs = 0x1E,
    nct = 0x20,
    sqr = 0x28,
    dcpl = 0x29,
    dpct = 0x2A,
    avsz3 = 0x2D,
    avsz4 = 0x2E,
    rtpt = 0x30,
    gpf = 0x3D,
    gpl = 0x3E,
    ncct = 0x3F,
};

/// A screen point of RTPS or RTPT: the SXY word the game gets and the point before its rounding to whole pixels.
struct ScreenPoint {
    u32 word = 0;
    float x = 0, y = 0;
    float cameraX = 0, cameraY = 0, cameraZ = 0;  ///< the point before projection (IR1, IR2, SZ unrounded); debug
};

/// Sub-pixel screen points by the game address their SXY word was stored to (render.geometry_precision subpixel), for
/// the renderer to find a packet's vertices. Direct mapped by address; empty while disabled.
struct ScreenTable {
    struct Entry {
        GameAddr address = 0;
        u32 frame = 0;
        ScreenPoint point;
    };
    static constexpr u32 size = 1u << 16;
    std::vector<Entry> entries;
    u32 frame = 1;  ///< DrawSyncs that followed draws; entries older than the previous frame are stale
    /// A range whose words each have their own entry, apart from the direct mapped ones (near_clip.cpp's hidden pieces).
    GameAddr rangeStart = 0;
    std::vector<Entry> range;

    bool isEnabled() const { return !entries.empty(); }
    void setEnabled(bool enabled);
    void setRange(GameAddr start, u32 size);
    void store(GameAddr address, const ScreenPoint &point);
    /// The point stored to `address` this frame or the last one, when the word there is still its SXY word.
    const ScreenPoint *find(GameAddr address, u32 word) const;
};

/// The PS1 GTE: data registers 0-31 and control registers 32-63 as raw words, the layout Redux's
/// vectors record, and the commands as integer math that matches Redux bit for bit (MAC overflow, saturation, FLAG,
/// the UNR division). Halfword and byte registers are written by part; the rest of the word keeps its bits.
struct Gte {
    std::array<u32, 64> registers{};
    /// Beside SXY0-2 while the screen table is enabled.
    std::array<ScreenPoint, 3> screenPoints{};
    ScreenTable screenTable;
    /// RTPS and RTPT project with H * 100 / this (render.wide_fov); the H register keeps its value.
    u32 viewPercent = 100;

    /// MFC2 and SWC2: the value of data register `reg`; sign or zero extension is written back, as the hardware does.
    u32 readData(u32 reg);
    /// SWC2 of data register `reg` to `address`; an SXY register's point also goes to the screen table.
    void storeData(GameAddr address, u32 reg);
    /// MTC2 and LWC2: 15 pushes the screen XY FIFO, 28 sets IR1-3, 30 sets LZCR, 31 is read only.
    void writeData(u32 reg, u32 value);
    /// CFC2.
    u32 readControl(u32 reg) const { return registers[32 + (reg & 31)]; }
    /// CTC2: halfword registers sign-extend, FLAG keeps its writable bits and sums the error bit.
    void writeControl(u32 reg, u32 value);
    /// A `cop2` command word (its low 25 bits); aborts on a code the GTE does not decode.
    void execute(u32 command);

    /// The bits register `reg` (0-63) holds in hardware: Redux keeps the whole word written to a halfword register.
    static u32 getHardwareBits(u32 reg, u32 word);

    /// The 0x1FFFF-limited quotient H / SZ3 of RTPS and RTPT, through the UNR reciprocal table.
    u32 divide(u16 numerator, u16 denominator);
    /// H scaled by viewPercent, at most 0xFFFF.
    u16 getViewDistance() const;
};

/// The UNR reciprocal quotient of RTPS and RTPT, 0x1FFFF when it overflows (`numerator` >= 2 * `denominator`).
u32 getRtpsQuotient(u16 numerator, u16 denominator);
/// The SXY word RTPS gives a camera space point (sf=1): X and Y rounded down as IR1 and IR2, Z as SZ3, the UNR
/// quotient H / SZ3. Where the divide overflows, the floor of the exact position instead.
u32 getRtpsWord(double x, double y, double z, u16 h, s32 offsetX, s32 offsetY);

/// The one GTE register file: the game thread's (and the replay child's).
Gte &getGte();
}
