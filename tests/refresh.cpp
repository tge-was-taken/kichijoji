#include "display.h"
#include "refresh.h"
#include "vblank.h"
#include <array>
#include <doctest.h>
#include <vector>

using namespace smt;
using namespace std::chrono_literals;

namespace {
using Clock = Display::Clock;

// A 4K 144 Hz HDMI 2.1 TV: base range limits 24-144 Hz without continuous frequency, HF-VSDB VRR 48-240 Hz.
constexpr u8 hdmiTvEdid[] = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x50, 0x6c, 0x53, 0x96, 0x00, 0x00, 0x01, 0x00, 0x14, 0x23, 0x01, 0x03,
    0x80, 0x79, 0x44, 0x78, 0x0a, 0xe9, 0x25, 0xaa, 0x50, 0x44, 0xa4, 0x27, 0x0f, 0x50, 0x54, 0x21, 0x08, 0x00, 0x81, 0x40,
    0xa9, 0x40, 0x81, 0x80, 0x81, 0xc0, 0xa9, 0xc0, 0xa9, 0x80, 0x01, 0x01, 0x01, 0x01, 0x08, 0xe8, 0x00, 0x30, 0xf2, 0x70,
    0x5a, 0x80, 0xb0, 0x58, 0x8a, 0x00, 0xb9, 0xa8, 0x42, 0x00, 0x00, 0x1e, 0x6f, 0xc2, 0x00, 0xa0, 0xa0, 0xa0, 0x55, 0x50,
    0x30, 0x20, 0x35, 0x00, 0x56, 0x50, 0x21, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x42, 0x65, 0x79, 0x6f, 0x6e,
    0x64, 0x20, 0x54, 0x56, 0x0a, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x18, 0x90, 0x1f, 0x8c, 0x3c, 0x00, 0x0a,
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0x3a, 0x02, 0x03, 0x79, 0xf0, 0xe2, 0x78, 0x03, 0x5a, 0x61, 0x60, 0x66, 0x65,
    0x76, 0x5f, 0x5e, 0x5d, 0x3f, 0x10, 0x22, 0x1f, 0x20, 0x05, 0x14, 0x04, 0x15, 0x16, 0x01, 0x02, 0x11, 0x21, 0x12, 0x03,
    0x07, 0x06, 0x38, 0x09, 0x07, 0x07, 0x15, 0x07, 0x50, 0x57, 0x07, 0x01, 0x67, 0x04, 0x07, 0x3d, 0x07, 0xc0, 0x5f, 0x7e,
    0x07, 0x5f, 0x7e, 0x01, 0x35, 0x07, 0x28, 0xe2, 0x00, 0xcb, 0x6e, 0x03, 0x0c, 0x00, 0x10, 0x00, 0xb8, 0x44, 0x25, 0x00,
    0x80, 0x01, 0x02, 0x03, 0x04, 0x6a, 0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x6f, 0x02, 0x30, 0xf0, 0xe3, 0x05, 0xe3, 0x01,
    0xe2, 0x0f, 0x1f, 0xe3, 0x06, 0x0f, 0x01, 0x83, 0x01, 0x00, 0x00, 0xe5, 0x01, 0x8b, 0x84, 0x90, 0x01, 0xeb, 0x01, 0x46,
    0xd0, 0x00, 0x4d, 0x5e, 0x56, 0x86, 0x42, 0x5f, 0x86, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x59};

// A base block with range limits `minimum`-`maximum` Hz in its last descriptor; `continuous` sets continuous frequency.
std::vector<u8> makeBaseEdid(u8 minimum, u8 maximum, bool continuous, u8 offsets = 0) {
    std::vector<u8> edid(128);
    std::copy_n(hdmiTvEdid, 128, edid.begin());
    edid[24] = continuous ? 0x0b : 0x0a;
    edid[108 + 4] = offsets;
    edid[108 + 5] = minimum;
    edid[108 + 6] = maximum;
    edid[126] = 0;
    return edid;
}

