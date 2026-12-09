// Kept frames for frame interpolation and widescreen: what each draw was, its move since the frame before, and its
// vertices again at a time between two frames.
#include "game.h"
#include "gte.h"
#include "redraw.h"
#include <algorithm>
#include <cmath>
#include <map>

namespace smt {
namespace {
// Vertex words of one command, at most this many (longer poly-lines are drawn as they are).
constexpr u32 maxVertexWords = 32;
// A 2D draw's own move counts when it is at most this far; past it the draw is another one in the same place.
constexpr s32 maxMove = 32;
// A 2D draw that stood still the frame before and moves further than this jumps (a menu cursor, a list scroll).
constexpr s32 maxStartMove = 4;
// Camera moves past these between two frames are cuts, not motion.
constexpr float maxCameraDistance = 1500.0f;
constexpr float minCameraHalfCos = 0.64f;  // cos(50 degrees): a turn of 100 degrees
// Polygons are clipped at this distance from the camera plane after the move.
constexpr float nearPlane = 1.0f;
// A moved 3D polygon reaching further than this from the view's centre is clipped there: half the GPU's largest
// polygon (1023 x 511), so each piece is one the GPU draws. The widest view (21:9: 280 across, the 3D's rows within
// 70 above and 170 below the centre) is inside it.
constexpr float guardX = 511, guardY = 255;

s32 extendCoord(u32 value) { return static_cast<s32>(value << 21) >> 21; }
u32 packPoint(s32 x, s32 y) { return (static_cast<u32>(x) & 0xFFFF) | static_cast<u32>(y) << 16; }

struct VertexWords {
    std::array<u32, maxVertexWords> index{};
    u32 count = 0;
    bool complete = true;
};

// The indices of a draw command's vertex words.
VertexWords getVertexWords(std::span<const u32> words) {
    VertexWords out;
    const u32 code = words[0] >> 24;
    const auto add = [&](u32 index) {
        if (out.count < maxVertexWords)
            out.index[out.count++] = index;
        else
            out.complete = false;
    };
    if (code >= 0x20 && code < 0x40) {
        const bool gouraud = code & 0x10, textured = code & 0x04;
        for (u32 i = 0, index = 1; i < (code & 0x08 ? 4u : 3u); ++i) {
            index += gouraud && i > 0;
            add(index);
            index += 1 + textured;
        }
    } else if (code >= 0x40 && code < 0x60) {
        const bool gouraud = code & 0x10, poly = code & 0x08;
        add(1);
        for (u32 index = 2; index < words.size(); ++index) {
            if (poly && (words[index] & 0xF000F000) == 0x50005000)
                break;
            if (gouraud)
                ++index;
            if (index >= words.size())
                break;
            add(index);
            if (!poly)
                break;
        }
    } else if (code >= 0x60 && code < 0x80)
        add(1);
    return out;
}

// The UV and CLUT word and the page of the first vertex, 0 when untextured.
u32 getTexture(std::span<const u32> words, const DrawState &state) {
    const u32 code = words[0] >> 24;
    if (code >= 0x20 && code < 0x40 && (code & 0x04) && words.size() > 4)
        return (words[2] * 31 + (words[4] >> 16 & 0x1FF)) | 1;
    if (code >= 0x60 && code < 0x80 && (code & 0x04) && words.size() > 2)
        return (words[2] * 31 + (state.mode & 0x1FF)) | 1;
    return 0;
}

u64 getDrawKey(const KeptDraw &draw) {
    return static_cast<u64>(draw.list & 0xFF) << 56 | static_cast<u64>(draw.slot & 0xFFFFFF) << 32 |
           static_cast<u64>(draw.order & 0xFFFFFF) << 8 | (draw.code & 0xFF);
}

// A hash of the draw's OT entry, command, texture and first vertex at x,y; a collision only keeps a draw in place.
u64 getPlaceKey(const KeptDraw &draw, s32 x, s32 y) {
    u64 key = getDrawKey(draw) & ~(static_cast<u64>(0xFFFFFF) << 8);
    for (const u64 value : {static_cast<u64>(draw.texture), static_cast<u64>(static_cast<u32>(x)),
             static_cast<u64>(static_cast<u32>(y))}) {
        key ^= value + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2);
        key *= 0xBF58476D1CE4E5B9ull;
    }
    return key;
}

u64 getGroupKey(const KeptDraw &draw) { return static_cast<u64>(draw.list) << 32 | draw.slot; }

// A HUD panel with `bounds` moves `margin` away from `centre`, or stays when across it.
s32 getPanelShift(const VramRect &bounds, s32 centre, s32 margin) {
    return bounds.x + bounds.w <= centre ? -margin : bounds.x >= centre ? margin : 0;
}

bool contains(const VramRect &outer, const VramRect &inner) {
    return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
}

struct Vec3 {
    double x = 0, y = 0, z = 0;
};
struct Quat {
    float w = 1, x = 0, y = 0, z = 0;
};

Vec3 multiply(const std::array<float, 9> &m, Vec3 v) {
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[3] * v.x + m[4] * v.y + m[5] * v.z,
        m[6] * v.x + m[7] * v.y + m[8] * v.z};
}
Vec3 multiplyTransposed(const std::array<float, 9> &m, Vec3 v) {
    return {m[0] * v.x + m[3] * v.y + m[6] * v.z, m[1] * v.x + m[4] * v.y + m[7] * v.z,
        m[2] * v.x + m[5] * v.y + m[8] * v.z};
}

Quat getQuat(const std::array<float, 9> &m) {
    Quat q;
    const float trace = m[0] + m[4] + m[8];
    if (trace > 0) {
        const float s = std::sqrt(trace + 1.0f) * 2;
        q = {s / 4, (m[7] - m[5]) / s, (m[2] - m[6]) / s, (m[3] - m[1]) / s};
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const float s = std::sqrt(1.0f + m[0] - m[4] - m[8]) * 2;
        q = {(m[7] - m[5]) / s, s / 4, (m[1] + m[3]) / s, (m[2] + m[6]) / s};
    } else if (m[4] > m[8]) {
        const float s = std::sqrt(1.0f + m[4] - m[0] - m[8]) * 2;
        q = {(m[2] - m[6]) / s, (m[1] + m[3]) / s, s / 4, (m[5] + m[7]) / s};
    } else {
        const float s = std::sqrt(1.0f + m[8] - m[0] - m[4]) * 2;
        q = {(m[3] - m[1]) / s, (m[2] + m[6]) / s, (m[5] + m[7]) / s, s / 4};
    }
    const float length = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return {q.w / length, q.x / length, q.y / length, q.z / length};
}

std::array<float, 9> getMatrix(Quat q) {
    const float w = q.w, x = q.x, y = q.y, z = q.z;
    return {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),  //
        2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),      //
        2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)};
}

Quat slerp(Quat a, Quat b, float t) {
    float dot = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
    if (dot < 0) {
        b = {-b.w, -b.x, -b.y, -b.z};
        dot = -dot;
    }
    float wa = 1 - t, wb = t;
    if (dot < 0.9995f) {
        const float angle = std::acos(dot), sine = std::sin(angle);
        wa = std::sin((1 - t) * angle) / sine;
        wb = std::sin(t * angle) / sine;
    }
    Quat q{wa * a.w + wb * b.w, wa * a.x + wb * b.x, wa * a.y + wb * b.y, wa * a.z + wb * b.z};
    const float length = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return {q.w / length, q.x / length, q.y / length, q.z / length};
}

