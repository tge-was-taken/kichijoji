#include "game.h"
#include "gte.h"
#include "memory.h"
#include <doctest.h>

using namespace smt;

namespace {
constexpr u32 sf = 1u << 19, lm = 1u << 10;

/// A register file with an identity rotation, light and color matrix, H 1000, and nothing else set.
Gte makeGte() {
    Gte gte;
    for (u32 m : {0u, 8u, 16u}) {
        gte.writeControl(m, 0x1000);
        gte.writeControl(m + 2, 0x1000);
        gte.writeControl(m + 4, 0x1000);
    }
    gte.writeControl(26, 1000);
    return gte;
}

void setVertex(Gte &gte, u32 v, s16 x, s16 y, s16 z) {
    gte.writeData(2 * v, static_cast<u16>(x) | static_cast<u32>(static_cast<u16>(y)) << 16);
    gte.writeData(2 * v + 1, static_cast<u32>(static_cast<u16>(z)));
}

void setIr(Gte &gte, s32 ir1, s32 ir2, s32 ir3) {
    gte.writeData(9, static_cast<u32>(ir1));
    gte.writeData(10, static_cast<u32>(ir2));
    gte.writeData(11, static_cast<u32>(ir3));
}

s32 getMac(Gte &gte, u32 n) { return static_cast<s32>(gte.readData(24 + n)); }
s32 getIr(Gte &gte, u32 n) { return static_cast<s32>(gte.readData(8 + n)); }
u32 getFlag(const Gte &gte) { return gte.readControl(31); }
u32 run(Gte &gte, GteCommand command, u32 bits = sf) {
    gte.execute(bits | static_cast<u32>(command));
    return getFlag(gte);
}
}

TEST_CASE("MFC2 extends halfword registers and writes the result back") {
    Gte gte;
    gte.writeData(9, 0x1234FFFF);
    CHECK(gte.readData(9) == 0xFFFFFFFFu);
    CHECK(gte.registers[9] == 0xFFFFFFFFu);
    gte.writeData(16, 0xFFFF8000);
    CHECK(gte.readData(16) == 0x8000u);
}

TEST_CASE("SXYP pushes the screen FIFO and reads back SXY2") {
    Gte gte;
    gte.writeData(15, 1);
    gte.writeData(15, 2);
    gte.writeData(15, 3);
    CHECK(gte.readData(12) == 1u);
    CHECK(gte.readData(13) == 2u);
    CHECK(gte.readData(14) == 3u);
    CHECK(gte.readData(15) == 3u);
}

TEST_CASE("IRGB sets IR1-3 and ORGB packs them, saturated to 5 bits") {
    Gte gte;
    gte.writeData(28, 0x7C1F);
    CHECK(getIr(gte, 1) == 0xF80);
    CHECK(getIr(gte, 2) == 0);
    CHECK(getIr(gte, 3) == 0xF80);
    setIr(gte, -5, 0x7FFF, 0x100);
    CHECK(gte.readData(29) == (0u | 0x1Fu << 5 | 2u << 10));
}

TEST_CASE("LZCS sets LZCR to the leading sign bits; LZCR is read only") {
    Gte gte;
    for (auto [value, bits] : {std::pair{0u, 32u}, {0xFFFFFFFFu, 32u}, {1u, 31u}, {0x80000000u, 1u}, {0x00FFFFFFu, 8u}}) {
        gte.writeData(30, value);
        CHECK(gte.readData(31) == bits);
    }
    gte.writeData(31, 5);
    CHECK(gte.readData(31) == 8u);
}

TEST_CASE("CTC2 sign-extends halfword controls and sums the FLAG error bit") {
    Gte gte;
    gte.writeControl(4, 0x0001FFFF);
    CHECK(gte.readControl(4) == 0xFFFFFFFFu);
    gte.writeControl(31, 0xFFFFFFFF);
    CHECK(gte.readControl(31) == 0xFFFFF000u);
    gte.writeControl(31, gteFlag::ir3Saturated & ~gteFlag::error);
    CHECK(gte.readControl(31) == gteFlag::ir3Saturated);
}

