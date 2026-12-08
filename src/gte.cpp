// The GTE register file and its commands as integer math. Results match PCSX-Redux's GTE, which
// recorded the vectors: 44-bit MAC sums that wrap per addition with sticky overflow flags, saturation by the same
// rules, and the UNR reciprocal division.
#include "log.h"
#include "gte.h"
#include "game.h"
#include "native_cpp.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace smt {
namespace {
/// Register indices in Gte::registers: data registers, then control registers from 32.
enum GteRegister : u32 {
    rgbc = 6,
    otz = 7,
    ir0 = 8,
    sxy0 = 12,
    sxy1 = 13,
    sxy2 = 14,
    sxyp = 15,
    sz0 = 16,
    rgb0 = 20,
    rgb1 = 21,
    rgb2 = 22,
    mac0 = 24,
    irgb = 28,
    orgb = 29,
    lzcs = 30,
    lzcr = 31,
    rotation = 32,
    translation = 37,
    light = 40,
    backColor = 45,
    lightColor = 48,
    farColor = 53,
    offsetX = 56,
    offsetY = 57,
    projection = 58,
    depthA = 59,
    depthB = 60,
    zScale3 = 61,
    zScale4 = 62,
    flag = 63,
};

constexpr s64 macMax = 0x7FFFFFFFFFF;
constexpr s64 macMin = -0x80000000000;

/// A MAC sum: 44 bits, wrapped after each addition, with the overflows seen on the way. A sum built in one step is
/// checked but not wrapped, as the hardware's adders (and Redux) give it.
struct Mac {
    s64 value;
    bool positive, negative;

    explicit Mac(s64 v) : value(v), positive(v > macMax), negative(v < macMin) {}
    Mac(s64 v, bool positive, bool negative) : value(v), positive(positive), negative(negative) {}
    Mac operator+(s64 rhs) const {
        const s64 sum = static_cast<s64>(static_cast<u64>(value + rhs) << 20) >> 20;
        return {sum, positive || (sum < 0 && value >= 0 && rhs >= 0), negative || (sum >= 0 && value < 0 && rhs < 0)};
    }
};

ScreenPoint getIntegerPoint(u32 word) {
    return {word, static_cast<float>(static_cast<s16>(word)), static_cast<float>(static_cast<s16>(word >> 16))};
}

constexpr std::array<u8, 257> unrTable = [] {
    std::array<u8, 257> table{};
    for (s32 i = 0; i < 257; i++)
        table[i] = static_cast<u8>(std::max(((0x40000 / (i + 0x100)) + 1) / 2 - 0x101, 0));
    return table;
}();

/// Leading sign bits of `value` (LZCR): leading zeros of a positive value, leading ones of a negative one.
u32 countLeadingBits(u32 value) { return std::countl_zero(value & 0x80000000u ? ~value : value); }

constexpr u32 macPositive[] = {gteFlag::mac0Positive, gteFlag::mac1Positive, gteFlag::mac2Positive, gteFlag::mac3Positive};
constexpr u32 macNegative[] = {gteFlag::mac0Negative, gteFlag::mac1Negative, gteFlag::mac2Negative, gteFlag::mac3Negative};
constexpr u32 irSaturated[] = {gteFlag::ir0Saturated, gteFlag::ir1Saturated, gteFlag::ir2Saturated, gteFlag::ir3Saturated};
constexpr u32 colorSaturated[] = {gteFlag::redSaturated, gteFlag::greenSaturated, gteFlag::blueSaturated};

/// One command's view of the registers, with its sf (shift 12) and lm (IR lower limit 0) bits.
struct Command {
    Gte &gte;
    s32 shift;
    bool lm;

    u32 &at(u32 reg) { return gte.registers[reg]; }
    s16 getLow(u32 reg) { return static_cast<s16>(at(reg)); }
    s16 getHigh(u32 reg) { return static_cast<s16>(at(reg) >> 16); }
    void setLow(u32 reg, s32 v) { at(reg) = (at(reg) & 0xFFFF0000u) | static_cast<u16>(v); }
    void setHigh(u32 reg, s32 v) { at(reg) = (at(reg) & 0xFFFFu) | static_cast<u32>(static_cast<u16>(v)) << 16; }
    u8 getByte(u32 reg, u32 n) { return static_cast<u8>(at(reg) >> (8 * n)); }
    void setByte(u32 reg, u32 n, u32 v) { at(reg) = (at(reg) & ~(0xFFu << (8 * n))) | (v & 0xFF) << (8 * n); }

    s32 getIr(u32 n) { return getLow(ir0 + n); }
    s32 getMac(u32 n) { return static_cast<s32>(at(mac0 + n)); }
    void setMac(u32 n, s32 v) { at(mac0 + n) = static_cast<u32>(v); }
    s32 getRgb(u32 n) { return getByte(rgbc, n); }

    s32 limit(s32 v, s32 max, s32 min, u32 bit) {
        if (v > max) {
            at(flag) |= bit;
            return max;
        }
        if (v < min) {
            at(flag) |= bit;
            return min;
        }
        return v;
    }
    /// MAC1-3 from a sum: overflow flags, then the sf shift.
    s32 checkMac(u32 n, Mac m) {
        if (m.positive)
            at(flag) |= macPositive[n];
        if (m.negative)
            at(flag) |= macNegative[n];
        return static_cast<s32>(m.value >> shift);
    }
    s64 checkMac0(s64 v) {
        if (v > 0x7FFFFFFF)
            at(flag) |= gteFlag::mac0Positive;
        if (v < -0x80000000ll)
            at(flag) |= gteFlag::mac0Negative;
        return v;
    }
    s32 limitIr(u32 n, s32 v, bool lowerZero) { return limit(v, 0x7FFF, lowerZero ? 0 : -0x8000, irSaturated[n]); }
    void setIrFromMac() {
        for (u32 n = 1; n <= 3; n++)
            setLow(ir0 + n, limitIr(n, getMac(n), lm));
    }

    /// Element (row, col) of matrix mx: rotation, light, light color, or the garbage matrix of mx 3.
    s32 getMatrix(u32 mx, u32 row, u32 col) {
        const u32 linear = row * 3 + col;
        if (mx < 3) {
            const u32 reg = rotation + mx * 8 + linear / 2;
            return linear & 1 ? getHigh(reg) : getLow(reg);
        }
        if (linear == 0)
            return -getRgb(0) * 16;
        if (linear == 1)
            return getRgb(0) * 16;
        if (linear == 2)
            return getIr(0);
        return linear <= 5 ? getLow(rotation + 1) : getLow(rotation + 2);
    }
    /// Component c of vector v: V0-V2, or IR1-3 for v 3.
    s32 getVertex(u32 v, u32 c) {
        if (v == 3)
            return getIr(1 + c);
        return c == 0 ? getLow(v * 2) : c == 1 ? getHigh(v * 2) : getLow(v * 2 + 1);
    }
    /// Component c of control vector cv: translation, background color, far color, or zero.
    s64 getControlVector(u32 cv, u32 c) { return cv == 3 ? 0 : static_cast<s32>(at(rotation + cv * 8 + 5 + c)); }