// The camera between two views: rotation and position slerped and lerped, as a rotation and the camera's position.
struct Camera {
    std::array<float, 9> rotation{};
    Vec3 position;
};

Vec3 getPosition(const FrameView &view) {
    const Vec3 t{view.translation[0], view.translation[1], view.translation[2]};
    const Vec3 p = multiplyTransposed(view.rotation, t);
    return {-p.x, -p.y, -p.z};
}

// @return whether the camera moved between the views without a cut, with the camera at `t` in `out`
bool getCamera(const FrameView &from, const FrameView &to, float t, Camera &out) {
    if (!from.valid || !to.valid || from.distance != to.distance)
        return false;
    const Quat a = getQuat(from.rotation), b = getQuat(to.rotation);
    const Vec3 pa = getPosition(from), pb = getPosition(to);
    const float dx = pb.x - pa.x, dy = pb.y - pa.y, dz = pb.z - pa.z;
    if (std::sqrt(dx * dx + dy * dy + dz * dz) > maxCameraDistance ||
        std::abs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z) < minCameraHalfCos)
        return false;
    out.rotation = getMatrix(slerp(a, b, t));
    out.position = {pa.x + dx * t, pa.y + dy * t, pa.z + dz * t};
    return true;
}

// The SXY word RTPS gives camera space point `p` with the view's H and screen offset.
u32 getPointWord(Vec3 p, const FrameView &view) {
    return getRtpsWord(p.x, p.y, p.z, static_cast<u16>(view.distance), static_cast<s32>(std::lround(view.centreX * 65536.0f)),
        static_cast<s32>(std::lround(view.centreY * 65536.0f)));
}

// Camera space point `c` of `view` seen from `camera`: its move from `frameCamera` (the view as a rotation, at t 1)
// added to it, so at the frame it is the GTE's own point although the game's rotation is not quite orthonormal.
Vec3 getMovedPoint(Vec3 c, const FrameView &view, const Camera &camera, const Camera &frameCamera) {
    const Vec3 world = multiplyTransposed(view.rotation,
        {c.x - view.translation[0], c.y - view.translation[1], c.z - view.translation[2]});
    const Vec3 to = multiply(camera.rotation,
        {world.x - camera.position.x, world.y - camera.position.y, world.z - camera.position.z});
    const Vec3 from = multiply(frameCamera.rotation,
        {world.x - frameCamera.position.x, world.y - frameCamera.position.y, world.z - frameCamera.position.z});
    return {c.x + (to.x - from.x), c.y + (to.y - from.y), c.z + (to.z - from.z)};
}

// The rows a screen effect or a picture over the 2D map covers at least.
constexpr s32 minScreenHeight = 100;
// The view frame's width around the 4:3 picture (patch.c VIEW_FRAME_WIDTH).
constexpr s32 frameArtWidth = 16;

// A fill's 15-bit color as a GP0 24-bit one.
u32 getFillColor(u16 color) {
    return (color & 0x1F) << 3 | (color >> 5 & 0x1F) << 11 | (color >> 10 & 0x1F) << 19;
}

// A 2D draw over most of the 4:3 picture's height: untextured across it, edge to edge or inside the frame art (a
// fade, flash or tint), or semi-transparent from one of its edges (an overlay, as the dream's haze in two halves).
bool isScreenEffect(const KeptDraw &draw, const VramRect &bounds, const KeptFrame &frame) {
    constexpr s32 minOverlayWidth = 120;
    const bool polygon = draw.code >= 0x20 && draw.code < 0x40;
    const bool rectangle = draw.code >= 0x60 && draw.code < 0x80 && !(draw.code & 0x18);
    if (!(polygon || rectangle) || bounds.h < minScreenHeight)
        return false;
    const s32 left = frame.area.x + frame.frameInset, right = frame.area.x + frame.area.w - frame.frameInset;
    const bool fromLeft = bounds.x <= left, toRight = bounds.x + bounds.w >= right;
    if (!(draw.code & 0x04))
        return fromLeft && toRight;
    return (draw.code & 0x02) && bounds.w >= minOverlayWidth && (fromLeft || toRight);
}

bool sameView(const FrameView &a, const FrameView &b) {
    return a.valid == b.valid && a.rotation == b.rotation && a.translation == b.translation && a.distance == b.distance;
}

// A 3D polygon's corner at the camera between frames: camera space, colour and texture coordinates.
struct ClipPoint {
    Vec3 position;
    float r = 0, g = 0, b = 0, u = 0, v = 0;
};
constexpr u32 maxClipPoints = 4 + 5;
using ClipPolygon = std::array<ClipPoint, maxClipPoints>;

// Sutherland-Hodgman against `inside(position) >= 0`, attributes interpolated along the cut edges.
template <typename Inside>
u32 clipPolygon(const ClipPolygon &in, u32 count, ClipPolygon &out, Inside inside) {
    u32 n = 0;
    for (u32 i = 0; i < count; ++i) {
        const ClipPoint &a = in[i], &b = in[(i + 1) % count];
        const float da = inside(a.position), db = inside(b.position);
        if (da >= 0)
            out[n++] = a;
        if ((da >= 0) != (db >= 0)) {
            const float t = da / (da - db);
            const auto mix = [t](float p, float q) { return p + (q - p) * t; };
            out[n++] = {{mix(a.position.x, b.position.x), mix(a.position.y, b.position.y),
                            mix(a.position.z, b.position.z)},
                mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.u, b.u), mix(a.v, b.v)};
        }
    }
    return n;
}

u32 getByte(float value) { return static_cast<u32>(std::clamp(std::lround(value), 0l, 255l)); }

// The words of a polygon command with code byte `code`.
u32 getPolygonWords(u32 code) {
    const u32 points = code & 0x08 ? 4 : 3;
    return 1 + points + (code & 0x04 ? points : 0) + (code & 0x10 ? points - 1 : 0);
}
}  // namespace

bool getMovedWord(const FrameView &from, const FrameView &to, float t, const ScreenPoint &point, u32 &word) {
    Camera camera, frameCamera;
    if (!getCamera(from, to, t, camera) || !getCamera(from, to, 1.0f, frameCamera))
        return false;
    word = getPointWord(getMovedPoint({point.cameraX, point.cameraY, point.cameraZ}, to, camera, frameCamera), to);
    return true;
}

void Redraw::startFrame(const VramRect &area, u16 color, u32 entry) {
    KeptFrame &frame = frames[++serial % frameCount];
    frame.area = area;
    frame.clean = true;
    frame.view = {};
    frame.draws.clear();
    frame.words.clear();
    frame.lists = 0;
    frame.serial = serial;
    frame.paired = 0;
    frame.wide = false;
    panelShifts.clear();
    for (const WidePanel &panel : map.panels)
        if (panel.placed)
            panelShifts.emplace_back(panel.start, getPanelShift(panel.bounds, area.x + static_cast<s32>(screenWidth / 2), map.hudMargin));
    map = std::move(nextMap);
    nextMap = {};
    frame.frameArt = 0;
    frame.bottom3d = -1;
    frame.map2d = false;
    frame.frameInset = map.margin ? map.frameInset : 0;
    frame.coveredLeft.reset();
    frame.coveredRight.reset();
    frame.covered = false;
    listStart = slot = 0;
    slotOrder = 0;
    KeptDraw fill;
    fill.fill = true;
    fill.rect = area;
    fill.color = color;
    fill.entry = entry;
    frame.draws.push_back(fill);
}