TEST_CASE("the UNR division gives H / SZ3 in 16.16 and overflows at twice SZ3") {
    Gte gte;
    CHECK(gte.divide(1000, 1000) == 0x10000u);
    CHECK(gte.divide(500, 1000) == 0x8000u);
    CHECK(getFlag(gte) == 0u);
    CHECK(gte.divide(2000, 1000) == 0x1FFFFu);
    CHECK(getFlag(gte) == gteFlag::divideOverflow);
}

TEST_CASE("RTPS projects V0") {
    Gte gte = makeGte();
    setVertex(gte, 0, 100, 50, 1000);
    CHECK(run(gte, GteCommand::rtps) == 0u);
    CHECK(gte.readData(14) == (100u | 50u << 16));
    CHECK(gte.readData(19) == 1000u);
    CHECK(getMac(gte, 3) == 1000);
}

TEST_CASE("RTPS projects with H scaled by the view percent and keeps the H register") {
    Gte gte = makeGte();
    gte.viewPercent = 80;
    setVertex(gte, 0, 100, 50, 1000);
    CHECK(run(gte, GteCommand::rtps) == 0u);
    CHECK(gte.readData(14) == (125u | 62u << 16));
    CHECK(gte.readControl(26) == 1000u);
    CHECK(gte.getViewDistance() == 1250u);
}

TEST_CASE("RTPS saturates SX and flags a division overflow") {
    Gte gte = makeGte();
    setVertex(gte, 0, 2000, 0, 100);
    CHECK(run(gte, GteCommand::rtps) == (gteFlag::divideOverflow | gteFlag::sxSaturated));
    CHECK(static_cast<s16>(gte.readData(14)) == 0x3FF);
}

TEST_CASE("the screen table keeps RTPS's sub-pixel point where SWC2 stores SXY2") {
    Memory memory;
    const GameAddr address = memory.getAddress(memory.getHeap().data());
    Gte gte = makeGte();
    setVertex(gte, 0, 100, 50, 999);
    run(gte, GteCommand::rtps);
    gte.storeData(address, 14);
    CHECK(at<u32>(address) == (100u | 50u << 16));
    CHECK(gte.screenTable.find(address, at<u32>(address)) == nullptr);

    gte.screenTable.setEnabled(true);
    run(gte, GteCommand::rtps);
    gte.storeData(address, 15);
    const ScreenPoint *point = gte.screenTable.find(address, 100u | 50u << 16);
    REQUIRE(point != nullptr);
    CHECK(point->x == doctest::Approx(100.1001).epsilon(1e-5));
    CHECK(point->y == doctest::Approx(50.0501).epsilon(1e-5));
    // Another word at the address (the game changed the vertex), or a point two frames old, is not used.
    CHECK(gte.screenTable.find(address, 101u | 50u << 16) == nullptr);
    gte.screenTable.frame += 2;
    CHECK(gte.screenTable.find(address, 100u | 50u << 16) == nullptr);
    // A word the game wrote to SXY2 has no fraction.
    gte.writeData(14, 7u | 8u << 16);
    gte.storeData(address + 4, 14);
    point = gte.screenTable.find(address + 4, 7u | 8u << 16);
    REQUIRE(point != nullptr);
    CHECK(point->x == 7.0f);
}

TEST_CASE("RTPT projects V0-V2 into the FIFO and sets IR0 from DQA and DQB") {
    Gte gte = makeGte();
    gte.writeControl(27, static_cast<u32>(-0x100));
    gte.writeControl(28, 0x1800000);
    setVertex(gte, 0, 10, 0, 1000);
    setVertex(gte, 1, 20, 0, 1000);
    setVertex(gte, 2, 30, 0, 1000);
    CHECK(run(gte, GteCommand::rtpt) == 0u);
    CHECK(gte.readData(12) == 10u);
    CHECK(gte.readData(13) == 20u);
    CHECK(gte.readData(14) == 30u);
    CHECK(getMac(gte, 0) == 0x800000);
    CHECK(getIr(gte, 0) == 0x800);
}