    /// MAC = cv * 0x1000 + mx * v, IR from MAC. With cv 2 (far color) the hardware drops the first column's sum
    /// from MAC and only checks it for flags.
    void multiply(u32 mx, u32 v, u32 cv) {
        if (cv == 2) {
            for (u32 n = 0; n < 3; n++)
                setMac(n + 1, checkMac(n + 1, Mac(s64{getMatrix(mx, n, 1)} * getVertex(v, 1)) + s64{getMatrix(mx, n, 2)} * getVertex(v, 2)));
            for (u32 n = 0; n < 3; n++)
                limitIr(n + 1, checkMac(n + 1, Mac(getControlVector(cv, n) << 12) + s64{getMatrix(mx, n, 0)} * getVertex(v, 0)), false);
        } else {
            for (u32 n = 0; n < 3; n++)
                setMac(n + 1, checkMac(n + 1, Mac(getControlVector(cv, n) << 12) + s64{getMatrix(mx, n, 0)} * getVertex(v, 0)
                    + s64{getMatrix(mx, n, 1)} * getVertex(v, 1) + s64{getMatrix(mx, n, 2)} * getVertex(v, 2)));
        }
        setIrFromMac();
    }

    void pushColor() {
        at(rgb0) = at(rgb1);
        at(rgb1) = at(rgb2);
        setByte(rgb2, 3, getByte(rgbc, 3));
        for (u32 n = 0; n < 3; n++)
            setByte(rgb2, n, static_cast<u32>(limit(getMac(n + 1) >> 4, 0xFF, 0, colorSaturated[n])));
    }

    /// MAC = in + IR0 * (FC * 0x1000 - in), IR from MAC.
    void depthCue(s64 red, s64 green, s64 blue) {
        const s64 in[] = {red, green, blue};
        for (u32 n = 0; n < 3; n++) {
            const s32 toFar = limitIr(n + 1, checkMac(n + 1, Mac((getControlVector(2, n) << 12) - in[n])), false);
            setMac(n + 1, checkMac(n + 1, Mac(in[n] + s64{getIr(0)} * toFar)));
        }
        setIrFromMac();
    }
    void depthCueColor() {
        depthCue(s64{getRgb(0) << 4} * getIr(1), s64{getRgb(1) << 4} * getIr(2), s64{getRgb(2) << 4} * getIr(3));
    }
    void applyColor() {
        for (u32 n = 0; n < 3; n++)
            setMac(n + 1, checkMac(n + 1, Mac(s64{getRgb(n) << 4} * getIr(n + 1))));
        setIrFromMac();
    }

    void transformPerspective(u32 v, bool last) {
        Mac sums[3] = {Mac(0), Mac(0), Mac(0)};
        for (u32 n = 0; n < 3; n++) {
            sums[n] = Mac(getControlVector(0, n) << 12) + s64{getMatrix(0, n, 0)} * getVertex(v, 0)
                + s64{getMatrix(0, n, 1)} * getVertex(v, 1) + s64{getMatrix(0, n, 2)} * getVertex(v, 2);
            setMac(n + 1, checkMac(n + 1, sums[n]));
        }
        const s64 raw3 = sums[2].value;
        setLow(ir0 + 1, limitIr(1, getMac(1), lm));
        setLow(ir0 + 2, limitIr(2, getMac(2), lm));
        // IR3 saturates on MAC3 >> shift but flags on MAC3 >> 12, whatever sf is.
        const s32 z12 = static_cast<s32>(raw3 >> 12);
        if (z12 < -0x8000 || z12 > 0x7FFF)
            at(flag) |= gteFlag::ir3Saturated;
        setLow(ir0 + 3, std::clamp(static_cast<s32>(raw3 >> shift), lm ? 0 : -0x8000, 0x7FFF));
        for (u32 n = 0; n < 3; n++)
            setLow(sz0 + n, getLow(sz0 + n + 1));
        setLow(sz0 + 3, limit(z12, 0xFFFF, 0, gteFlag::szSaturated));

        const u32 quotient = gte.divide(gte.getViewDistance(), static_cast<u16>(getLow(sz0 + 3)));
        at(sxy0) = at(sxy1);
        at(sxy1) = at(sxy2);
        const s64 x = checkMac0(s64{static_cast<s32>(at(offsetX))} + s64{getIr(1)} * quotient) >> 16;
        const s64 y = checkMac0(s64{static_cast<s32>(at(offsetY))} + s64{getIr(2)} * quotient) >> 16;
        setLow(sxy2, static_cast<s32>(std::clamp<s64>(x, -0x400, 0x3FF)));
        if (x < -0x400 || x > 0x3FF)
            at(flag) |= gteFlag::sxSaturated;
        setHigh(sxy2, static_cast<s32>(std::clamp<s64>(y, -0x400, 0x3FF)));
        if (y < -0x400 || y > 0x3FF)
            at(flag) |= gteFlag::sySaturated;
        if (gte.screenTable.isEnabled())
            pushScreenPoint(sums[0].value, sums[1].value, raw3);
        if (last) {
            const s64 depth = checkMac0(s64{static_cast<s32>(at(depthB))} + s64{getLow(depthA)} * quotient);
            setMac(0, static_cast<s32>(depth));
            if ((depth >> 12) < 0 || (depth >> 12) > 0x1000)
                at(flag) |= gteFlag::ir0Saturated;
            setLow(ir0, std::clamp(static_cast<s32>(depth >> 12), 0, 0x1000));
        }
    }