void Redraw::spoil(const VramRect &rect) {
    if (KeptFrame *frame = getCurrent(); frame && intersects(frame->area, rect))
        frame->clean = false;
}

VramRect Redraw::addCopy(const VramRect &source, const VramRect &dest) {
    dropCopies(dest);
    const KeptFrame *frame = getCurrent();
    if (!wideMargin || !frame || !frame->clean || frame->area.w != static_cast<s32>(screenWidth) ||
        frame->area.h < static_cast<s32>(screenHeight) || !contains(frame->area, source))
        return {};
    // Where it reaches the frame art, it takes the wide picture out to the frame art's wide place.
    const s32 left = source.x - frame->area.x, right = left + source.w;
    const s32 wideLeft = left <= frameArtWidth ? left + wideMargin - map.hudMargin : left + wideMargin;
    const s32 wideRight =
        right >= frame->area.w - frameArtWidth ? right + wideMargin + map.hudMargin : right + wideMargin;
    ScreenCopy copy;
    copy.dest = dest;
    copy.wide = {wideLeft, source.y - frame->area.y, wideRight - wideLeft, source.h};
    copy.toWideX = left + wideMargin - dest.x;
    copy.toWideY = source.y - frame->area.y - dest.y;
    copy.frame = frame->serial;
    std::erase_if(copies, [&](const ScreenCopy &other) { return intersects(other.wide, copy.wide); });
    copies.push_back(copy);
    return copy.wide;
}

void Redraw::dropCopies(const VramRect &rect) {
    std::erase_if(copies, [&](const ScreenCopy &copy) { return intersects(copy.dest, rect); });
}

void Redraw::findCopy(KeptDraw &draw, std::span<const u32> words) const {
    const bool texturedQuad = draw.code >= 0x20 && draw.code < 0x40 && (draw.code & 0x0C) == 0x0C;
    if (copies.empty() || !texturedQuad)
        return;
    const VertexWords vertexWords = getVertexWords(words);
    const u32 page = words[vertexWords.index[1] + 1] >> 16;
    if ((page >> 7 & 3) != 2)
        return;
    s32 uMin = 0xFF, vMin = 0xFF, uMax = 0, vMax = 0;
    for (u32 k = 0; k < vertexWords.count; ++k) {
        const u32 uv = words[vertexWords.index[k] + 1];
        uMin = std::min<s32>(uMin, uv & 0xFF);
        uMax = std::max<s32>(uMax, uv & 0xFF);
        vMin = std::min<s32>(vMin, uv >> 8 & 0xFF);
        vMax = std::max<s32>(vMax, uv >> 8 & 0xFF);
    }
    const s32 baseX = static_cast<s32>(page & 0xF) * 64, baseY = static_cast<s32>(page >> 4 & 1) * 256;
    const VramRect sampled{baseX + uMin, baseY + vMin, uMax - uMin + 1, vMax - vMin + 1};
    for (const ScreenCopy &copy : copies)
        if (contains(copy.dest, sampled)) {
            draw.copied = true;
            draw.copyX = baseX + copy.toWideX;
            draw.copyY = baseY + copy.toWideY;
            draw.copyWide = copy.wide;
            draw.copyFrame = copy.frame;
            return;
        }
}

void Redraw::keepFill(const VramRect &rect, u16 color, u32 entry) {
    KeptFrame *frame = getCurrent();
    if (!frame || !frame->clean)
        return;
    if (!contains(frame->area, rect)) {
        spoil(rect);
        return;
    }
    KeptDraw fill;
    fill.fill = true;
    fill.rect = rect;
    fill.color = color;
    fill.entry = entry;
    fill.list = frame->lists;
    frame->draws.push_back(fill);
}

void Redraw::keepDraw(const DrawState &before, std::span<const u32> words, const Command &command,
    const ScreenTable *table, u32 entry) {
    dropCopies(command.bounds);
    KeptFrame *frame = getCurrent();
    if (!frame || !frame->clean)
        return;
    if (!contains(frame->area, command.key.area)) {
        if (intersects(frame->area, command.bounds))
            frame->clean = false;
        return;
    }
    KeptDraw &draw = addDraw(*frame, before, words, entry);
    draw.blend = command.key.blend;
    draw.texelBlend = command.key.texelBlend;
    const GameAddr address = getGameAddress(words.data());
    draw.wide = std::ranges::any_of(map.ranges, [&](const auto &range) {
        return address >= range.first && address < range.second;
    });
    if (table && draw.code >= 0x20 && draw.code < 0x40) {
        const VertexWords vertexWords = getVertexWords(words);
        u32 found = 0;
        for (u32 i = 0; i < vertexWords.count; ++i) {
            const u32 index = vertexWords.index[i];
            if (const ScreenPoint *point = table->find(getGameAddress(&words[index]), words[index])) {
                draw.points[i] = *point;
                draw.pointMask |= 1 << i;
                ++found;
            }
        }
        draw.is3d = found == vertexWords.count && found > 0;
    }
    const auto inside = [&](const auto &range) { return address >= range.first && address < range.second; };
    if (wideMargin && !draw.is3d)
        findCopy(draw, words);
    bool addFrameCopy = false;
    if (draw.is3d && !frame->frameArt)
        frame->bottom3d = std::max(frame->bottom3d, before.bottom - frame->area.y);
    if (draw.wide && !frame->frameArt)
        frame->map2d = true;
    if (map.margin && !draw.is3d && std::ranges::any_of(map.frameRanges, inside)) {
        if (!frame->frameArt)
            frame->frameArt = static_cast<u32>(frame->draws.size() - 1);
        draw.wide = true;
        addFrameCopy = spreadDraw(*frame, draw, map.hudMargin);
    } else if (map.margin && !draw.is3d && std::ranges::any_of(map.spreadRanges, inside)) {
        spreadDraw(*frame, draw, map.margin);
        draw.wide = true;
    } else if (map.margin && !draw.is3d && !draw.wide && placePanelDraw(*frame, draw, address, command.bounds)) {
        draw.wide = true;
    } else if (wideMargin && !draw.is3d && !draw.wide && !draw.copied && isScreenEffect(draw, command.bounds, *frame)) {
        widenDraw(*frame, draw);
        draw.wide = true;
        draw.effect = true;
    } else if (frame->frameInset && !frame->frameArt && !draw.is3d && !draw.wide) {
        // Hidden under the 4:3 frame art before it moved out, as the battle's panels sliding off.
        draw.state.left = std::max(draw.state.left, frame->area.x + frame->frameInset);
        draw.state.right = std::min(draw.state.right, frame->area.x + frame->area.w - frame->frameInset - 1);
    }
    if (wideMargin && !draw.is3d && !draw.wide && (frame->bottom3d >= 0 || frame->map2d) && !frame->covered)
        addCover(*frame, draw, command.bounds);
    if (addFrameCopy)
        addDraw(*frame, before, words, entry).frameCopy = true;
    for (const auto &[anchor, extra] : map.draws)
        if (address == anchor + 4)
            keepWideDraws(*frame, before, extra, entry);
}