TEST_CASE("NCLIP gives twice the signed area of SXY0-2") {
    Gte gte;
    gte.writeData(12, 0);
    gte.writeData(13, 10);
    gte.writeData(14, 10u << 16);
    run(gte, GteCommand::nclip);
    CHECK(getMac(gte, 0) == 100);
}

TEST_CASE("AVSZ3 and AVSZ4 average SZ into OTZ") {
    Gte gte;
    gte.writeControl(29, 0x155);
    gte.writeControl(30, 0x100);
    for (u32 n = 0; n < 4; n++)
        gte.writeData(16 + n, n == 0 ? 100 : 300);
    run(gte, GteCommand::avsz3, 0);
    CHECK(getMac(gte, 0) == 0x155 * 900);
    CHECK(gte.readData(7) == 74u);
    run(gte, GteCommand::avsz4, 0);
    CHECK(gte.readData(7) == 0x100u * 1000 >> 12);
}

TEST_CASE("SQR squares IR and saturates IR3 without the error bit") {
    Gte gte;
    setIr(gte, 2, -3, 0x1000);
    CHECK(run(gte, GteCommand::sqr, 0) == gteFlag::ir3Saturated);
    CHECK(getIr(gte, 1) == 4);
    CHECK(getIr(gte, 2) == 9);
    CHECK(getMac(gte, 3) == 0x1000000);
    CHECK(getIr(gte, 3) == 0x7FFF);
}

TEST_CASE("OP crosses the rotation diagonal with IR") {
    Gte gte = makeGte();
    setIr(gte, 1, 2, 3);
    run(gte, GteCommand::op);
    CHECK(getMac(gte, 1) == 1);
    CHECK(getMac(gte, 2) == -2);
    CHECK(getMac(gte, 3) == 1);
}

TEST_CASE("MVMVA adds the translation, drops the first column with the far color, and flags MAC overflow") {
    Gte gte = makeGte();
    gte.writeControl(5, 10);
    gte.writeControl(6, 20);
    gte.writeControl(7, 30);
    setVertex(gte, 0, 1, 2, 3);
    CHECK(run(gte, GteCommand::mvmva) == 0u);
    CHECK(getIr(gte, 1) == 11);
    CHECK(getIr(gte, 2) == 22);
    CHECK(getIr(gte, 3) == 33);

    gte.writeControl(21, 0x100);
    run(gte, GteCommand::mvmva, sf | 2u << 13);
    CHECK(getMac(gte, 1) == 0);
    CHECK(getMac(gte, 2) == 2);
    CHECK(getMac(gte, 3) == 3);

    gte.writeControl(0, 0x7FFF);
    gte.writeControl(5, 0x7FFFFFFF);
    gte.writeControl(6, 0);
    gte.writeControl(7, 0);
    setVertex(gte, 0, 0x7FFF, 0, 0);
    CHECK(run(gte, GteCommand::mvmva, 0) == (gteFlag::mac1Positive | gteFlag::ir1Saturated));
    CHECK(getMac(gte, 1) == 0x3FFEF001);
    CHECK(getIr(gte, 1) == 0x7FFF);
}

TEST_CASE("DPCS moves RGBC halfway to the far color") {
    Gte gte;
    gte.writeData(6, 0x30204080);
    gte.writeData(8, 0x800);
    for (u32 n = 0; n < 3; n++)
        gte.writeControl(21 + n, 0xFF0);
    run(gte, GteCommand::dpcs);
    CHECK(getMac(gte, 1) == 3064);
    CHECK(gte.readData(22) == (0x30u << 24 | 143u << 16 | 159u << 8 | 191u));
}