    /// The SXY2 just written without its rounding: X, Y and Z from the unshifted sums, H / Z undivided. A point
    /// whose whole pixel differs from SXY2's (saturation, a divide overflow) keeps SXY2.
    void pushScreenPoint(s64 sumX, s64 sumY, s64 sumZ) {
        ScreenPoint point = getIntegerPoint(at(sxy2));
        const double scale = 1.0 / static_cast<double>(1 << shift);
        const double z = static_cast<double>(sumZ) / 4096.0;
        point.cameraX = static_cast<float>(static_cast<double>(sumX) * scale);
        point.cameraY = static_cast<float>(static_cast<double>(sumY) * scale);
        point.cameraZ = static_cast<float>(z);
        if (z >= 1.0) {
            const double h = gte.getViewDistance();
            const double x = static_cast<s32>(at(offsetX)) / 65536.0 + static_cast<double>(sumX) * scale * h / z;
            const double y = static_cast<s32>(at(offsetY)) / 65536.0 + static_cast<double>(sumY) * scale * h / z;
            if (std::abs(x - point.x - 0.5) < 1.5 && std::abs(y - point.y - 0.5) < 1.5) {
                point.x = static_cast<float>(x);
                point.y = static_cast<float>(y);
            }
        }
        gte.screenPoints[0] = gte.screenPoints[1];
        gte.screenPoints[1] = gte.screenPoints[2];
        gte.screenPoints[2] = point;
    }

    void averageZ(s32 scale, u32 first) {
        s64 sum = 0;
        for (u32 n = first; n < 4; n++)
            sum += s64{scale} * static_cast<u16>(getLow(sz0 + n));
        setMac(0, static_cast<s32>(checkMac0(sum)));
        setLow(otz, limit(static_cast<s32>(sum >> 12), 0xFFFF, 0, gteFlag::szSaturated));
    }

    void normalClip() {
        const s64 x0 = getLow(sxy0), y0 = getHigh(sxy0), x1 = getLow(sxy1), y1 = getHigh(sxy1), x2 = getLow(sxy2),
                  y2 = getHigh(sxy2);
        setMac(0, static_cast<s32>(checkMac0(x0 * y1 + x1 * y2 + x2 * y0 - x0 * y2 - x1 * y0 - x2 * y1)));
    }

    void outerProduct() {
        const s64 d1 = getLow(rotation), d2 = getLow(rotation + 2), d3 = getLow(rotation + 4);
        setMac(1, checkMac(1, Mac(d2 * getIr(3) - d3 * getIr(2))));
        setMac(2, checkMac(2, Mac(d3 * getIr(1) - d1 * getIr(3))));
        setMac(3, checkMac(3, Mac(d1 * getIr(2) - d2 * getIr(1))));
        setIrFromMac();
    }

    void square() {
        for (u32 n = 1; n <= 3; n++)
            setMac(n, checkMac(n, Mac(s64{getIr(n)} * getIr(n))));
        setIrFromMac();
    }

    void interpolate(bool accumulate) {
        for (u32 n = 1; n <= 3; n++) {
            const s64 base = accumulate ? s64{getMac(n)} << shift : 0;
            setMac(n, checkMac(n, Mac(base + s64{getIr(0)} * getIr(n))));
        }
        setIrFromMac();
        pushColor();
    }
};
}

u32 getRtpsQuotient(u16 numerator, u16 denominator) {
    if (numerator >= denominator * 2)
        return 0x1FFFF;
    const s32 shift = std::countl_zero(denominator);
    const s32 d = (denominator << shift) & 0x7FFF;
    const s32 u = unrTable[(d + 0x40) >> 7] + 0x101;
    const s32 e = ((0x80 - u * (d + 0x8000)) >> 8) & 0x1FFFF;
    const u32 reciprocal = static_cast<u32>((u * e) + 0x80) >> 8;
    const u64 quotient = (u64{reciprocal} * static_cast<u32>(numerator << shift) + 0x8000) >> 16;
    return static_cast<u32>(std::min<u64>(0x1FFFF, quotient));
}

u32 getRtpsWord(double x, double y, double z, u16 h, s32 offsetX, s32 offsetY) {
    // The sums as MAC1-3 hold them, in 1/4096 units, so a point at a whole camera unit stays there.
    const auto getMac = [](double value) { return std::llround(std::clamp(value, -1e9, 1e9) * 4096.0); };
    const s64 macX = getMac(x), macY = getMac(y), macZ = getMac(z);
    const u16 sz = static_cast<u16>(std::clamp<s64>(macZ >> 12, 0, 0xFFFF));
    s64 sx = 0, sy = 0;
    if (h >= sz * 2) {
        sx = static_cast<s64>(std::floor(offsetX / 65536.0 + x * h / z));
        sy = static_cast<s64>(std::floor(offsetY / 65536.0 + y * h / z));
    } else {
        const s64 quotient = getRtpsQuotient(h, sz);
        sx = (offsetX + std::clamp<s64>(macX >> 12, -0x8000, 0x7FFF) * quotient) >> 16;
        sy = (offsetY + std::clamp<s64>(macY >> 12, -0x8000, 0x7FFF) * quotient) >> 16;
    }
    return static_cast<u32>(std::clamp<s64>(sx, -0x400, 0x3FF) & 0xFFFF) |
           static_cast<u32>(std::clamp<s64>(sy, -0x400, 0x3FF)) << 16;
}

u32 Gte::divide(u16 numerator, u16 denominator) {
    if (numerator >= denominator * 2)
        registers[flag] |= gteFlag::divideOverflow;
    return getRtpsQuotient(numerator, denominator);
}

u16 Gte::getViewDistance() const {
    const u32 h = readControl(26) & 0xFFFF;
    return static_cast<u16>(viewPercent == 100 ? h : std::min<u32>(0xFFFF, h * 100 / viewPercent));
}

u32 Gte::getHardwareBits(u32 reg, u32 word) {
    switch (reg) {
    case 1: case 3: case 5: case 8: case 9: case 10: case 11:
        return static_cast<u32>(static_cast<s32>(static_cast<s16>(word)));
    case 7: case 16: case 17: case 18: case 19:
        return static_cast<u16>(word);
    default:
        return word;
    }
}

u32 Gte::readData(u32 reg) {
    u32 &r = registers[reg & 31];
    switch (reg & 31) {
    case 1: case 3: case 5: case 7: case 8: case 9: case 10: case 11: case 16: case 17: case 18: case 19:
        r = getHardwareBits(reg & 31, r);
        break;
    case sxyp:
        r = registers[sxy2];
        break;
    case irgb: case orgb: {
        u32 packed = 0;
        for (u32 n = 0; n < 3; n++)
            packed |= static_cast<u32>(std::clamp(static_cast<s16>(registers[ir0 + 1 + n]) >> 7, 0, 0x1F)) << (5 * n);
        r = packed;
        break;
    }
    default:
        break;
    }
    return r;
}

void Gte::storeData(GameAddr address, u32 reg) {
    const u32 value = readData(reg);
    at<u32>(address) = value;
    const u32 n = reg & 31;
    if (screenTable.isEnabled() && n >= sxy0 && n <= sxyp) {
        const ScreenPoint &point = screenPoints[n == sxyp ? 2 : n - sxy0];
        if (point.word == value)
            screenTable.store(address, point);
    }
}

