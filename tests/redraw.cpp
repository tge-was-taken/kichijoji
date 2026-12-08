#include "gte.h"
#include "redraw.h"
#include <array>
#include <cmath>
#include <doctest.h>
#include <numbers>
#include <vector>

using namespace smt;

namespace {
constexpr u32 sf = 1u << 19;
constexpr u16 viewDistance = 300;
constexpr s32 centreX = 160, centreY = 120;

/// A view turned `degrees` about Y with translation `t`, its rotation in the GTE's 4.12 fixed point.
struct View {
    std::array<s16, 9> rotation{};
    std::array<s32, 3> translation{};
};

View getView(double degrees, std::array<s32, 3> translation) {
    const double angle = degrees * std::numbers::pi / 180;
    const s16 c = static_cast<s16>(std::lround(std::cos(angle) * 4096)), s = static_cast<s16>(std::lround(std::sin(angle) * 4096));
    return {{c, 0, s, 0, 4096, 0, static_cast<s16>(-s), 0, c}, translation};
}

FrameView getFrameView(const View &view) {
    FrameView out;
    for (u32 i = 0; i < 9; ++i)
        out.rotation[i] = view.rotation[i] / 4096.0f;
    for (u32 i = 0; i < 3; ++i)
        out.translation[i] = static_cast<float>(view.translation[i]);
    out.distance = viewDistance;
    out.centreX = centreX;
    out.centreY = centreY;
    out.valid = true;
    return out;
}

Gte makeGte(const View &view) {
    Gte gte;
    const auto &r = view.rotation;
    const auto pack = [](s16 low, s16 high) { return static_cast<u16>(low) | static_cast<u32>(static_cast<u16>(high)) << 16; };
    gte.writeControl(0, pack(r[0], r[1]));
    gte.writeControl(1, pack(r[2], r[3]));
    gte.writeControl(2, pack(r[4], r[5]));
    gte.writeControl(3, pack(r[6], r[7]));
    gte.writeControl(4, static_cast<u16>(r[8]));
    for (u32 i = 0; i < 3; ++i)
        gte.writeControl(5 + i, static_cast<u32>(view.translation[i]));
    gte.writeControl(24, static_cast<u32>(centreX << 16));
    gte.writeControl(25, static_cast<u32>(centreY << 16));
    gte.writeControl(26, viewDistance);
    return gte;
}

/// RTPS of vertex `v` under `view`: the SXY word in `word` and the camera space point the redraw keeps.
/// @return whether RTPS set no error
bool project(const View &view, std::array<s16, 3> v, u32 &word, ScreenPoint &point) {
    Gte gte = makeGte(view);
    gte.writeData(0, static_cast<u16>(v[0]) | static_cast<u32>(static_cast<u16>(v[1])) << 16);
    gte.writeData(1, static_cast<u16>(v[2]));
    gte.execute(sf | static_cast<u32>(GteCommand::rtps));
    word = gte.readData(14);
    double camera[3];
    for (u32 n = 0; n < 3; ++n) {
        const s64 sum = (s64{view.translation[n]} << 12) + s64{view.rotation[3 * n]} * v[0] +
                        s64{view.rotation[3 * n + 1]} * v[1] + s64{view.rotation[3 * n + 2]} * v[2];
        camera[n] = static_cast<double>(sum) / 4096.0;
    }
    point = {word, 0, 0, static_cast<float>(camera[0]), static_cast<float>(camera[1]), static_cast<float>(camera[2])};
    return !(gte.readControl(31) & gteFlag::error);
}

/// Vertices spread over the view, from a fixed LCG.
std::vector<std::array<s16, 3>> getVertices(u32 count) {
    std::vector<std::array<s16, 3>> out;
    u32 seed = 12345;
    const auto next = [&](s32 range) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<s16>(static_cast<s32>(seed >> 8 & 0xFFFF) % (2 * range + 1) - range);
    };
    for (u32 i = 0; i < count; ++i)
        out.push_back({next(1500), next(800), next(1500)});
    return out;
}
}

TEST_CASE("an image between frames puts a point where RTPS put it at the frame through a turn") {
    const View from = getView(20, {30, -40, 2000}), to = getView(35, {30, -40, 2000});
    u32 checked = 0;
    for (const auto &v : getVertices(4000)) {
        u32 word = 0, moved = 0;
        ScreenPoint point;
        if (!project(to, v, word, point))
            continue;
        ++checked;
        REQUIRE(getMovedWord(getFrameView(from), getFrameView(to), 1.0f, point, moved));
        CHECK(moved == word);
    }
    CHECK(checked > 1000);
}

TEST_CASE("an image between frames of a step rounds each point as RTPS does for the camera there") {
    const View from = getView(0, {100, 0, 1000}), to = getView(0, {-28, 0, 1256});
    for (const auto &[t, between] : {std::pair{0.25f, getView(0, {68, 0, 1064})}, {0.5f, getView(0, {36, 0, 1128})}}) {
        u32 checked = 0;
        for (const auto &v : getVertices(4000)) {
            u32 word = 0, frameWord = 0, moved = 0;
            ScreenPoint point, ignored;
            if (!project(between, v, word, ignored) || !project(to, v, frameWord, point))
                continue;
            ++checked;
            REQUIRE(getMovedWord(getFrameView(from), getFrameView(to), t, point, moved));
            CHECK(moved == word);
        }
        CHECK(checked > 1000);
    }
}

TEST_CASE("getRtpsWord gives RTPS's SXY2 for the camera space point") {
    const View view = getView(35, {30, -40, 2000});
    for (const auto &v : getVertices(4000)) {
        u32 word = 0;
        ScreenPoint point;
        if (project(view, v, word, point))
            CHECK(getRtpsWord(point.cameraX, point.cameraY, point.cameraZ, viewDistance, centreX << 16, centreY << 16) == word);
    }
}