void Redraw::widenDraw(KeptFrame &frame, KeptDraw &draw) {
    // Stretched about the centre so the 3D view's edges, inside the frame art, land on the wide view's.
    const s32 half = static_cast<s32>(screenWidth / 2) - frame.frameInset;
    const s32 centre = static_cast<s32>(screenWidth / 2) + frame.area.x - draw.state.offsetX;
    const auto stretch = [&](s32 x) { return centre + (x - centre) * (half + wideMargin) / half; };
    const std::span<u32> words(frame.words.data() + draw.firstWord, draw.wordCount);
    if (draw.code >= 0x60) {
        const s32 left = extendCoord(words[1]), right = left + static_cast<s32>(words[2] & 0xFFFF);
        words[1] = packPoint(stretch(left), extendCoord(words[1] >> 16));
        words[2] = packPoint(stretch(right) - stretch(left), words[2] >> 16);
    } else {
        const VertexWords vertexWords = getVertexWords(words);
        for (u32 k = 0; k < vertexWords.count; ++k) {
            u32 &word = words[vertexWords.index[k]];
            word = packPoint(stretch(extendCoord(word)), extendCoord(word >> 16));
        }
    }
    draw.x = stretch(draw.x + frame.area.x - draw.state.offsetX) + draw.state.offsetX - frame.area.x;
}

void Redraw::addCover(KeptFrame &frame, const KeptDraw &draw, const VramRect &bounds) {
    const bool quad = draw.code >= 0x20 && draw.code < 0x40 && (draw.code & 0x08);
    const bool rectangle = draw.code >= 0x60 && draw.code < 0x80;
    if (!(quad || rectangle) || (draw.code & 0x02))
        return;
    const s32 left = frame.area.x + frame.frameInset, right = frame.area.x + frame.area.w - 1 - frame.frameInset;
    const s32 top = std::max(bounds.y - frame.area.y, 0), bottom = std::min(bounds.y + bounds.h - frame.area.y, frame.area.h);
    for (s32 row = top; row < bottom; ++row) {
        if (bounds.x <= left && left < bounds.x + bounds.w)
            frame.coveredLeft.set(static_cast<u32>(row));
        if (bounds.x <= right && right < bounds.x + bounds.w)
            frame.coveredRight.set(static_cast<u32>(row));
    }
    // Over a 2D map the picture covers most of the 4:3 picture's height from its top.
    const s32 lastRow = frame.bottom3d >= 0 ? frame.bottom3d : frame.frameInset + minScreenHeight - 1;
    for (s32 row = frame.frameInset; row <= lastRow; ++row)
        if (!frame.coveredLeft[static_cast<u32>(row)] || !frame.coveredRight[static_cast<u32>(row)])
            return;
    frame.covered = true;
    const auto [entry, list] = std::pair{draw.entry, draw.list};
    // The bars also take the columns the 4:3 frame art held, which the wide frame art has left.
    const s32 barWidth = wideMargin + frame.frameInset;
    for (const s32 x : {frame.area.x - wideMargin, frame.area.x + frame.area.w - frame.frameInset}) {
        KeptDraw &bar = frame.draws.emplace_back();
        bar.fill = true;
        bar.rect = {x, frame.area.y, barWidth, frame.area.h};
        bar.entry = entry;
        bar.list = list;
    }
}

bool Redraw::spreadDraw(KeptFrame &frame, KeptDraw &draw, s32 margin) {
    const std::span<u32> words(frame.words.data() + draw.firstWord, draw.wordCount);
    const VertexWords vertexWords = getVertexWords(words);
    const s32 centre = static_cast<s32>(screenWidth / 2) + frame.area.x - draw.state.offsetX;
    u32 left = 0, right = 0;
    for (u32 k = 0; k < vertexWords.count; ++k) {
        u32 &word = words[vertexWords.index[k]];
        const s32 x = extendCoord(word);
        left += x < centre;
        right += x > centre;
        word = packPoint(x < centre ? x - margin : x > centre ? x + margin : x, extendCoord(word >> 16));
    }
    if (vertexWords.count)
        draw.x = extendCoord(words[vertexWords.index[0]]) + draw.state.offsetX - frame.area.x;
    return vertexWords.count && (left == vertexWords.count || right == vertexWords.count);
}

void Redraw::shiftDraw(KeptFrame &frame, KeptDraw &draw, s32 dx) {
    const std::span<u32> words(frame.words.data() + draw.firstWord, draw.wordCount);
    const VertexWords vertexWords = getVertexWords(words);
    for (u32 k = 0; k < vertexWords.count; ++k) {
        u32 &word = words[vertexWords.index[k]];
        word = packPoint(extendCoord(word) + dx, extendCoord(word >> 16));
    }
    draw.x += dx;
}

bool Redraw::placePanelDraw(KeptFrame &frame, KeptDraw &draw, GameAddr address, const VramRect &bounds) {
    const s32 centre = frame.area.x + static_cast<s32>(screenWidth / 2);
    WidePanel *panel = nullptr;
    for (WidePanel &candidate : map.panels)
        if (address >= candidate.start && address < candidate.end)
            panel = &candidate;
    if (panel) {
        if (!panel->placed) {
            panel->placed = true;
            const auto before = std::ranges::find(panelShifts, panel->start, &std::pair<GameAddr, s32>::first);
            panel->shift = before != panelShifts.end() ? before->second : getPanelShift(bounds, centre, map.hudMargin);
            panel->bounds = bounds;
        }
        const s32 right = std::max(panel->bounds.x + panel->bounds.w, bounds.x + bounds.w);
        const s32 bottom = std::max(panel->bounds.y + panel->bounds.h, bounds.y + bounds.h);
        panel->bounds.x = std::min(panel->bounds.x, bounds.x);
        panel->bounds.y = std::min(panel->bounds.y, bounds.y);
        panel->bounds.w = right - panel->bounds.x;
        panel->bounds.h = bottom - panel->bounds.y;
    } else {
        for (WidePanel &candidate : map.panels)
            if (candidate.placed && candidate.shift && contains(candidate.bounds, bounds))
                panel = &candidate;
    }
    if (!panel || !panel->shift)
        return false;
    shiftDraw(frame, draw, panel->shift);
    draw.panelShift = panel->shift;
    return true;
}

KeptDraw &Redraw::addDraw(KeptFrame &frame, const DrawState &before, std::span<const u32> words, u32 entry) {
    KeptDraw &draw = frame.draws.emplace_back();
    draw.state = before;
    draw.firstWord = static_cast<u32>(frame.words.size());
    draw.wordCount = static_cast<u32>(words.size());
    frame.words.insert(frame.words.end(), words.begin(), words.end());
    draw.code = words[0] >> 24;
    const VertexWords vertexWords = getVertexWords(words);
    if (vertexWords.count) {
        const u32 first = words[vertexWords.index[0]];
        draw.x = extendCoord(first) + before.offsetX - frame.area.x;
        draw.y = extendCoord(first >> 16) + before.offsetY - frame.area.y;
    }
    draw.texture = getTexture(words, before);
    draw.list = frame.lists ? frame.lists - 1 : 0;
    draw.slot = slot >= listStart ? slot - listStart : listStart - slot;
    draw.order = slotOrder++;
    draw.entry = entry;
    return draw;
}