// The base block (no continuous frequency) and a CTA-861 extension holding `blocks`.
std::vector<u8> makeCtaEdid(std::initializer_list<u8> blocks) {
    std::vector<u8> edid = makeBaseEdid(24, 144, false);
    edid[126] = 1;
    edid.resize(256);
    edid[128] = 0x02;
    edid[129] = 0x03;
    edid[130] = static_cast<u8>(4 + blocks.size());
    std::copy(blocks.begin(), blocks.end(), edid.begin() + 132);
    return edid;
}

std::chrono::duration<double> getSeconds(Clock::duration duration) {
    return duration;
}
}

TEST_CASE("EDID: the VRR range from the HDMI Forum block before the base range limits") {
    const auto range = parseEdidRange(hdmiTvEdid);
    REQUIRE(range);
    CHECK(*range == RefreshRange{48, 240});
    CHECK(getEdidName(hdmiTvEdid) == "Beyond TV");
    // The HF-SCDB (extended tag 0x79) keeps the layout; VRRmax's high bits sit above VRRmin.
    const auto scdb = parseEdidRange(makeCtaEdid({0xEA, 0x79, 0, 0, 0x01, 0x78, 0x80, 0x6F, 0x02, 0x68, 0x2C}));
    REQUIRE(scdb);
    CHECK(*scdb == RefreshRange{40, 300});
    // VRRmin 0: no VRR, and the range limits without continuous frequency are not a VRR range.
    CHECK_FALSE(parseEdidRange(makeCtaEdid({0x6A, 0xD8, 0x5D, 0xC4, 0x01, 0x78, 0x80, 0x6F, 0x02, 0x00, 0x00})));
    // A block too short for the VRR bytes.
    CHECK_FALSE(parseEdidRange(makeCtaEdid({0x67, 0xD8, 0x5D, 0xC4, 0x01, 0x78, 0x80, 0x6F})));
}

TEST_CASE("EDID: the AMD FreeSync block, and range limits only with continuous frequency") {
    const auto amd = parseEdidRange(makeCtaEdid({0x68, 0x1A, 0x00, 0x00, 0x01, 0x01, 0x30, 0x78, 0x00}));
    REQUIRE(amd);
    CHECK(*amd == RefreshRange{48, 120});
    const auto monitor = parseEdidRange(makeBaseEdid(40, 165, true));
    REQUIRE(monitor);
    CHECK(*monitor == RefreshRange{40, 165});
    // EDID 1.4 offsets add 255 to the maximum.
    CHECK(*parseEdidRange(makeBaseEdid(48, 5, true, 0x02)) == RefreshRange{48, 260});
    CHECK_FALSE(parseEdidRange(makeBaseEdid(56, 76, false)));
    std::vector<u8> broken = makeBaseEdid(40, 165, true);
    broken[0] = 1;
    CHECK_FALSE(parseEdidRange(broken));
    CHECK_FALSE(parseEdidRange(std::span<const u8>(hdmiTvEdid, 100)));
    // An extension count past the data read.
    broken = makeBaseEdid(40, 165, true);
    broken[126] = 3;
    CHECK(*parseEdidRange(broken) == RefreshRange{40, 165});
}

TEST_CASE("present repeats: the smallest count that reaches the VRR minimum") {
    const RefreshRange tv{48, 144};
    CHECK(countPresentRepeats(30, tv) == 2);
    CHECK(countPresentRepeats(20, tv) == 3);
    CHECK(countPresentRepeats(15, tv) == 4);
    CHECK(countPresentRepeats(24, tv) == 2);
    CHECK(countPresentRepeats(47.9, tv) == 2);
    CHECK(countPresentRepeats(48, tv) == 1);
    CHECK(countPresentRepeats(144, tv) == 1);
    CHECK(countPresentRepeats(1, tv) == maxPresentRepeats);
    CHECK(countPresentRepeats(30, {}) == 1);
}