void Gte::writeData(u32 reg, u32 value) {
    Command c{*this, 0, false};
    if (screenTable.isEnabled() && (reg & 31) >= sxy0 && (reg & 31) <= sxyp) {
        if ((reg & 31) == sxyp) {
            screenPoints[0] = screenPoints[1];
            screenPoints[1] = screenPoints[2];
        }
        screenPoints[(reg & 31) == sxyp ? 2 : (reg & 31) - sxy0] = getIntegerPoint(value);
    }
    switch (reg & 31) {
    case sxyp:
        registers[sxy0] = registers[sxy1];
        registers[sxy1] = registers[sxy2];
        registers[sxy2] = value;
        break;
    case irgb:
        c.setLow(ir0 + 1, static_cast<s32>((value & 0x1F) << 7));
        c.setLow(ir0 + 2, static_cast<s32>((value & 0x3E0) << 2));
        c.setLow(ir0 + 3, static_cast<s32>((value & 0x7C00) >> 3));
        break;
    case lzcs:
        registers[lzcr] = countLeadingBits(value);
        break;
    case lzcr:
        return;
    default:
        break;
    }
    registers[reg & 31] = value;
}

void Gte::writeControl(u32 reg, u32 value) {
    switch (reg & 31) {
    case 4: case 12: case 20: case 26: case 27: case 29: case 30:
        value = static_cast<u32>(static_cast<s32>(static_cast<s16>(value)));
        break;
    case 31:
        value &= 0x7FFFF000u;
        if (value & gteFlag::errorBits)
            value |= gteFlag::error;
        break;
    default:
        break;
    }
    registers[32 + (reg & 31)] = value;
}

void Gte::execute(u32 command) {
    Command c{*this, (command >> 19) & 1 ? 12 : 0, ((command >> 10) & 1) != 0};
    registers[flag] = 0;
    switch (static_cast<GteCommand>(command & 0x3F)) {
    case GteCommand::rtps:
        c.transformPerspective(0, true);
        break;
    case GteCommand::rtpt:
        for (u32 v = 0; v < 3; v++)
            c.transformPerspective(v, v == 2);
        break;
    case GteCommand::nclip:
        c.normalClip();
        break;
    case GteCommand::op:
        c.outerProduct();
        break;
    case GteCommand::dpcs:
        c.depthCue(s64{c.getRgb(0) << 16}, s64{c.getRgb(1) << 16}, s64{c.getRgb(2) << 16});
        c.pushColor();
        break;
    case GteCommand::intpl:
        c.depthCue(s64{c.getIr(1)} << 12, s64{c.getIr(2)} << 12, s64{c.getIr(3)} << 12);
        c.pushColor();
        break;
    case GteCommand::mvmva:
        c.multiply((command >> 17) & 3, (command >> 15) & 3, (command >> 13) & 3);
        break;
    case GteCommand::ncds:
    case GteCommand::ncdt:
        for (u32 v = 0; v < (static_cast<GteCommand>(command & 0x3F) == GteCommand::ncdt ? 3u : 1u); v++) {
            c.multiply(1, v, 3);
            c.multiply(2, 3, 1);
            c.depthCueColor();
            c.pushColor();
        }
        break;
    case GteCommand::cdp:
        c.multiply(2, 3, 1);
        c.depthCueColor();
        c.pushColor();
        break;
    case GteCommand::nccs:
    case GteCommand::ncct:
        for (u32 v = 0; v < (static_cast<GteCommand>(command & 0x3F) == GteCommand::ncct ? 3u : 1u); v++) {
            c.multiply(1, v, 3);
            c.multiply(2, 3, 1);
            c.applyColor();
            c.pushColor();
        }
        break;
    case GteCommand::cc:
        c.multiply(2, 3, 1);
        c.applyColor();
        c.pushColor();
        break;
    case GteCommand::ncs:
    case GteCommand::nct:
        for (u32 v = 0; v < (static_cast<GteCommand>(command & 0x3F) == GteCommand::nct ? 3u : 1u); v++) {
            c.multiply(1, v, 3);
            c.multiply(2, 3, 1);
            c.pushColor();
        }
        break;
    case GteCommand::sqr:
        c.square();
        break;
    case GteCommand::dcpl:
        c.depthCueColor();
        c.pushColor();
        break;
    case GteCommand::dpct:
        for (u32 v = 0; v < 3; v++) {
            c.depthCue(s64{c.getByte(rgb0, 0) << 16}, s64{c.getByte(rgb0, 1) << 16}, s64{c.getByte(rgb0, 2) << 16});
            c.pushColor();
        }
        break;
    case GteCommand::avsz3:
        c.averageZ(c.getLow(zScale3), 1);
        break;
    case GteCommand::avsz4:
        c.averageZ(c.getLow(zScale4), 0);
        break;
    case GteCommand::gpf:
        c.interpolate(false);
        break;
    case GteCommand::gpl:
        c.interpolate(true);
        break;
    default:
        logError("%s: command %07X", __func__, command & 0x1FFFFFF);
        std::abort();
    }
}

void ScreenTable::setEnabled(bool enabled) {
    if (enabled == isEnabled())
        return;
    if (enabled)
        entries.resize(size);
    else
        std::vector<Entry>().swap(entries);
}

namespace {
// The entry for `address` in a ScreenTable, const or not.
template <typename Table>
auto &getEntry(Table &table, GameAddr address) {
    const u32 offset = address - table.rangeStart;
    return offset < table.range.size() * 4 ? table.range[offset >> 2]
                                           : table.entries[address >> 2 & (ScreenTable::size - 1)];
}
}  // namespace

void ScreenTable::setRange(GameAddr start, u32 bytes) {
    if (start == rangeStart && range.size() == bytes / 4)
        return;
    rangeStart = start;
    range.assign(bytes / 4, {});
}


void ScreenTable::store(GameAddr address, const ScreenPoint &point) {
    getEntry(*this, address) = {address, frame, point};
}

const ScreenPoint *ScreenTable::find(GameAddr address, u32 word) const {
    if (!isEnabled())
        return nullptr;
    const Entry &entry = getEntry(*this, address);
    if (entry.address != address || entry.point.word != word || frame - entry.frame > 1)
        return nullptr;
    return &entry.point;
}

Gte &getGte() {
    static Gte gte;
    return gte;
}
}

extern "C" smt::u32 smtGteRead(smt::u32 reg) {
    smt::Gte &gte = smt::getGte();
    return reg < 32 ? gte.readData(reg) : gte.readControl(reg - 32);
}