void Redraw::keepWideDraws(KeptFrame &frame, const DrawState &before, std::span<const u32> words, u32 entry) {
    // Their number changes from frame to frame, so they take orders apart from the packets' draws after them.
    constexpr u32 wideOnlyOrder = 0x800000;
    const u32 order = slotOrder;
    DrawState state = before;
    Command command;
    std::string error;
    for (u32 index = 0; !words.empty(); ++index) {
        const DrawState drawState = state;
        const u32 used = decodeCommand(state, words, command, error);
        if (!used)
            break;
        if (command.kind == Command::Kind::draw && !command.vertices.empty()) {
            KeptDraw &draw = addDraw(frame, drawState, words.first(used), entry);
            draw.wide = true;
            draw.wideOnly = true;
            draw.order = wideOnlyOrder | order << 12 | index;
        }
        words = words.subspan(used);
    }
    slotOrder = order;
}

void Redraw::pairDraws(KeptFrame &kept, u32 from) {
    using Move = std::pair<s32, s32>;
    KeptFrame *frame = &kept;
    const KeptFrame *previous = getFrame(kept.serial - 1);
    if (!previous || !previous->clean)
        return;
    if (indexedSerial != previous->serial) {
        previousDraws.clear();
        previousPlaces.clear();
        previousMoves.clear();
        for (u32 i = 0; i < previous->draws.size(); ++i) {
            const KeptDraw &draw = previous->draws[i];
            if (draw.fill)
                continue;
            previousDraws.emplace(getDrawKey(draw), i);
            if (draw.is3d)
                continue;
            previousPlaces.insert(getPlaceKey(draw, draw.x, draw.y));
            std::vector<Move> &moves = previousMoves[getGroupKey(draw)];
            if ((draw.moveX || draw.moveY) && std::ranges::find(moves, Move{draw.moveX, draw.moveY}) == moves.end())
                moves.emplace_back(draw.moveX, draw.moveY);
        }
        indexedSerial = previous->serial;
    }
    const auto isPlaced = [&](const KeptDraw &draw, Move move) {
        return previousPlaces.contains(getPlaceKey(draw, draw.x - move.first, draw.y - move.second));
    };
    // Each draw's own move where its pair is plausible. Per OT entry, the move that finds the most draws where the
    // frame before had the same draw takes them; tiles that scroll past a tile's width show their neighbour's content,
    // so their own pairs are wrong. A draw found in the same place stays, also when draws before it in its OT entry
    // came or went (a blinking prompt, a new letter), so the others of the entry are not paired with their neighbours.
    std::map<u64, std::vector<u32>> groups;
    std::map<u64, std::map<Move, u32>> ownMoves;
    std::vector<bool> own(frame->draws.size() - from);
    for (u32 i = from; i < frame->draws.size(); ++i) {
        KeptDraw &draw = frame->draws[i];
        if (draw.fill || draw.is3d)
            continue;
        groups[getGroupKey(draw)].push_back(i);
        const auto found = draw.wideOnly ? previousDraws.end() : previousDraws.find(getDrawKey(draw));
        if (found == previousDraws.end())
            continue;
        const KeptDraw &before = previous->draws[found->second];
        const s32 dx = draw.x - before.x, dy = draw.y - before.y;
        if (before.texture != draw.texture || std::abs(dx) > maxMove || std::abs(dy) > maxMove)
            continue;
        own[i - from] = true;
        if (!before.moveX && !before.moveY && (std::abs(dx) > maxStartMove || std::abs(dy) > maxStartMove))
            continue;
        draw.moveX = dx;
        draw.moveY = dy;
        ++ownMoves[getGroupKey(draw)][{dx, dy}];
    }
    for (const auto &[group, indexes] : groups) {
        std::map<Move, u32> &counts = ownMoves[group];
        std::vector<Move> candidates{{0, 0}};
        for (const auto &[move, count] : counts)
            candidates.push_back(move);
        if (const auto moves = previousMoves.find(group); moves != previousMoves.end())
            candidates.insert(candidates.end(), moves->second.begin(), moves->second.end());
        Move best{0, 0};
        std::pair<u32, u32> bestScore{0, 0};
        for (const Move &move : candidates) {
            const std::pair<u32, u32> score{
                static_cast<u32>(std::ranges::count_if(indexes, [&](u32 i) { return isPlaced(frame->draws[i], move); })),
                counts.contains(move) ? counts[move] : 0};
            if (score > bestScore) {
                bestScore = score;
                best = move;
            }
        }
        for (const u32 i : indexes) {
            KeptDraw &draw = frame->draws[i];
            Move move{draw.moveX, draw.moveY};
            if (isPlaced(draw, best))
                move = best;
            else if (isPlaced(draw, {0, 0}))
                move = {0, 0};
            else if (!own[i - from])
                move = best;
            draw.moveX = move.first;
            draw.moveY = move.second;
        }
    }
}

bool Redraw::hasMotion(const KeptFrame &kept) {
    const KeptFrame *frame = &kept;
    const KeptFrame *previous = getFrame(kept.serial - 1);
    if (!frame || !previous || !frame->clean || !previous->clean)
        return false;
    bool has3d = false;
    for (const KeptDraw &draw : frame->draws) {
        if (draw.moveX || draw.moveY)
            return true;
        has3d |= draw.is3d;
    }
    Camera camera;
    return has3d && !sameView(previous->view, frame->view) && getCamera(previous->view, frame->view, 0.5f, camera);
}