TEST_CASE("INTPL moves IR toward the far color") {
    Gte gte;
    gte.writeData(8, 0x800);
    setIr(gte, 0x100, 0x200, 0x300);
    run(gte, GteCommand::intpl);
    CHECK(getIr(gte, 1) == 0x80);
    CHECK(gte.readData(22) == (0x18u << 16 | 0x10u << 8 | 0x08u));
}

TEST_CASE("DPCT runs RGB0 through the depth cue three times") {
    Gte gte;
    gte.writeData(6, 0x2C000000);
    gte.writeData(20, 0x00302010);
    gte.writeData(21, 0x00605040);
    gte.writeData(22, 0x00908070);
    run(gte, GteCommand::dpct);
    CHECK(gte.readData(20) == 0x2C302010u);
    CHECK(gte.readData(21) == 0x2C605040u);
    CHECK(gte.readData(22) == 0x2C908070u);
}

TEST_CASE("GPF and GPL scale IR by IR0, GPL onto MAC; colors saturate per channel") {
    Gte gte;
    gte.writeData(8, 0x800);
    setIr(gte, 0x1000, 0x2000, -0x1000);
    CHECK(run(gte, GteCommand::gpf) == (gteFlag::greenSaturated | gteFlag::blueSaturated));
    CHECK(getMac(gte, 1) == 0x800);
    CHECK(gte.readData(22) == (0xFFu << 8 | 0x80u));
    gte.writeData(25, 100);
    setIr(gte, 0x1000, 0, 0);
    run(gte, GteCommand::gpl);
    CHECK(getMac(gte, 1) == 100 + 0x800);
}

TEST_CASE("CC, CDP and DCPL apply RGBC to the color matrix result") {
    for (GteCommand command : {GteCommand::cc, GteCommand::cdp, GteCommand::dcpl}) {
        Gte gte = makeGte();
        gte.writeData(6, 0x05808080);
        setIr(gte, 0x1000, 0x1000, 0x1000);
        run(gte, command);
        CHECK(getMac(gte, 1) == 0x800);
        CHECK(gte.readData(22) == 0x05808080u);
    }
}

TEST_CASE("NCS, NCCS and NCDS light V0; NCT, NCCT and NCDT light V0-V2") {
    for (GteCommand command : {GteCommand::ncs, GteCommand::nccs, GteCommand::ncds}) {
        Gte gte = makeGte();
        gte.writeData(6, 0x07FF8040);
        setVertex(gte, 0, 0x800, 0x400, 0);
        run(gte, command, sf | lm);
        // NCS gives the light color; NCCS and NCDS multiply it by RGBC (IR0 is 0: no depth cue).
        const u32 want = command == GteCommand::ncs ? 0x07004080u : 0x07002020u;
        CHECK(gte.readData(22) == want);
    }
    for (GteCommand command : {GteCommand::nct, GteCommand::ncct, GteCommand::ncdt}) {
        Gte gte = makeGte();
        gte.writeData(6, 0x07FF8040);
        for (u32 v = 0; v < 3; v++)
            setVertex(gte, v, static_cast<s16>(0x400 * v), 0, 0);
        run(gte, command, sf | lm);
        CHECK(gte.readData(20) == 0x07000000u);
        CHECK(gte.readData(22) == (command == GteCommand::nct ? 0x07000080u : 0x07000020u));
    }
}

TEST_CASE("NCS clamps a negative light with lm and saturates the color") {
    Gte gte = makeGte();
    setVertex(gte, 0, -0x800, 0x2000, 0);
    CHECK(run(gte, GteCommand::ncs, sf | lm) == (gteFlag::ir1Saturated | gteFlag::greenSaturated));
    CHECK(getIr(gte, 1) == 0);
    CHECK(gte.readData(22) == 0xFF00u);
}