extern "C" void smtGteWrite(smt::u32 reg, smt::u32 value) {
    smt::Gte &gte = smt::getGte();
    if (reg < 32)
        gte.writeData(reg, value);
    else
        gte.writeControl(reg - 32, value);
}

extern "C" void smtGteCommand(smt::u32 word) { smt::getGte().execute(word); }

extern "C" void smtGteStore(smt::u32 address, smt::u32 reg) { smt::getGte().storeData(address, reg); }

// libgte functions as native bodies on their IDB prototypes. Each does the original's GTE
// register traffic in the same order, since the GTE registers are outputs too; the replay checks them against the
// vectors (replace.tsv kind `exact`).
using namespace smt;

namespace {
/// GTE command words as libgte issues them.
constexpr u32 rtptShifted = 0x280030;
constexpr u32 rtpsShifted = 0x180001;
constexpr u32 rotateV0Shifted = 0x486012;     // MVMVA sf, rotation x V0, no translation
constexpr u32 rotateIr = 0x41E012;            // MVMVA rotation x IR, no translation
constexpr u32 rotateIrShifted = 0x49E012;     // the same with sf
constexpr u32 interpolateShifted = 0x198003D; // GPF sf

/// Game data libgte uses, by PS1 address.
constexpr u32 rcossinTable = 0x800B0794;     // rcossin_tbl: {sin, cos} s16 pairs per 4096th of a turn
constexpr u32 matrixStackPointer = 0x800B47B0;
constexpr u32 matrixStack = 0x800B47B4;      // PopMatrix_tbl: 20 saved rotation and translation sets
constexpr u32 sqrtTable = 0x800B4AB4;

u32 &getWord(GameAddr address, u32 offset = 0) { return at<u32>(address + offset); }

void setControls(u32 first, GameAddr words, u32 count) {
    Gte &gte = getGte();
    for (u32 i = 0; i < count; i++)
        gte.writeControl(first + i, getWord(words, 4 * i));
}

/// One matrix product column pass shared by MulMatrix and MulMatrix2: rotation = m0, result = m0 x m1 into `out`.
GameAddr multiplyMatrices(GameAddr m0, GameAddr m1, GameAddr out) {
    Gte &gte = getGte();
    setControls(0, m0, 5);
    gte.writeData(0, at<u16>(m1) | (getWord(m1, 4) & 0xFFFF0000u));
    gte.writeData(1, getWord(m1, 0xC));
    gte.execute(rotateV0Shifted);
    const u32 column1 = at<u16>(m1 + 2) | getWord(m1, 8) << 16;
    const u32 z1 = static_cast<u32>(s32{at<s16>(m1 + 0xE)});
    const u32 a0 = gte.readData(9), a1 = gte.readData(10), a2 = gte.readData(11);
    gte.writeData(0, column1);
    gte.writeData(1, z1);
    gte.execute(rotateV0Shifted);
    const u32 column2 = at<u16>(m1 + 4) | (getWord(m1, 8) & 0xFFFF0000u);
    const u32 z2 = getWord(m1, 0x10);
    const u32 b0 = gte.readData(9), b1 = gte.readData(10), b2 = gte.readData(11);
    gte.writeData(0, column2);
    gte.writeData(1, z2);
    gte.execute(rotateV0Shifted);
    getWord(out, 0) = (a0 & 0xFFFF) | b0 << 16;
    getWord(out, 0xC) = (a2 & 0xFFFF) | b2 << 16;
    const u32 c0 = gte.readData(9), c1 = gte.readData(10);
    getWord(out, 4) = (c0 & 0xFFFF) | a1 << 16;
    getWord(out, 8) = (b1 & 0xFFFF) | c1 << 16;
    getWord(out, 0x10) = gte.readData(11);
    return out;
}

/// rcossin_tbl's word for angle `a`, with the sine negated for a negative angle: cos << 16 | sin.
u32 getCosSin(s32 a) {
    static const GameAddr table = findGameAddress(rcossinTable);
    const u32 sign = static_cast<u32>(a >> 31);
    const u32 entry = getWord(table, ((static_cast<u32>(a) + sign) ^ sign) << 2 & 0x3FFC);
    return (entry & 0xFFFF0000u) | (((entry << 16) + sign) ^ sign) >> 16;
}
}

extern "C" s32 _InitGeom(void) {
    Gte &gte = getGte();
    gte.writeControl(24, 0);
    gte.writeControl(25, 0);
    gte.writeControl(26, 1000);
    gte.writeControl(27, static_cast<u32>(-0x1062));
    gte.writeControl(28, 0x1400000);
    gte.writeControl(29, 0x155);
    gte.writeControl(30, 0x100);
    return 0;
}

extern "C" void SetRotMatrix(u32 m) { setControls(0, m, 5); }
extern "C" void SetTransMatrix(u32 m) { setControls(5, m + 0x14, 3); }
extern "C" void SetLightMatrix(u32 m) { setControls(8, m, 5); }
extern "C" void SetColorMatrix(u32 m) { setControls(16, m, 5); }
extern "C" void SetGeomOffset(s32 ofx, s32 ofy) {
    getGte().writeControl(24, static_cast<u32>(ofx) << 16);
    getGte().writeControl(25, static_cast<u32>(ofy) << 16);
}
extern "C" void SetGeomScreen(s32 h) { getGte().writeControl(26, static_cast<u32>(h)); }
extern "C" s32 ReadGeomScreen(void) { return static_cast<s32>(getGte().readControl(26)); }
extern "C" void SetBackColor(s32 r, s32 g, s32 b) {
    getGte().writeControl(13, static_cast<u32>(r) << 4);
    getGte().writeControl(14, static_cast<u32>(g) << 4);
    getGte().writeControl(15, static_cast<u32>(b) << 4);
}
extern "C" void SetFarColor(s32 r, s32 g, s32 b) {
    getGte().writeControl(21, static_cast<u32>(r) << 4);
    getGte().writeControl(22, static_cast<u32>(g) << 4);
    getGte().writeControl(23, static_cast<u32>(b) << 4);
}
extern "C" void SetDQA(s32 dqa) { getGte().writeControl(27, static_cast<u32>(dqa)); }
extern "C" void SetDQB(s32 dqb) { getGte().writeControl(28, static_cast<u32>(dqb)); }

extern "C" void PushMatrix(void) {
    static const GameAddr pointer = findGameAddress(matrixStackPointer), stack = findGameAddress(matrixStack);
    const s32 offset = at<s32>(pointer);
    if (offset >= 0x280) {
        logError("%s: the matrix stack is full", __func__);
        return;
    }
    for (u32 i = 0; i < 8; i++)
        getWord(stack, static_cast<u32>(offset) + 4 * i) = getGte().readControl(i);
    at<s32>(pointer) = offset + 0x20;
}