VramRect Redraw::buildImage(const KeptFrame &kept, u32 from, float t, bool moved, const ScreenLookup &lookup,
    s32 originX, s32 originY, u32 targetWidth, bool wide3d, std::vector<DrawVertex> &vertices,
    std::vector<RedrawSpan> &spans, bool *moves3d) {
    const KeptFrame *frame = &kept;
    const KeptFrame *previous = getFrame(kept.serial - 1);
    Camera camera, frameCamera;
    // A camera that stayed moves no 3D, and the near clip's hidden pieces stay hidden.
    const bool camera3d = moved && previous && !sameView(previous->view, frame->view) &&
                          getCamera(previous->view, frame->view, t, camera) &&
                          getCamera(previous->view, frame->view, 1.0f, frameCamera);
    const FrameView &view = frame->view;
    s32 movingLeft = 0x7FFF, movingTop = 0x7FFF, movingRight = -0x8000, movingBottom = -0x8000;
    // A primitive joins the latest span of its entry it can share whose later spans it does not overlap, so each
    // pixel's writes keep their order; its vertices are then pieces of the span, put together at the end.
    struct Piece {
        u32 span = 0, first = 0, count = 0;
    };
    std::vector<Piece> pieces;
    std::vector<VramRect> spanBounds;  // by span from firstSpan: the vertices' pixels and 2 more on each side
    std::vector<bool> spanClipped;     // by span from firstSpan: a primitive reaches past its area (isClipped)
    const std::size_t startSpan = spans.size();
    const u32 startVertex = static_cast<u32>(vertices.size());
    std::size_t mergeFrom = startSpan;  // spans before this one take no more vertices
    const auto addSpan = [&](u32 entry, const DrawKey &key, u32 first) {
        const u32 count = static_cast<u32>(vertices.size()) - first;
        if (!count)
            return;
        const std::span<DrawVertex> added = std::span(vertices).subspan(first, count);
        const DrawParts parts = getDrawParts(added);
        setDrawState(added, key, originX, originY);
        s32 left = 0x7FFF, top = 0x7FFF, right = -0x8000, bottom = -0x8000;
        for (const DrawVertex &vertex : added) {
            left = std::min<s32>(left, vertex.x);
            top = std::min<s32>(top, vertex.y);
            right = std::max<s32>(right, vertex.x);
            bottom = std::max<s32>(bottom, vertex.y);
        }
        const VramRect bounds{left - 2, top - 2, right - left + 5, bottom - top + 5};
        const bool clipped = isClipped(added, {key.area.x + originX, key.area.y + originY, key.area.w, key.area.h});
        std::size_t target = spans.size();
        for (std::size_t i = spans.size(); i-- > mergeFrom && spans[i].entry == entry;) {
            const bool overlaps = intersects(spanBounds[i - startSpan], bounds);
            // Primitives drawn in two passes share them only when apart, or next to each other with the same area.
            const bool adjacent = i + 1 == spans.size() && spans[i].first + spans[i].count == first;
            const bool sameArea = spans[i].key.area == key.area;
            if (canShareDraw(spans[i].key, key) && (sameArea || !(spanClipped[i - startSpan] || clipped)) &&
                (!isTwoPass(key) || !overlaps || (adjacent && sameArea))) {
                target = i;
                break;
            }
            if (overlaps)
                break;
        }
        if (target == spans.size()) {
            DrawKey shared = key;
            shared.blend = getPipelineBlend(key.blend);
            spans.push_back({entry, first, 0, shared, 0});
            spanBounds.push_back(bounds);
            spanClipped.push_back(false);
        }
        RedrawSpan &span = spans[target];
        span.count += count;
        span.parts |= parts;
        span.key.area = getUnion(span.key.area, key.area);
        spanBounds[target - startSpan] = getUnion(spanBounds[target - startSpan], bounds);
        spanClipped[target - startSpan] = spanClipped[target - startSpan] || clipped;
        if (!pieces.empty() && pieces.back().span == target && pieces.back().first + pieces.back().count == first)
            pieces.back().count += count;
        else
            pieces.push_back({static_cast<u32>(target), first, count});
    };
    Command command;
    std::string error;
    // A fill as a flat rectangle without draw offset.
    const auto addFill = [&](const VramRect &rect, u32 color, u32 entry) {
        if (rect.w <= 0 || rect.h <= 0)
            return;
        const u32 fill[] = {0x60000000 | color, packPoint(rect.x, rect.y), packPoint(rect.w, rect.h)};
        DrawState state;
        state.left = originX;
        state.right = originX + static_cast<s32>(targetWidth) - 1;
        const u32 first = static_cast<u32>(vertices.size());
        command = {};
        if (decodeCommand(state, fill, command, error)) {
            vertices.insert(vertices.end(), command.vertices.begin(), command.vertices.end());
            DrawKey key;
            key.area = {rect.x - originX, rect.y - originY, rect.w, rect.h};
            addSpan(entry, key, first);
        }
    };
    // Below a 3D view the frame art's sides, now at the wide picture's edges, widen up to the panels.
    const s32 sideTop = frame->bottom3d + 1, sideBottom = frame->area.h - frame->frameInset;
    const bool sides = frame->frameArt && frame->bottom3d >= 0 && sideTop < sideBottom;
    std::array<u32, 256> words{};
    // Decodes `commandWords` of `draw` with `state` and adds it; the rest as addKeptDraw.
    const auto addCommand = [&](const KeptDraw &draw, DrawState state, std::span<const u32> commandWords,
                                const ScreenLookup &decode, const VramRect *below, u32 entry, s32 dx, s32 dy,
                                bool moving2d) {
        command = {};
        if (!decodeCommand(state, commandWords, command, error, decode) || command.vertices.empty())
            return;
        command.key.blend = draw.blend;
        command.key.texelBlend = draw.texelBlend;
        if (below && std::ranges::none_of(command.vertices,
                         [&](const DrawVertex &v) { return v.y >= originY + below->y; }))
            return;
        const u32 first = static_cast<u32>(vertices.size());
        vertices.insert(vertices.end(), command.vertices.begin(), command.vertices.end());
        if (moving2d || (draw.is3d && camera3d))
            for (const DrawVertex &vertex : command.vertices) {
                movingLeft = std::min<s32>(movingLeft, std::min<s32>(vertex.x, vertex.x - dx));
                movingTop = std::min<s32>(movingTop, std::min<s32>(vertex.y, vertex.y - dy));
                movingRight = std::max<s32>(movingRight, std::max<s32>(vertex.x, vertex.x - dx));
                movingBottom = std::max<s32>(movingBottom, std::max<s32>(vertex.y, vertex.y - dy));
            }
        if (moves3d && draw.is3d && camera3d)
            *moves3d = true;
        DrawKey key = command.key;
        key.area.x -= originX;
        key.area.y -= originY;
        if (below)
            key.area = *below;
        else if (wide3d && (draw.is3d || draw.wide) && !(frame->covered && draw.panelShift)) {
            key.area.x = 0;
            key.area.w = static_cast<s32>(targetWidth);
        }
        if (draw.frameCopy) {
            const s32 bottom = std::min(key.area.y + key.area.h, sideBottom);
            key.area.y = std::max(key.area.y, sideTop);
            key.area.h = std::max(bottom - key.area.y, 0);
        }
        addSpan(below ? entry : draw.entry, key, first);
    };
    // A draw of a screen copy continues past the 4:3 picture's edges with the wide copy's pixels: a quad each side
    // that reaches a wide edge of the copy, with the draw's texture mapping (an axis aligned rectangle).
    const auto addCopySides = [&](const KeptDraw &draw) {
        const std::span<const u32> drawn(frame->words.data() + draw.firstWord, draw.wordCount);
        const VertexWords vertexWords = getVertexWords(drawn);
        if (vertexWords.count != 4)
            return;
        std::array<s32, 4> x{}, y{}, u{}, v{};
        for (u32 k = 0; k < 4; ++k) {
            const u32 at = vertexWords.index[k];
            x[k] = extendCoord(drawn[at]) + draw.state.offsetX - originX;
            y[k] = extendCoord(drawn[at] >> 16);
            u[k] = static_cast<s32>(drawn[at + 1] & 0xFF) + draw.copyX;
            v[k] = static_cast<s32>(drawn[at + 1] >> 8 & 0xFF) + draw.copyY;
        }
        if (y[0] != y[1] || y[2] != y[3] || x[0] != x[2] || x[1] != x[3] || u[0] != u[2] || u[1] != u[3] ||
            v[0] != v[1] || v[2] != v[3] || x[1] <= x[0] || u[1] <= u[0])
            return;
        const float slope = static_cast<float>(u[1] - u[0]) / static_cast<float>(x[1] - x[0]);
        const s32 wideLeft = draw.copyWide.x, wideRight = draw.copyWide.x + draw.copyWide.w;
        const u32 page = drawn[vertexWords.index[1] + 1] >> 16;
        // One piece from target x `left` to `right`, texels from `uLeft` to `uRight` of the wide copy.
        const auto addPiece = [&](s32 left, s32 right, s32 uLeft, s32 uRight) {
            uLeft = std::clamp(uLeft, 0, static_cast<s32>(targetWidth) - 1);
            uRight = std::clamp(uRight, 0, static_cast<s32>(targetWidth) - 1);
            if (right <= left || uRight < uLeft)
                return;
            const s32 base = uLeft / 64 * 64;
            const u32 pagePiece = (page & ~0x1Fu) | static_cast<u32>(base / 64);
            const s32 vx = left + originX, wx = right + originX;
            const u32 words[] = {drawn[0], packPoint(vx, y[0]), (drawn[vertexWords.index[0] + 1] & 0xFFFF0000u) |
                static_cast<u32>(uLeft - base) | static_cast<u32>(v[0]) << 8, packPoint(wx, y[0]),
                pagePiece << 16 | static_cast<u32>(uRight - base) | static_cast<u32>(v[0]) << 8, packPoint(vx, y[2]),
                static_cast<u32>(uLeft - base) | static_cast<u32>(v[2]) << 8, packPoint(wx, y[2]),
                static_cast<u32>(uRight - base) | static_cast<u32>(v[2]) << 8};
            DrawState state = draw.state;
            state.offsetX = 0;
            state.left = originX;
            state.right = originX + static_cast<s32>(targetWidth) - 1;
            command = {};
            if (!decodeCommand(state, words, command, error) || command.vertices.empty())
                return;
            const u32 first = static_cast<u32>(vertices.size());
            vertices.insert(vertices.end(), command.vertices.begin(), command.vertices.end());
            DrawKey key = command.key;
            key.blend = draw.blend;
            key.texelBlend = draw.texelBlend;
            key.area.x -= originX;
            key.area.y -= originY;
            key.wideCopy = true;
            addSpan(draw.entry, key, first);
        };
        if (wideLeft < u[0]) {
            const s32 width = static_cast<s32>(std::lround(static_cast<float>(u[0] - wideLeft) / slope));
            addPiece(x[0] - width, x[0], u[0] - static_cast<s32>(std::lround(static_cast<float>(width) * slope)), u[0]);
        }
        if (wideRight - 1 > u[1]) {
            const s32 width = static_cast<s32>(std::lround(static_cast<float>(wideRight - 1 - u[1]) / slope));
            addPiece(x[1], x[1] + width, u[1], u[1] + static_cast<s32>(std::lround(static_cast<float>(width) * slope)));
        }
    };
    // Pieces of a moved 3D polygon clipped at the guard band: GT3 words and their points.
    std::array<std::array<u32, 9>, maxClipPoints - 2> pieceWords{};
    std::array<std::array<ScreenPoint, 3>, maxClipPoints - 2> piecePoints{};
    // Clips a polygon's `corner` points at the camera between frames to the near plane and the guard band, into GT3
    // pieces in pieceWords and piecePoints. @return the pieces
    const auto clipMoved = [&](std::span<const u32> polygon, const VertexWords &vertexWords,
                               const std::array<Vec3, 4> &corner, u32 corners) -> u32 {
        const u32 code = polygon[0] >> 24;
        const bool gouraud = code & 0x10, textured = code & 0x04;
        const float h = view.distance;
        const float centreX = view.centreX, centreY = view.centreY;
        // Corners in order around the polygon: a quad's are 0 1 3 2.
        static constexpr std::array<u32, 4> around{0, 1, 3, 2};
        ClipPolygon in{}, out{};
        for (u32 k = 0; k < corners; ++k) {
            const u32 i = corners == 4 ? around[k] : k;
            const u32 at = vertexWords.index[i];
            const u32 colour = gouraud && i > 0 ? polygon[at - 1] : polygon[0];
            const u32 uv = textured ? polygon[at + 1] : 0;
            in[k] = {corner[i], static_cast<float>(colour & 0xFF), static_cast<float>(colour >> 8 & 0xFF),
                static_cast<float>(colour >> 16 & 0xFF), static_cast<float>(uv & 0xFF),
                static_cast<float>(uv >> 8 & 0xFF)};
        }
        u32 count = clipPolygon(in, corners, out, [](Vec3 p) { return p.z - nearPlane; });
        count = clipPolygon(out, count, in, [h](Vec3 p) { return guardX * p.z - h * p.x; });
        count = clipPolygon(in, count, out, [h](Vec3 p) { return guardX * p.z + h * p.x; });
        count = clipPolygon(out, count, in, [h](Vec3 p) { return guardY * p.z - h * p.y; });
        count = clipPolygon(in, count, out, [h](Vec3 p) { return guardY * p.z + h * p.y; });
        if (count < 3)
            return 0;
        const u32 clut = textured ? polygon[vertexWords.index[0] + 1] & 0xFFFF0000u : 0;
        const u32 page = textured ? polygon[vertexWords.index[1] + 1] & 0xFFFF0000u : 0;
        for (u32 n = 0; n + 2 < count; ++n) {
            const std::array<u32, 3> fan{0, n + 1, n + 2};
            u32 index = 0;
            for (u32 j = 0; j < 3; ++j) {
                const ClipPoint &p = out[fan[j]];
                const float x = centreX + h * p.position.x / p.position.z;
                const float y = centreY + h * p.position.y / p.position.z;
                ScreenPoint &point = piecePoints[n][j];
                point = {getPointWord(p.position, view), x, y, static_cast<float>(p.position.x),
                    static_cast<float>(p.position.y), static_cast<float>(p.position.z)};
                const u32 colour = getByte(p.r) | getByte(p.g) << 8 | getByte(p.b) << 16;
                if (j == 0)
                    pieceWords[n][index++] = (code & ~0x08u) << 24 | colour;
                else if (gouraud)
                    pieceWords[n][index++] = colour;
                pieceWords[n][index++] = point.word;
                if (textured)
                    pieceWords[n][index++] = (getByte(p.u) | getByte(p.v) << 8) | (j == 0 ? clut : j == 1 ? page : 0);
            }
        }
        return count - 2;
    };
    // Adds kept draw i; with `below`, only its part in that rect (target pixels), drawn after renderer entry `entry`.
    const auto addKeptDraw = [&](u32 i, const VramRect *below, u32 entry) {
        const KeptDraw &draw = frame->draws[i];
        command = {};
        if (draw.wordCount > words.size())
            return;
        std::copy_n(frame->words.begin() + draw.firstWord, draw.wordCount, words.begin());
        const std::span<u32> span(words.data(), draw.wordCount);
        const VertexWords vertexWords = getVertexWords(span);
        if (frame->covered && draw.panelShift)
            for (u32 k = 0; k < vertexWords.count; ++k) {
                u32 &word = words[vertexWords.index[k]];
                word = packPoint(extendCoord(word) - draw.panelShift, extendCoord(word >> 16));
            }
        if (below && draw.effect) {
            // Over the sides the effect covers their full height, as it covers the 3D view's.
            const s32 top = originY + below->y - draw.state.offsetY, bottom = top + below->h;
            if (draw.code >= 0x60) {
                words[1] = packPoint(extendCoord(words[1]), top);
                words[2] = packPoint(words[2] & 0xFFFF, bottom - top);
            } else {
                s32 low = 0x7FFF, high = -0x8000;
                for (u32 k = 0; k < vertexWords.count; ++k) {
                    const s32 y = extendCoord(words[vertexWords.index[k]] >> 16);
                    low = std::min(low, y);
                    high = std::max(high, y);
                }
                for (u32 k = 0; k < vertexWords.count; ++k) {
                    u32 &word = words[vertexWords.index[k]];
                    const s32 y = extendCoord(word >> 16);
                    word = packPoint(extendCoord(word), y - low < high - y ? top : bottom);
                }
            }
        }
        std::array<ScreenPoint, 4> points = draw.points;
        std::array<const ScreenPoint *, 4> pointers{};
        const bool moving2d = !draw.is3d && moved && (draw.moveX || draw.moveY) && vertexWords.complete;
        s32 dx = 0, dy = 0;  // the 2D move from the frame's place
        ScreenLookup decode = lookup;
        decode.table = nullptr;
        decode.points = &pointers;
        u32 pieces3d = 0;
        if (draw.is3d) {
            const u32 corners = std::min<u32>(vertexWords.count, 4);
            std::array<Vec3, 4> moved3d{};
            bool inGuard = true;
            for (u32 k = 0; k < corners && camera3d; ++k) {
                const ScreenPoint &point = points[k];
                const Vec3 c{point.cameraX, point.cameraY, point.cameraZ};
                if (c.z < nearPlane)
                    return;
                moved3d[k] = getMovedPoint(c, view, camera, frameCamera);
                const Vec3 &m = moved3d[k];
                inGuard = inGuard && m.z >= nearPlane && std::abs(m.x) * view.distance <= guardX * m.z &&
                          std::abs(m.y) * view.distance <= guardY * m.z;
            }
            if (camera3d && moves3d)
                *moves3d = true;
            if (camera3d && !inGuard) {
                pieces3d = clipMoved(words, vertexWords, moved3d, corners);
                if (!pieces3d)
                    return;
            }
            for (u32 k = 0; k < corners; ++k) {
                ScreenPoint &point = points[k];
                if (camera3d && inGuard) {
                    const Vec3 c{point.cameraX, point.cameraY, point.cameraZ};
                    point.x += view.distance * (moved3d[k].x / moved3d[k].z - c.x / c.z);
                    point.y += view.distance * (moved3d[k].y / moved3d[k].z - c.y / c.z);
                    point.word = getPointWord(moved3d[k], view);
                    words[vertexWords.index[k]] = point.word;
                }
                pointers[k] = &point;
            }
        } else if (moving2d) {
            dx = static_cast<s32>(std::lround(-(1.0f - t) * draw.moveX));
            dy = static_cast<s32>(std::lround(-(1.0f - t) * draw.moveY));
            for (u32 k = 0; k < vertexWords.count; ++k) {
                u32 &word = words[vertexWords.index[k]];
                word = packPoint(extendCoord(word) + dx, extendCoord(word >> 16) + dy);
            }
        } else {
            // Unmoved: the points the first decode found, so the vertices are the same.
            for (u32 k = 0; k < vertexWords.count && k < 4; ++k)
                if (draw.pointMask >> k & 1)
                    pointers[k] = &points[k];
        }
        DrawState state = draw.state;
        if (frame->covered && draw.panelShift) {
            // Back at its 4:3 place a panel is clipped as the game's draw area and the frame art clipped it.
            state.left = std::max(state.left, frame->area.x + frame->frameInset);
            state.right = std::min(state.right, frame->area.x + frame->area.w - frame->frameInset - 1);
        }
        if (pieces3d) {
            for (u32 n = 0; n < pieces3d; ++n) {
                for (u32 k = 0; k < 3; ++k)
                    pointers[k] = &piecePoints[n][k];
                pointers[3] = nullptr;
                const u32 count = getPolygonWords(pieceWords[n][0] >> 24);
                addCommand(draw, state, std::span<const u32>(pieceWords[n].data(), count), decode, below, entry, dx, dy,
                    moving2d);
            }
            return;
        }
        addCommand(draw, state, span, decode, below, entry, dx, dy, moving2d);
    };
    for (u32 i = from; i < frame->draws.size(); ++i) {
        const KeptDraw &draw = frame->draws[i];
        if (draw.fill) {
            // The frame's own fill covers the target's width.
            addFill(i == 0 ? VramRect{originX, frame->area.y, static_cast<s32>(targetWidth), frame->area.h} : draw.rect,
                getFillColor(draw.color), draw.entry);
            continue;
        }
        if (draw.frameCopy && !sides)
            continue;
        if (sides && i == frame->frameArt) {
            // The sides below the 3D view: the frame's fill, as where the 3D view has nothing, then the 3D scene drawn
            // again over it. Under a picture over the 3D they keep its black bars.
            const s32 y = frame->area.y + sideTop, h = sideBottom - sideTop;
            const s32 inner = frame->area.x + frame->frameInset, right = frame->area.x + frame->area.w - frame->frameInset;
            const VramRect left{originX, y, inner - originX, h};
            const VramRect rightSide{right, y, originX + static_cast<s32>(targetWidth) - right, h};
            if (wide3d && !frame->covered) {
                const u32 fill = getFillColor(frame->draws.front().color);
                addFill(left, fill, draw.entry);
                addFill(rightSide, fill, draw.entry);
                // Decoded once for the left side; the right side takes copies of its spans.
                const VramRect leftArea{left.x - originX, y - originY, left.w, h};
                const std::size_t firstSpan = spans.size();
                mergeFrom = firstSpan;
                const u32 firstVertex = static_cast<u32>(vertices.size());
                for (u32 j = 0; j < frame->frameArt; ++j)
                    if (frame->draws[j].is3d)
                        addKeptDraw(j, &leftArea, draw.entry);
                for (u32 j = 0; j < frame->draws.size(); ++j)
                    if (frame->draws[j].effect)
                        addKeptDraw(j, &leftArea, std::max(draw.entry, frame->draws[j].entry));
                const u32 count = static_cast<u32>(vertices.size()) - firstVertex;
                vertices.reserve(vertices.size() + count);
                vertices.insert(vertices.end(), vertices.begin() + firstVertex, vertices.begin() + firstVertex + count);
                setDrawArea(std::span(vertices).subspan(firstVertex + count), {rightSide.x, y, rightSide.w, h});
                const std::size_t copies = spans.size() - firstSpan;
                for (std::size_t k = firstSpan, end = spans.size(); k < end; ++k) {
                    RedrawSpan copy = spans[k];
                    copy.first += count;
                    copy.key.area = {rightSide.x - originX, y - originY, rightSide.w, h};
                    spans.push_back(copy);
                    spanBounds.push_back(spanBounds[k - startSpan]);
                    spanClipped.push_back(true);
                }
                for (std::size_t k = 0, end = pieces.size(); k < end; ++k)
                    if (pieces[k].span >= firstSpan)
                        pieces.push_back({static_cast<u32>(pieces[k].span + copies), pieces[k].first + count, pieces[k].count});
            }
        }
        addKeptDraw(i, nullptr, draw.entry);
        if (draw.copied && wide3d && targetWidth > screenWidth && wideFrames[draw.copyFrame % 2] == draw.copyFrame)
            addCopySides(draw);
    }
    if (pieces.size() > spans.size() - startSpan) {
        std::ranges::stable_sort(pieces, {}, &Piece::span);
        std::vector<DrawVertex> sorted;
        sorted.reserve(vertices.size() - startVertex);
        u32 last = ~0u;
        for (const Piece &piece : pieces) {
            if (piece.span != last)
                spans[piece.span].first = startVertex + static_cast<u32>(sorted.size());
            last = piece.span;
            sorted.insert(sorted.end(), vertices.begin() + piece.first, vertices.begin() + piece.first + piece.count);
        }
        std::ranges::copy(sorted, vertices.begin() + startVertex);
    }
    if (movingLeft > movingRight || movingTop > movingBottom)
        return {};
    // Two pixels past each side for the vertices' fractions and the half pixel shift of lines.
    return {movingLeft - originX - 2, movingTop - originY - 2, movingRight - movingLeft + 5, movingBottom - movingTop + 5};
}
}