TEST_CASE("caps with V-Sync: whole refreshes per image, the nearest") {
    CHECK(isEvenCap(48, 144));
    CHECK(isEvenCap(72, 144));
    CHECK(isEvenCap(144, 144));
    CHECK(isEvenCap(0, 144));
    CHECK_FALSE(isEvenCap(50, 144));
    CHECK_FALSE(isEvenCap(30, 144));
    CHECK_FALSE(isEvenCap(240, 144));
    CHECK(isEvenCap(30, 59.94));
    CHECK(isEvenCap(60, 59.94));
    CHECK(isEvenCap(40, 120));
    CHECK(countCapRefreshes(50, 144) == 3);
    CHECK(getVsyncCapRate(50, 144) == doctest::Approx(48));
    CHECK(getVsyncCapRate(30, 144) == doctest::Approx(28.8));
    CHECK(getVsyncCapRate(40, 144) == doctest::Approx(36));
    CHECK(getVsyncCapRate(360, 144) == doctest::Approx(144));
    CHECK(getVsyncCapRate(0, 144) == 0);
}

TEST_CASE("slots under the VRR minimum: each image presented again evenly between slots") {
    Display display;
    display.refreshRate = 144;
    display.fpsCap = 30;
    display.vsync = false;
    display.vrrMinimum = 48;
    Screen frame{reinterpret_cast<SDL_GPUTexture *>(1), 1, 1};
    const Clock::time_point start = Clock::time_point(1s);
    display.setScreen(frame, start);
    Screen out;
    REQUIRE(display.takeSlot(start));
    REQUIRE(display.takeScreen(out, start));
    const Clock::duration slot = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 30.0));
    REQUIRE(display.getNextDue(true));
    CHECK(getSeconds(*display.getNextDue(true) - start).count() == doctest::Approx(1 / 60.0).epsilon(0.001));
    CHECK_FALSE(display.takeRepeat(start + slot / 2 - 1us));
    CHECK(display.takeRepeat(start + slot / 2));
    CHECK_FALSE(display.takeRepeat(start + slot / 2));
    // The slot, not a second repeat, comes next.
    CHECK(*display.getNextDue(true) == start + slot);
    CHECK_FALSE(display.takeRepeat(start + slot));
    CHECK(display.takeSlot(start + slot));
    CHECK(display.takeRepeat(start + slot + slot / 2));
    // With V-Sync, or at the minimum, none.
    display.vsync = true;
    REQUIRE(display.takeSlot(start + slot * 2));
    CHECK_FALSE(display.takeRepeat(start + slot * 2 + slot / 2));
    display.vsync = false;
    display.fpsCap = 48;
    REQUIRE(display.takeSlot(start + slot * 3));
    CHECK(*display.getNextDue(true) == display.nextSlot);
}

TEST_CASE("frames without slots under the VRR minimum: repeated evenly until the next frame") {
    Display display;
    display.refreshRate = 144;
    display.vsync = false;
    display.vrrMinimum = 48;
    // 20 fps: three vblanks a frame, each shown three times.
    const Clock::duration framePeriod = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(3 / vblankRate));
    display.period = framePeriod;
    CHECK(display.countRepeats(framePeriod) == 3);
    Screen frame{reinterpret_cast<SDL_GPUTexture *>(1), 1, 1}, out;
    const Clock::time_point start = Clock::time_point(1s);
    display.setScreen(frame, start);
    REQUIRE(display.takeScreen(out, display.next.due));
    const Clock::time_point due = display.shown.due;
    display.startRepeats(due);
    std::vector<Clock::time_point> repeats;
    for (Clock::time_point now = due; now < due + framePeriod * 2; now += 100us)
        if (display.takeRepeat(now))
            repeats.push_back(now);
    // Two between this frame and the next, and on while no frame comes.
    REQUIRE(repeats.size() == 5);
    for (std::size_t i = 0; i < repeats.size(); ++i)
        CHECK(getSeconds(repeats[i] - due).count() == doctest::Approx((i + 1) / vblankRate).epsilon(0.01));
    // 60 fps is in range: no repeats.
    display.period = framePeriod / 3;
    display.startRepeats(due + framePeriod * 2);
    CHECK_FALSE(display.takeRepeat(due + framePeriod * 4));
}