extern "C" void PopMatrix(void) {
    static const GameAddr pointer = findGameAddress(matrixStackPointer), stack = findGameAddress(matrixStack);
    if (at<s32>(pointer) <= 0) {
        logError("%s: the matrix stack is empty", __func__);
        return;
    }
    const s32 offset = at<s32>(pointer) - 0x20;
    at<s32>(pointer) = offset;
    setControls(0, stack + static_cast<u32>(offset), 8);
}

extern "C" u32 MulMatrix(u32 m0, u32 m1) { return multiplyMatrices(m0, m1, m0); }
extern "C" u32 MulMatrix2(u32 m0, u32 m1) { return multiplyMatrices(m0, m1, m1); }

/// v1 = m x v0 for 32-bit v0: the high 17 bits and the low 15 go through the GTE apart, the high part shifted back.
extern "C" u32 ApplyMatrixLV(u32 m, u32 v0, u32 v1) {
    Gte &gte = getGte();
    setControls(0, m, 5);
    u32 high[3], low[3];
    for (u32 i = 0; i < 3; i++) {
        const u32 x = getWord(v0, 4 * i);
        if (static_cast<s32>(x) < 0) {
            const u32 n = 0u - x;
            high[i] = 0u - static_cast<u32>(static_cast<s32>(n) >> 15);
            low[i] = 0u - (n & 0x7FFF);
        } else {
            high[i] = static_cast<u32>(static_cast<s32>(x) >> 15);
            low[i] = x & 0x7FFF;
        }
    }
    for (u32 i = 0; i < 3; i++)
        gte.writeData(9 + i, high[i]);
    gte.execute(rotateIr);
    const u32 h0 = gte.readData(25), h1 = gte.readData(26), h2 = gte.readData(27);
    for (u32 i = 0; i < 3; i++)
        gte.writeData(9 + i, low[i]);
    gte.execute(rotateIrShifted);
    const u32 l0 = gte.readData(25), l1 = gte.readData(26), l2 = gte.readData(27);
    getWord(v1, 0) = l0 + (h0 << 3);
    getWord(v1, 4) = l1 + (h1 << 3);
    getWord(v1, 8) = l2 + (h2 << 3);
    return v1;
}

extern "C" s32 RotTransPers4(u32 v0, u32 v1, u32 v2, u32 v3, u32 sxy0, u32 sxy1, u32 sxy2, u32 sxy3, u32 p, u32 flag) {
    Gte &gte = getGte();
    const u32 vertices[] = {v0, v1, v2};
    for (u32 i = 0; i < 3; i++) {
        gte.writeData(2 * i, getWord(vertices[i]));
        gte.writeData(2 * i + 1, getWord(vertices[i], 4));
    }
    gte.execute(rtptShifted);
    gte.storeData(sxy0, 12);
    gte.storeData(sxy1, 13);
    gte.storeData(sxy2, 14);
    const u32 firstFlag = gte.readControl(31);
    gte.writeData(0, getWord(v3));
    gte.writeData(1, getWord(v3, 4));
    gte.execute(rtpsShifted);
    gte.storeData(sxy3, 14);
    getWord(p) = gte.readData(8);
    getWord(flag) = gte.readControl(31) | firstFlag;
    return static_cast<s32>(gte.readData(19)) >> 2;
}

/// sqrt(a) in 20.12 fixed point: LZCR normalizes a to 8 bits, _sqrt_tbl gives the root, the shift scales it back.
extern "C" u32 SquareRoot0(s32 a) {
    static const GameAddr table = findGameAddress(sqrtTable);
    Gte &gte = getGte();
    gte.writeData(30, static_cast<u32>(a));
    const u32 zeros = gte.readData(31);
    if (zeros == 32)
        return 0;
    const u32 even = zeros & ~1u;
    const u32 scale = static_cast<u32>(static_cast<s32>(0x1F - even) >> 1);
    const s32 shift = static_cast<s32>(even) - 0x18;
    const u32 top = shift >= 0 ? static_cast<u32>(a) << (shift & 31) : static_cast<u32>(a >> ((0x18 - even) & 31));
    const u32 root = static_cast<u32>(s32{at<s16>(table + ((top - 0x40) << 1))});
    return (root << (scale & 31)) >> 12;
}

/// m = rotation by r (x, then y, then z), the products of sines and cosines through GPF.
extern "C" u32 RotMatrix_gte(u32 r, u32 m) {
    Gte &gte = getGte();
    const u32 z = getCosSin(at<s16>(r + 4));
    const u32 y = getCosSin(static_cast<s32>(getWord(r)) >> 16);
    const u32 x = getCosSin(at<s16>(r));
    const s32 cx = static_cast<s32>(x) >> 16, sx = static_cast<s16>(x);
    const s32 cy = static_cast<s32>(y) >> 16, sy = static_cast<s16>(y);
    const s32 cz = static_cast<s32>(z) >> 16, sz = static_cast<s16>(z);
    auto multiply = [&gte](s32 scale, s32 a, s32 b, s32 c, u32 out[3]) {
        gte.writeData(8, static_cast<u32>(scale));
        gte.writeData(9, static_cast<u32>(a));
        gte.writeData(10, static_cast<u32>(b));
        gte.writeData(11, static_cast<u32>(c));
        gte.execute(interpolateShifted);
        for (u32 i = 0; i < 3; i++)
            out[i] = gte.readData(9 + i);
    };
    u32 cxs[3], sxs[3], czs[3], szs[3];
    multiply(cx, sy, sz, cz, cxs);    // cx sy, cx sz, cx cz
    multiply(sx, sy, sz, cz, sxs);    // sx sy, sx sz, sx cz
    at<s16>(m + 0x10) = static_cast<s16>((cy * cx) >> 12);
    multiply(cz, cy, static_cast<s32>(sxs[0]), static_cast<s32>(cxs[0]), czs);
    multiply(sz, cy, static_cast<s32>(sxs[0]), static_cast<s32>(cxs[0]), szs);
    getWord(m, 4) = (czs[1] + cxs[1]) << 16 | (static_cast<u32>(sy) & 0xFFFF);
    getWord(m, 0) = (0u - szs[0]) << 16 | (czs[0] & 0xFFFF);
    getWord(m, 8) = (0u - static_cast<u32>((cy * sx) >> 12)) << 16 | ((cxs[2] - szs[1]) & 0xFFFF);
    getWord(m, 0xC) = ((sxs[1] - czs[2]) & 0xFFFF) | (sxs[2] + szs[2]) << 16;
    return m;
}

// libgs polygon subdivision: GsTMDdiv* call RCpoly*A, which split a polygon into four until the GsDIVPOLY depth and
// add the pieces to one OT entry through RCaddPoly*. The originals pass vertices in t0-t3 and thread the packet
// pointer through a0, so they are native here, with the same GTE traffic and work memory writes.
namespace {
/// A work vertex: s16 x y z, u v bytes, r g b code bytes, SXY word, SZ word.
namespace divVertex {
constexpr u32 uv = 8, rgb = 0xC, code = 0xF, sxy = 0x10, sz = 0x14, size = 0x18;
}

/// GsDIVPOLY fields the subdivision reads.
namespace divPoly {
constexpr u32 depth = 0, width = 4, height = 8, clut = 0xC, tpage = 0xE, color = 0x10, code = 0x13, ot = 0x14;
}

/// GTE registers the subdivision stores.
constexpr u32 sxyFirst = 12, szFirst = 17;

struct DivPolygonKind {
    u32 corners;
    bool textured, gouraud;
    bool centerFromEdges;  ///< RCpolyF4A: centre = mean of two edge midpoints, first RTPT with a stale V2
    bool leafStoresSz;     ///< RCpolyGT4A stores the second RTPT's SZ before its depth test
};

constexpr DivPolygonKind divF3{3, false, false, false, false}, divFT3{3, true, false, false, false},
    divG3{3, false, true, false, false}, divGT3{3, true, true, false, false}, divF4{4, false, false, true, false},
    divFT4{4, true, false, false, false}, divG4{4, false, true, false, false}, divGT4{4, true, true, false, true};

/// Offset of the corner pointers in a work frame (after the midpoints) and the frame size (with the saved ra word).
constexpr u32 getCornersOffset(u32 corners) { return (corners == 3 ? 3 : 5) * divVertex::size; }
constexpr u32 getFrameSize(u32 corners) { return getCornersOffset(corners) + 4 * corners + 4; }

/// True when every corner is nearer than H/2 or all lie past one edge of the GsDIVPOLY screen rectangle.
bool isDivPolygonCulled(u32 div, const u32 *corners, u32 count) {
    const Gte &gte = getGte();
    const u32 nearLimit = static_cast<u32>(static_cast<s32>(gte.readControl(26)) >> 1);
    auto all = [&](auto test) { return std::all_of(corners, corners + count, test); };
    if (all([&](u32 c) { return getWord(c, divVertex::sz) < nearLimit; }))
        return true;
    const u32 halfWidth = getWord(div, divPoly::width) >> 1, halfHeight = getWord(div, divPoly::height) >> 1;
    const u32 centerX = static_cast<u32>(static_cast<s32>(gte.readControl(24)) >> 16);
    const u32 centerY = static_cast<u32>(static_cast<s32>(gte.readControl(25)) >> 16);
    auto x = [](u32 c) { return s32{at<s16>(c + divVertex::sxy)}; };
    auto y = [](u32 c) { return s32{at<s16>(c + divVertex::sxy + 2)}; };
    const s32 right = static_cast<s32>(centerX + halfWidth), left = static_cast<s32>(centerX - halfWidth);
    const s32 bottom = static_cast<s32>(centerY + halfHeight), top = static_cast<s32>(centerY - halfHeight);
    return all([&](u32 c) { return x(c) > right; }) || all([&](u32 c) { return x(c) < left; })
        || all([&](u32 c) { return y(c) > bottom; }) || all([&](u32 c) { return y(c) < top; });
}

void setMidpointXyz(u32 out, u32 a, u32 b) {
    for (u32 i = 0; i < 6; i += 2)
        at<s16>(out + i) = static_cast<s16>((s32{at<s16>(a + i)} + at<s16>(b + i)) >> 1);
}

void setMidpointBytes(u32 out, u32 a, u32 b, u32 offset, u32 count) {
    for (u32 i = offset; i < offset + count; i++)
        at<u8>(out + i) = static_cast<u8>((at<u8>(a + i) + at<u8>(b + i)) >> 1);
}

/// The quad centre: the mean of four corners (sums of the edge pairs, then one shift).
void setCenterXyz(u32 out, const u32 *c) {
    for (u32 i = 0; i < 6; i += 2) {
        const s32 sum = (at<s16>(c[0] + i) + at<s16>(c[1] + i)) + (at<s16>(c[3] + i) + at<s16>(c[2] + i));
        at<s16>(out + i) = static_cast<s16>(sum >> 2);
    }
}

void setCenterBytes(u32 out, const u32 *c, u32 offset, u32 count) {
    for (u32 i = offset; i < offset + count; i++)
        at<u8>(out + i) = static_cast<u8>((at<u8>(c[0] + i) + at<u8>(c[1] + i) + at<u8>(c[3] + i) + at<u8>(c[2] + i)) >> 2);
}

void setAttributeMidpoints(const DivPolygonKind &kind, u32 out, u32 a, u32 b) {
    if (kind.textured)
        setMidpointBytes(out, a, b, divVertex::uv, 2);
    if (kind.gouraud)
        setMidpointBytes(out, a, b, divVertex::rgb, 3);
}

/// LWC2 of the XYZ words of `count` work vertices into V0-V2, then RTPT.
void projectVertices(const u32 *vertices, u32 count) {
    Gte &gte = getGte();
    for (u32 i = 0; i < count; i++) {
        gte.writeData(2 * i, getWord(vertices[i]));
        gte.writeData(2 * i + 1, getWord(vertices[i], 4));
    }
    gte.execute(rtptShifted);
}

void storeScreen(const u32 *vertices, u32 count, bool withSz) {
    Gte &gte = getGte();
    for (u32 i = 0; i < count; i++) {
        if (withSz)
            gte.storeData(vertices[i] + divVertex::sz, szFirst + i);
        gte.storeData(vertices[i] + divVertex::sxy, sxyFirst + i);
    }
}

/// RCaddPoly*: one primitive from the vertices into the packet, linked into the GsDIVPOLY OT entry.
u32 addDivPolygon(const DivPolygonKind &kind, u32 packet, u32 div, const u32 *v) {
    if (kind.gouraud)
        at<u8>(v[0] + divVertex::code) = at<u8>(div + divPoly::code);
    u32 offset = 4;
    if (!kind.gouraud) {
        getWord(packet, offset) = getWord(div, divPoly::color);
        offset += 4;
    }
    for (u32 i = 0; i < kind.corners; i++) {
        if (kind.gouraud) {
            getWord(packet, offset) = getWord(v[i], divVertex::rgb);
            offset += 4;
        }
        getWord(packet, offset) = getWord(v[i], divVertex::sxy);
        offset += 4;
        if (kind.textured) {
            const u32 high = i == 0 ? at<u16>(div + divPoly::clut) : i == 1 ? at<u16>(div + divPoly::tpage) : 0;
            getWord(packet, offset) = at<u16>(v[i] + divVertex::uv) | high << 16;
            offset += 4;
        }
    }
    const u32 ot = getWord(div, divPoly::ot);
    const u32 tag = getWord(ot);
    getWord(ot) = packet & 0xFFFFFF;
    getWord(packet) = tag | (offset / 4 - 1) << 24;
    return packet + offset;
}

/// RCpoly*A: `work` holds the midpoints, then the corner pointers; deeper levels use the frames after it.
u32 subdivideDivPolygon(const DivPolygonKind &kind, u32 packet, u32 div, s32 depth, u32 work) {
    const u32 n = kind.corners;
    const u32 cornersAt = getCornersOffset(n);
    u32 c[4];
    for (u32 i = 0; i < n; i++)
        c[i] = getWord(work, cornersAt + 4 * i);
    if (isDivPolygonCulled(div, c, n))
        return packet;

    // Pieces as corner lists: the triangle's midpoints m01 m12 m20, the quad's m01 m02 m13 m23 and centre.
    const u32 m[5] = {work, work + divVertex::size, work + 2 * divVertex::size, work + 3 * divVertex::size,
                      work + 4 * divVertex::size};
    u32 leaf[4][4], split[4][4];
    if (n == 3) {
        for (u32 i = 0; i < 3; i++)
            setMidpointXyz(m[i], c[i], c[(i + 1) % 3]);
        projectVertices(m, 3);
        for (u32 i = 0; i < 3; i++)
            setAttributeMidpoints(kind, m[i], c[i], c[(i + 1) % 3]);
        const u32 l[4][3] = {{c[1], m[1], m[0]}, {m[0], m[1], m[2]}, {c[0], m[0], m[2]}, {c[2], m[2], m[1]}};
        const u32 s[4][3] = {{c[0], m[0], m[2]}, {c[1], m[1], m[0]}, {c[2], m[2], m[1]}, {m[0], m[1], m[2]}};
        for (u32 i = 0; i < 4; i++)
            for (u32 j = 0; j < 3; j++) {
                leaf[i][j] = l[i][j];
                split[i][j] = s[i][j];
            }
    } else {
        const u32 m01 = m[0], m02 = m[1], m13 = m[2], m23 = m[3], center = m[4];
        if (kind.centerFromEdges) {
            setMidpointXyz(m01, c[0], c[1]);
            setMidpointXyz(m02, c[0], c[2]);
            const u32 first[] = {m01, m02};
            projectVertices(first, 2);
            setMidpointXyz(m23, c[3], c[2]);
            setMidpointXyz(m13, c[3], c[1]);
            setMidpointXyz(center, m01, m23);
            storeScreen(first, 2, true);
            const u32 second[] = {m13, m23, center};
            projectVertices(second, 3);
        } else {
            setMidpointXyz(m02, c[0], c[2]);
            setMidpointXyz(m13, c[3], c[1]);
            setMidpointXyz(m01, c[0], c[1]);
            setMidpointXyz(m23, c[3], c[2]);
            setCenterXyz(center, c);
            const u32 first[] = {m01, m02, center};
            projectVertices(first, 3);
            const u32 edges[4][3] = {{m02, c[0], c[2]}, {m13, c[3], c[1]}, {m01, c[0], c[1]}, {m23, c[3], c[2]}};
            for (const auto &e : edges)
                setAttributeMidpoints(kind, e[0], e[1], e[2]);
            if (kind.textured)
                setCenterBytes(center, c, divVertex::uv, 2);
            if (kind.gouraud)
                setCenterBytes(center, c, divVertex::rgb, 3);
            storeScreen(first, 3, true);
            const u32 second[] = {m13, m23};
            projectVertices(second, 2);
            if (kind.leafStoresSz)
                storeScreen(second, 2, true);
        }
        const u32 pieces[4][4] = {{c[0], m01, m02, center}, {c[1], m13, m01, center}, {c[2], m02, m23, center},
                                  {c[3], m23, m13, center}};
        for (u32 i = 0; i < 4; i++)
            for (u32 j = 0; j < 4; j++)
                leaf[i][j] = split[i][j] = pieces[i][j];
    }

    // The second RTPT's results: the triangle's only one, the quad's m13 m23 (and the F4 centre).
    const u32 last[] = {n == 3 ? m[0] : m[2], n == 3 ? m[1] : m[3], n == 3 ? m[2] : m[4]};
    const u32 lastCount = n == 3 || kind.centerFromEdges ? 3 : 2;
    depth++;
    if (static_cast<s32>(getWord(div, divPoly::depth)) == depth) {
        storeScreen(last, lastCount, false);
        for (const auto &piece : leaf)
            packet = addDivPolygon(kind, packet, div, piece);
        return packet;
    }
    storeScreen(last, lastCount, true);
    const u32 child = work + getFrameSize(n);
    for (const auto &piece : split) {
        for (u32 i = 0; i < n; i++)
            getWord(child, cornersAt + 4 * i) = piece[i];
        packet = subdivideDivPolygon(kind, packet, div, depth, child);
    }
    return packet;
}
}

extern "C" s32 RCpolyF3A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divF3, packet, div, depth, static_cast<u32>(work)));
}
extern "C" s32 RCpolyFT3A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divFT3, packet, div, depth, static_cast<u32>(work)));
}
extern "C" s32 RCpolyG3A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divG3, packet, div, depth, static_cast<u32>(work)));
}
extern "C" s32 RCpolyGT3A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divGT3, packet, div, depth, static_cast<u32>(work)));
}
extern "C" s32 RCpolyF4A(u32 packet, u32 div, s32 depth, u32 work) {
    return static_cast<s32>(subdivideDivPolygon(divF4, packet, div, depth, work));
}
extern "C" s32 RCpolyFT4A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divFT4, packet, div, depth, static_cast<u32>(work)));
}
extern "C" s32 RCpolyG4A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divG4, packet, div, depth, static_cast<u32>(work)));
}
extern "C" s32 RCpolyGT4A(u32 packet, u32 div, s32 depth, s32 work) {
    return static_cast<s32>(subdivideDivPolygon(divGT4, packet, div, depth, static_cast<u32>(work)));
}
