// The GPU commands: GP0 decoding, the OT walk, the frame's command list and the CPU copy of VRAM.
#include "game.h"
#include "gpudump.h"
#include "gte.h"
#include "log.h"
#include "play.h"
#include "present.h"
#include "redraw.h"
#include "renderer.h"
#include "stall.h"
#include "thread.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace smt {
namespace {
constexpr u32 linkEnd = 0xFFFFFF;
constexpr u32 modePageBits = 0x1FF;
constexpr u32 modeDither = 1u << 9;
constexpr u32 modeFlips = 3u << 12;
// A fill at least this large begins a frame the renderer keeps (the game's ClearImage of the back buffer).
constexpr s32 keptFrameMinWidth = 256, keptFrameMinHeight = 224;
// The longest a polygon may be: wider or taller and the GPU drops it.
constexpr s32 maxPolygonWidth = 1023, maxPolygonHeight = 511;

u32 read32(const u8 *p) {
    u32 value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

// A vertex coordinate: 11 bits signed.
s32 extendCoord(u32 value) { return static_cast<s32>(value << 21) >> 21; }

u16 getPixel(u32 color) {
    return static_cast<u16>((color & 0xF8) >> 3 | (color >> 8 & 0xF8) << 2 | (color >> 16 & 0xF8) << 7);
}

Blend getBlend(u32 mode) { return static_cast<Blend>(1 + (mode >> 5 & 3)); }

// The VRAM a page word samples: 256 rows of 64, 128 or 256 pixels for 4, 8 and 15-bit texels; and its CLUT row.
void setSampled(Command &out, u32 page, u32 clut) {
    const u32 depth = page >> 7 & 3;
    out.page = {static_cast<s32>(page & 0xF) * 64, static_cast<s32>(page >> 4 & 1) * 256, depth == 0 ? 64 : depth == 1 ? 128 : 256,
        256};
    out.clut = {static_cast<s32>(clut & 0x3F) * 16, static_cast<s32>(clut >> 6 & 0x1FF), depth == 0 ? 16 : depth == 1 ? 256 : 0, 1};
}

void setColor(DrawVertex &vertex, u32 color) {
    vertex.r = color & 0xFF;
    vertex.g = color >> 8 & 0xFF;
    vertex.b = color >> 16 & 0xFF;
}

void setPosition(DrawVertex &vertex, const DrawState &state, u32 word) {
    vertex.x = static_cast<s16>(extendCoord(word) + state.offsetX);
    vertex.y = static_cast<s16>(extendCoord(word >> 16) + state.offsetY);
}

// The scissor of the draw area, empty when the corners cross.
VramRect getArea(const DrawState &state) {
    const s32 right = std::min(state.right, static_cast<s32>(vramWidth) - 1);
    const s32 bottom = std::min(state.bottom, static_cast<s32>(vramHeight) - 1);
    return {state.left, state.top, std::max(right - state.left + 1, 0), std::max(bottom - state.top + 1, 0)};
}

bool isTooLarge(const DrawVertex &a, const DrawVertex &b, const DrawVertex &c) {
    const auto [left, right] = std::minmax({a.x, b.x, c.x});
    const auto [top, bottom] = std::minmax({a.y, b.y, c.y});
    return right - left > maxPolygonWidth || bottom - top > maxPolygonHeight;
}

// The pixels the vertices cover, inside the draw area.
void setBounds(Command &out) {
    s32 left = out.key.area.x + out.key.area.w, top = out.key.area.y + out.key.area.h, right = out.key.area.x,
        bottom = out.key.area.y;
    for (const DrawVertex &vertex : out.vertices) {
        left = std::min<s32>(left, vertex.x + (vertex.subX >> 8));
        top = std::min<s32>(top, vertex.y + (vertex.subY >> 8));
        right = std::max<s32>(right, vertex.x + ((vertex.subX + 255) >> 8) + 1);
        bottom = std::max<s32>(bottom, vertex.y + ((vertex.subY + 255) >> 8) + 1);
    }
    left = std::max(left, out.key.area.x);
    top = std::max(top, out.key.area.y);
    right = std::min(right, out.key.area.x + out.key.area.w);
    bottom = std::min(bottom, out.key.area.y + out.key.area.h);
    out.bounds = {left, top, std::max(right - left, 0), std::max(bottom - top, 0)};
}

void startDraw(Command &out, const DrawState &state, Blend blend, bool texelBlend) {
    out.kind = Command::Kind::draw;
    out.key = {blend, texelBlend, state.setMask, false, getArea(state)};
}

// Ends a draw: nothing when the draw area is empty.
void finishDraw(Command &out) {
    if (!out.key.area.w || !out.key.area.h)
        out.vertices.clear();
    setBounds(out);
}

// (x << 10) / y in 64 bits, truncated to 32 as the PS1 walker does.
s32 divideShifted(s32 x, s32 y) { return static_cast<s32>((static_cast<s64>(x) << 10) / y); }

// The per pixel step in 16.16 of one 8-bit value along a row: from the long edge's slope and the middle vertex.
s32 getRowStep(s32 temp, s32 longest, s32 a, s32 b, s32 c) {
    const u32 sum = static_cast<u32>(temp) * static_cast<u32>((c - a) << 6) + (static_cast<u32>(a - b) << 22);
    return divideShifted(static_cast<s32>(sum), longest);
}

// Sorts the triangle's vertices by y and stores the walk in each: sorted positions, colors and UVs, the side of the
// long edge and the row steps. @return false when the PS1 draws nothing: no height, or the middle vertex on the long
// edge.
bool setEdges(std::array<DrawVertex, 3> &triangle) {
    std::array<const DrawVertex *, 3> v{&triangle[0], &triangle[1], &triangle[2]};
    if (v[0]->y > v[1]->y)
        std::swap(v[0], v[1]);
    if (v[0]->y > v[2]->y)
        std::swap(v[0], v[2]);
    if (v[1]->y > v[2]->y)
        std::swap(v[1], v[2]);
    const s32 height = v[2]->y - v[0]->y;
    if (height == 0)
        return false;
    const s32 temp = ((v[1]->y - v[0]->y) << 16) / height;
    s32 longest = temp * (v[2]->x - v[0]->x) + ((v[0]->x - v[1]->x) << 16);
    if (longest == 0)
        return false;
    const bool longLeft = longest < 0;
    longest = longLeft ? std::min(longest, -0x1000) : std::max(longest, 0x1000);
    std::array<s32, 5> step{};
    const auto getStep = [&](auto value) { return getRowStep(temp, longest, value(*v[0]), value(*v[1]), value(*v[2])); };
    step[0] = getStep([](const DrawVertex &p) { return p.r; });
    step[1] = getStep([](const DrawVertex &p) { return p.g; });
    step[2] = getStep([](const DrawVertex &p) { return p.b; });
    step[3] = getStep([](const DrawVertex &p) { return p.u; });
    step[4] = getStep([](const DrawVertex &p) { return p.v; });
    std::array<s16, 4> edgeX{v[0]->x, v[1]->x, v[2]->x, static_cast<s16>(longLeft)};
    std::array<s16, 4> edgeY{v[0]->y, v[1]->y, v[2]->y, 0};
    std::array<u32, 3> edgeColor{};
    std::array<u8, 4> edgeV{};
    for (u32 i = 0; i < 3; ++i) {
        edgeColor[i] = v[i]->r | v[i]->g << 8 | v[i]->b << 16 | static_cast<u32>(v[i]->u & 0xFF) << 24;
        edgeV[i] = static_cast<u8>(v[i]->v);
    }
    for (DrawVertex &vertex : triangle) {
        vertex.edgeX = edgeX;
        vertex.edgeY = edgeY;
        vertex.edgeColor = edgeColor;
        vertex.edgeV = edgeV;
        vertex.rowStep = step;
    }
    return true;
}

struct Point {
    float x = 0, y = 0;
};

Point getPrecisePosition(const DrawVertex &vertex) {
    return {vertex.x + vertex.subX / 256.0f, vertex.y + vertex.subY / 256.0f};
}

// The outward normal of the edge from a to b of an outline whose signed area has the sign `side`.
Point getOutwardNormal(Point a, Point b, float side) {
    const float length = std::hypot(b.x - a.x, b.y - a.y);
    return {side * (b.y - a.y) / length, side * (a.x - b.x) / length};
}

// How far each corner of a polygon moves so that its edges move `growth` pixels outward; a sharp corner moves at most
// twice that. A quad's outline is its vertices 0 1 3 2.
std::array<Point, 4> getGrowth(const std::array<DrawVertex, 4> &vertices, u32 points, float growth) {
    const std::array<u32, 4> outline = points == 4 ? std::array<u32, 4>{0, 1, 3, 2} : std::array<u32, 4>{0, 1, 2, 0};
    std::array<Point, 4> corners{};
    float area = 0;
    for (u32 i = 0; i < points; ++i) {
        corners[i] = getPrecisePosition(vertices[outline[i]]);
        const Point next = getPrecisePosition(vertices[outline[(i + 1) % points]]);
        area += corners[i].x * next.y - next.x * corners[i].y;
    }
    std::array<Point, 4> moves{};
    if (std::abs(area) < 1e-3f)
        return moves;
    const float side = area > 0 ? 1.0f : -1.0f;
    const auto isSame = [](Point a, Point b) { return a.x == b.x && a.y == b.y; };
    for (u32 i = 0; i < points; ++i) {
        const Point corner = corners[i];
        u32 previous = (i + points - 1) % points, next = (i + 1) % points;
        if (isSame(corners[previous], corner))
            previous = (previous + points - 1) % points;
        if (isSame(corners[next], corner))
            next = (next + 1) % points;
        if (isSame(corners[previous], corner) || isSame(corners[next], corner))
            continue;
        const Point in = getOutwardNormal(corners[previous], corner, side);
        const Point out = getOutwardNormal(corner, corners[next], side);
        const float scale = growth / std::max(1.0f + in.x * out.x + in.y * out.y, 0.5f);
        moves[outline[i]] = {(in.x + out.x) * scale, (in.y + out.y) * scale};
    }
    return moves;
}

// How much u and v change per pixel right and down, on the PS1's whole pixel vertices of the polygon's first triangle
// that has an area.
std::array<Point, 2> getUvGradients(const std::array<DrawVertex, 4> &vertices, u32 points) {
    for (const auto &order : {std::array<u32, 3>{0, 1, 2}, std::array<u32, 3>{1, 3, 2}}) {
        if (order[1] >= points)
            break;
        const DrawVertex &p0 = vertices[order[0]], &p1 = vertices[order[1]], &p2 = vertices[order[2]];
        const s32 ax = p1.x - p0.x, ay = p1.y - p0.y, bx = p2.x - p0.x, by = p2.y - p0.y;
        const s32 determinant = ax * by - ay * bx;
        if (determinant == 0)
            continue;
        const auto getGradient = [&](s32 value0, s32 value1, s32 value2) {
            const float da = static_cast<float>(value1 - value0), db = static_cast<float>(value2 - value0);
            return Point{(da * by - db * ay) / determinant, (db * ax - da * bx) / determinant};
        };
        return {getGradient(p0.u, p1.u, p2.u), getGradient(p0.v, p1.v, p2.v)};
    }
    return {};
}

// The texels a textured polygon may show: its UV range, less the texel on a right or bottom edge where the UV
// changes by half a texel or more per pixel. The PS1 does not draw those edges, so it never shows that texel, which is
// often a border; sub-pixel polygons that grow past their edges would.
std::array<u8, 4> getUvLimits(const std::array<DrawVertex, 4> &vertices, u32 points,
    const std::array<Point, 2> &gradients) {
    std::array<s32, 2> low{0xFF, 0xFF}, high{0, 0};
    for (u32 i = 0; i < points; ++i) {
        low = {std::min<s32>(low[0], vertices[i].u), std::min<s32>(low[1], vertices[i].v)};
        high = {std::max<s32>(high[0], vertices[i].u), std::max<s32>(high[1], vertices[i].v)};
    }
    std::array<u8, 4> limits{};
    for (u32 axis = 0; axis < 2; ++axis) {
        const Point gradient = gradients[axis];
        const bool lowHidden = std::max(-gradient.x, 0.0f) + std::max(-gradient.y, 0.0f) >= 0.5f;
        const bool highHidden = std::max(gradient.x, 0.0f) + std::max(gradient.y, 0.0f) >= 0.5f;
        s32 lowest = low[axis] + (lowHidden ? 1 : 0), highest = high[axis] - (highHidden ? 1 : 0);
        if (lowest > highest)
            lowest = low[axis], highest = high[axis];
        limits[axis] = static_cast<u8>(lowest);
        limits[axis + 2] = static_cast<u8>(highest);
    }
    return limits;
}

// A sub-pixel triangle: no walk; the shader clamps its texels to uvLimits. Each vertex moves by its `moves` entry,
// its color and UV along the triangle's gradients, so the texture stays in place.
void setSubpixel(std::array<DrawVertex, 3> &triangle, const std::array<Point, 3> &moves) {
    const std::array<Point, 3> positions{getPrecisePosition(triangle[0]), getPrecisePosition(triangle[1]),
        getPrecisePosition(triangle[2])};
    const Point a{positions[1].x - positions[0].x, positions[1].y - positions[0].y};
    const Point b{positions[2].x - positions[0].x, positions[2].y - positions[0].y};
    const float determinant = a.x * b.y - a.y * b.x;
    // A value at the vertex moved by `move`, from the values at the three vertices.
    const auto getMoved = [&](float value, std::array<float, 3> values, Point move) {
        if (std::abs(determinant) < 1e-6f)
            return value;
        const float dx = ((values[1] - values[0]) * b.y - (values[2] - values[0]) * a.y) / determinant;
        const float dy = ((values[2] - values[0]) * a.x - (values[1] - values[0]) * b.x) / determinant;
        return value + dx * move.x + dy * move.y;
    };
    const std::array<DrawVertex, 3> original = triangle;
    const auto getValues = [&](auto value) {
        return std::array<float, 3>{static_cast<float>(value(original[0])), static_cast<float>(value(original[1])),
            static_cast<float>(value(original[2]))};
    };
    const auto us = getValues([](const DrawVertex &p) { return p.u; });
    const auto vs = getValues([](const DrawVertex &p) { return p.v; });
    const auto rs = getValues([](const DrawVertex &p) { return p.r; });
    const auto gs = getValues([](const DrawVertex &p) { return p.g; });
    const auto bs = getValues([](const DrawVertex &p) { return p.b; });
    const auto toColor = [](float value) { return static_cast<u8>(std::clamp(std::round(value), 0.0f, 255.0f)); };
    for (u32 i = 0; i < 3; ++i) {
        DrawVertex &vertex = triangle[i];
        const Point move = moves[i];
        if (move.x != 0 || move.y != 0) {
            vertex.subX = static_cast<s16>(std::round((positions[i].x + move.x - vertex.x) * 256.0f));
            vertex.subY = static_cast<s16>(std::round((positions[i].y + move.y - vertex.y) * 256.0f));
            const s32 u = static_cast<s32>(std::round(getMoved(us[i], us, move) * 256.0f));
            const s32 v = static_cast<s32>(std::round(getMoved(vs[i], vs, move) * 256.0f));
            vertex.u = static_cast<s16>(u >> 8);
            vertex.subU = static_cast<s16>(u & 0xFF);
            vertex.v = static_cast<s16>(v >> 8);
            vertex.subV = static_cast<s16>(v & 0xFF);
            vertex.r = toColor(getMoved(rs[i], rs, move));
            vertex.g = toColor(getMoved(gs[i], gs, move));
            vertex.b = toColor(getMoved(bs[i], bs, move));
        }
        vertex.flags |= vertexFlags::subpixel;
    }
}

u32 getViewPercent(const RenderSettings &settings) {
    return settings.widescreen == Widescreen::off ? 100 : settings.wideFov;
}

// Sub-pixel geometry and texture filtering both find 3D polygons by their vertices in the screen table.
bool usesScreenTable(const RenderSettings &settings) {
    return settings.geometryPrecision == GeometryPrecision::subpixel ||
           settings.textureFiltering == TextureFiltering::bilinear || settings.frameInterpolation ||
           settings.widescreen != Widescreen::off;
}

// The fraction of a sub-pixel coordinate past its whole pixel, in 1/256 pixels.
s16 getSubpixel(float precise, s16 whole) {
    return static_cast<s16>(std::clamp(std::round((precise - whole) * 256.0f), 0.0f, 255.0f));
}

// Color and vertex words, then a UV word per vertex when textured: the first holds the CLUT, the second the page.
// Gouraud polygons have a color word before each vertex after the first.
u32 decodePolygon(DrawState &state, std::span<const u32> words, Command &out, std::string &error,
    const ScreenLookup &screen) {
    const u32 command = words[0], code = command >> 24;
    const bool gouraud = code & 0x10, quad = code & 0x08, textured = code & 0x04, semi = code & 0x02, raw = code & 0x01;
    const u32 points = quad ? 4 : 3;
    const u32 length = 1 + points + (textured ? points : 0) + (gouraud ? points - 1 : 0);
    if (words.size() < length) {
        error = "a polygon past the end of its packet";
        return 0;
    }
    std::array<DrawVertex, 4> vertices{};
    std::array<u32, 4> uvs{};
    u32 index = 1;
    for (u32 i = 0; i < points; ++i) {
        setColor(vertices[i], i > 0 && gouraud ? words[index++] : command);
        const ScreenPoint *point = screen.points ? (*screen.points)[i]
                                   : screen.table ? screen.table->find(getGameAddress(&words[index]), words[index])
                                                  : nullptr;
        setPosition(vertices[i], state, words[index++]);
        if (point) {
            ++out.gtePoints;
            if (screen.subpixel) {
                vertices[i].subX = getSubpixel(point->x, static_cast<s16>(point->word));
                vertices[i].subY = getSubpixel(point->y, static_cast<s16>(point->word >> 16));
            }
        }
        if (textured)
            uvs[i] = words[index++];
    }
    out.points = points;
    u32 page = state.mode & modePageBits;
    if (textured) {
        page = uvs[1] >> 16 & modePageBits;
        state.mode = (state.mode & ~modePageBits) | page;
        setSampled(out, page, uvs[0] >> 16);
    }
    // Flat shaded polygons, modulated textures among them, are not dithered.
    const bool dither = (state.mode & modeDither) && gouraud;
    const bool filtered = textured && screen.filter && out.gtePoints;
    const u8 flags = (textured ? vertexFlags::textured : 0) | (textured && raw ? vertexFlags::raw : 0) |
                     (dither ? vertexFlags::dither : 0) | vertexFlags::polygon | (gouraud ? vertexFlags::gouraud : 0) |
                     (filtered ? vertexFlags::filtered : 0);
    for (u32 i = 0; i < points; ++i) {
        vertices[i].u = static_cast<s16>(uvs[i] & 0xFF);
        vertices[i].v = static_cast<s16>(uvs[i] >> 8 & 0xFF);
        vertices[i].flags = flags;
        vertices[i].clut = static_cast<u16>(uvs[0] >> 16);
        vertices[i].page = static_cast<u16>(page);
        vertices[i].window = state.window;
    }
    const std::array<Point, 2> uvGradients = textured ? getUvGradients(vertices, points) : std::array<Point, 2>{};
    if (textured) {
        const std::array<u8, 4> uvLimits = getUvLimits(vertices, points, uvGradients);
        for (u32 i = 0; i < points; ++i)
            vertices[i].uvLimits = uvLimits;
    }
    startDraw(out, state, semi ? getBlend(page) : Blend::opaque, semi && textured);
    // Meshes that met on the PS1's whole pixels can leave gaps under a pixel between them at sub-pixel positions, so
    // opaque sub-pixel polygons grow by half a pixel and close them. A blended one would blend twice where it overlaps.
    const bool subpixel = screen.subpixel && out.gtePoints;
    const std::array<Point, 4> growth = subpixel && !semi ? getGrowth(vertices, points, 0.5f) : std::array<Point, 4>{};
    // A quad is the triangles 1 3 2 then 0 1 2, and the GPU drops it whole when either is too large.
    const bool tooLarge = isTooLarge(vertices[0], vertices[1], vertices[2]) ||
                          (quad && isTooLarge(vertices[1], vertices[3], vertices[2]));
    if (tooLarge)
        ++out.culled;
    for (const auto &order : {std::array<u32, 3>{1, 3, 2}, std::array<u32, 3>{0, 1, 2}}) {
        if (tooLarge || (!quad && order[1] == 3))
            continue;
        std::array<DrawVertex, 3> triangle{vertices[order[0]], vertices[order[1]], vertices[order[2]]};
        // One sub-pixel vertex makes the whole polygon sub-pixel, so both triangles of a quad meet on one edge.
        if (subpixel)
            setSubpixel(triangle, {growth[order[0]], growth[order[1]], growth[order[2]]});
        else if (!setEdges(triangle))
            continue;
        out.vertices.insert(out.vertices.end(), triangle.begin(), triangle.end());
    }
    finishDraw(out);
    return length;
}

// A line segment as two triangles covering one pixel across its minor axis, both ends included.
void addSegment(Command &out, DrawVertex a, DrawVertex b) {
    const bool wide = std::abs(b.x - a.x) >= std::abs(b.y - a.y);
    if (wide ? a.x > b.x : a.y > b.y)
        std::swap(a, b);
    DrawVertex a2 = a, b2 = b;
    if (wide) {
        ++b.x;
        b2.x = b.x;
        ++a2.y;
        ++b2.y;
    } else {
        ++b.y;
        b2.y = b.y;
        ++a2.x;
        ++b2.x;
    }
    if (isTooLarge(a, b, b2)) {
        ++out.culled;
        return;
    }
    out.vertices.insert(out.vertices.end(), {a, b, b2, a, b2, a2});
}

// Color and vertex words; Gouraud lines have a color before each vertex. A polyline runs to a 0x5xxx5xxx word. Lines
// are never textured.
u32 decodeLine(DrawState &state, std::span<const u32> words, Command &out, std::string &error) {
    const u32 command = words[0], code = command >> 24;
    const bool gouraud = code & 0x10, polyline = code & 0x08, semi = code & 0x02;
    const u8 flags = vertexFlags::line | (gouraud && (state.mode & modeDither) ? vertexFlags::dither : 0);
    startDraw(out, state, semi ? getBlend(state.mode) : Blend::opaque, false);
    DrawVertex previous;
    u32 index = 1;
    for (u32 point = 0;; ++point) {
        if (polyline && point >= 2 && index < words.size() && (words[index] & 0xF000F000) == 0x50005000) {
            ++index;
            break;
        }
        if (!polyline && point == 2)
            break;
        if (index + (point > 0 && gouraud ? 2 : 1) > words.size()) {
            error = "a line past the end of its packet";
            return 0;
        }
        DrawVertex vertex;
        setColor(vertex, point > 0 && gouraud ? words[index++] : command);
        setPosition(vertex, state, words[index++]);
        vertex.flags = flags;
        vertex.page = static_cast<u16>(state.mode & modePageBits);
        if (point > 0)
            addSegment(out, previous, vertex);
        previous = vertex;
    }
    finishDraw(out);
    return index;
}

// Color, vertex, a UV and CLUT word when textured, a size word when the size is free (bits 3-4 0; else 1, 8, 16).
// Rectangles take the page and semi transparency of the draw mode and are not dithered.
u32 decodeRectangle(DrawState &state, std::span<const u32> words, Command &out, std::string &error) {
    const u32 command = words[0], code = command >> 24;
    const u32 size = code >> 3 & 3;
    const bool textured = code & 0x04, semi = code & 0x02, raw = code & 0x01;
    const u32 length = 2 + (textured ? 1 : 0) + (size == 0 ? 1 : 0);
    if (words.size() < length) {
        error = "a rectangle past the end of its packet";
        return 0;
    }
    if (textured && (state.mode & modeFlips)) {
        error = "a flipped textured rectangle";
        return 0;
    }
    const u32 uv = textured ? words[2] : 0;
    s32 width = 1 << (size == 1 ? 0 : size == 2 ? 3 : 4), height = width;
    if (size == 0) {
        width = words[length - 1] & 0x3FF;
        height = words[length - 1] >> 16 & 0x1FF;
    }
    const u32 page = state.mode & modePageBits;
    DrawVertex corner;
    setColor(corner, command);
    setPosition(corner, state, words[1]);
    corner.u = static_cast<s16>(uv & 0xFF);
    corner.v = static_cast<s16>(uv >> 8 & 0xFF);
    corner.flags = (textured ? vertexFlags::textured : 0) | (textured && raw ? vertexFlags::raw : 0);
    corner.clut = static_cast<u16>(uv >> 16);
    corner.page = static_cast<u16>(page);
    corner.window = state.window;
    if (textured)
        setSampled(out, page, uv >> 16);
    startDraw(out, state, semi ? getBlend(state.mode) : Blend::opaque, semi && textured);
    if (width && height) {
        DrawVertex right = corner, bottom = corner, far = corner;
        right.x = static_cast<s16>(corner.x + width);
        right.u = static_cast<s16>(corner.u + width);
        bottom.y = static_cast<s16>(corner.y + height);
        bottom.v = static_cast<s16>(corner.v + height);
        far.x = right.x;
        far.u = right.u;
        far.y = bottom.y;
        far.v = bottom.v;
        out.vertices.insert(out.vertices.end(), {corner, right, far, corner, far, bottom});
    }
    finishDraw(out);
    return length;
}

bool decodeState(DrawState &state, u32 word) {
    switch (word >> 24) {
    case 0xE1: state.mode = word & 0x3FFF; return true;
    case 0xE2: state.window = word & 0xFFFFF; return true;
    case 0xE3:
        state.left = word & 0x3FF;
        state.top = word >> 10 & 0x3FF;
        return true;
    case 0xE4:
        state.right = word & 0x3FF;
        state.bottom = word >> 10 & 0x3FF;
        return true;
    case 0xE5:
        state.offsetX = extendCoord(word);
        state.offsetY = extendCoord(word >> 11);
        return true;
    case 0xE6:
        state.setMask = word & 1;
        state.checkMask = word & 2;
        return true;
    default: return false;
    }
}
}  // namespace

u32 decodeCommand(DrawState &state, std::span<const u32> words, Command &out, std::string &error,
    const ScreenLookup &screen) {
    out.kind = Command::Kind::none;
    out.vertices.clear();
    out.page = out.clut = {};
    out.culled = 0;
    out.points = out.gtePoints = 0;
    const u32 command = words[0];
    const u32 code = command >> 24;
    if (code == 0x00 || code == 0x01)  // NOP (PsyQ's ClearOTag ends every list with four) and texture cache clear
        return 1;
    if (decodeState(state, command))
        return 1;
    if (code >= 0x20 && code < 0x40)
        return decodePolygon(state, words, out, error, screen);
    if (code >= 0x40 && code < 0x60)
        return decodeLine(state, words, out, error);
    if (code >= 0x60 && code < 0x80)
        return decodeRectangle(state, words, out, error);
    if (code == 0x02) {
        if (words.size() < 3) {
            error = "a fill past the end of its packet";
            return 0;
        }
        out.kind = Command::Kind::fill;
        out.color = getPixel(command);
        out.rect = {static_cast<s32>(words[1] & 0x3F0), static_cast<s32>(words[1] >> 16 & 0x1FF),
            static_cast<s32>(((words[2] & 0x3FF) + 0xF) & ~0xFu), static_cast<s32>(words[2] >> 16 & 0x1FF)};
        return 3;
    }
    if (code == 0x80) {
        if (words.size() < 4) {
            error = "a copy past the end of its packet";
            return 0;
        }
        out.kind = Command::Kind::copy;
        const s32 w = static_cast<s32>(((words[3] & 0xFFFF) - 1) & 0x3FF) + 1;
        const s32 h = static_cast<s32>(((words[3] >> 16) - 1) & 0x1FF) + 1;
        out.source = {static_cast<s32>(words[1] & 0x3FF), static_cast<s32>(words[1] >> 16 & 0x1FF), w, h};
        out.rect = {static_cast<s32>(words[2] & 0x3FF), static_cast<s32>(words[2] >> 16 & 0x1FF), w, h};
        return 4;
    }
    char text[48];
    std::snprintf(text, sizeof text, "GP0 command %08x", command);
    error = text;
    return 0;
}

VramRect clipRect(const VramRect &rect) {
    const s32 x1 = std::clamp(rect.x, 0, static_cast<s32>(vramWidth));
    const s32 y1 = std::clamp(rect.y, 0, static_cast<s32>(vramHeight));
    const s32 x2 = std::clamp(rect.x + rect.w, 0, static_cast<s32>(vramWidth));
    const s32 y2 = std::clamp(rect.y + rect.h, 0, static_cast<s32>(vramHeight));
    return {x1, y1, std::max(x2 - x1, 0), std::max(y2 - y1, 0)};
}

VramRect getUnion(const VramRect &a, const VramRect &b) {
    if (a.w <= 0 || a.h <= 0)
        return b;
    if (b.w <= 0 || b.h <= 0)
        return a;
    const s32 left = std::min(a.x, b.x), top = std::min(a.y, b.y);
    return {left, top, std::max(a.x + a.w, b.x + b.w) - left, std::max(a.y + a.h, b.y + b.h) - top};
}

bool intersects(const VramRect &a, const VramRect &b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

Blend getPipelineBlend(Blend blend) { return blend == Blend::addQuarter ? Blend::add : blend; }

bool isClipped(std::span<const DrawVertex> vertices, const VramRect &area) {
    for (const DrawVertex &vertex : vertices)
        if (vertex.x + (vertex.subX >> 8) < area.x || vertex.y + (vertex.subY >> 8) < area.y ||
            vertex.x + ((vertex.subX + 255) >> 8) + 1 > area.x + area.w ||
            vertex.y + ((vertex.subY + 255) >> 8) + 1 > area.y + area.h)
            return true;
    return false;
}

bool isTwoPass(const DrawKey &key) { return key.texelBlend && (key.blend == Blend::subtract || key.setMask); }

bool canShareDraw(const DrawKey &a, const DrawKey &b) {
    return getPipelineBlend(a.blend) == getPipelineBlend(b.blend) && a.texelBlend == b.texelBlend &&
        isTwoPass(a) == isTwoPass(b) && a.wideCopy == b.wideCopy;
}

void setDrawArea(std::span<DrawVertex> vertices, const VramRect &rect) {
    const std::array<s16, 4> area{static_cast<s16>(rect.x), static_cast<s16>(rect.y), static_cast<s16>(rect.x + rect.w),
        static_cast<s16>(rect.y + rect.h)};
    for (DrawVertex &vertex : vertices)
        vertex.area = area;
}

void setDrawState(std::span<DrawVertex> vertices, const DrawKey &key, s32 x, s32 y) {
    const u16 state = static_cast<u16>(static_cast<u32>(key.blend) << 9 | static_cast<u32>(key.setMask) << 12);
    for (DrawVertex &vertex : vertices)
        vertex.page = static_cast<u16>((vertex.page & 0x1FF) | state);
    setDrawArea(vertices, {key.area.x + x, key.area.y + y, key.area.w, key.area.h});
}

TileMask getTiles(const VramRect &rect) {
    TileMask tiles;
    const VramRect clipped = clipRect(rect);
    if (!clipped.w || !clipped.h)
        return tiles;
    for (s32 y = clipped.y / tileSize; y <= (clipped.y + clipped.h - 1) / static_cast<s32>(tileSize); ++y)
        for (s32 x = clipped.x / tileSize; x <= (clipped.x + clipped.w - 1) / static_cast<s32>(tileSize); ++x)
            tiles.set(y * tileColumns + x);
    return tiles;
}

void setSampledArea(Command &out, u32 page, u32 clut) { setSampled(out, page, clut); }

// The bits of the cells a clipped rect covers in each of its rows.
static u64 getCellBits(const VramRect &rect) {
    const u32 first = static_cast<u32>(rect.x) / 16, last = static_cast<u32>(rect.x + rect.w - 1) / 16;
    return (last == 63 ? ~0ull : (1ull << (last + 1)) - 1) & ~((1ull << first) - 1);
}

void CellMask::set(const VramRect &rect) {
    const VramRect clipped = clipRect(rect);
    if (!clipped.w || !clipped.h)
        return;
    const u64 bits = getCellBits(clipped);
    for (s32 y = clipped.y; y < clipped.y + clipped.h; ++y)
        rows[y] |= bits;
}

CellMask CellMask::take(const VramRect &rect) {
    CellMask taken;
    const VramRect clipped = clipRect(rect);
    if (!clipped.w || !clipped.h)
        return taken;
    const u64 bits = getCellBits(clipped);
    for (s32 y = clipped.y; y < clipped.y + clipped.h; ++y) {
        taken.rows[y] = rows[y] & bits;
        rows[y] &= ~bits;
    }
    return taken;
}

CellMask CellMask::takeTiles(const TileMask &tiles) {
    CellMask taken;
    for (u32 row = 0; row < vramHeight / tileSize; ++row) {
        u64 bits = 0;
        for (u32 column = 0; column < tileColumns; ++column)
            if (tiles[row * tileColumns + column])
                bits |= u64{0xF} << (column * tileSize / 16);
        if (!bits)
            continue;
        for (u32 y = row * tileSize; y < (row + 1) * tileSize; ++y) {
            taken.rows[y] = rows[y] & bits;
            rows[y] &= ~bits;
        }
    }
    return taken;
}

bool CellMask::any() const {
    return std::ranges::any_of(rows, [](u64 row) { return row != 0; });
}

void Renderer::recordSampleChange(const CellMask &cells) {
    if (!cells.any())
        return;
    sampleChanges.push_back({static_cast<u32>(entries.size() - 1), cells});
    // The change copies VRAM there; a draw before it sampled the cells as they were.
    submitRecord.vramReads |= cells;
    submitRecord.sampleWrites |= cells;
    if (submitRecord.sampleReads.any(cells))
        submitRecord.repeatable = false;
}

void Renderer::recordWrite(const VramRect &rect) {
    submitRecord.vramWrites.set(rect);
    if (submitReadCells.any(rect))
        submitRecord.repeatable = false;
}

void Renderer::resetSubmitRecord() {
    submitRecord = {};
    submitFilled.reset();
    submitReadCells.reset();
}

namespace {
/// A 64-bit hash in four lanes, to tell submits apart (not made to resist chosen input).
struct Hasher {
    std::array<u64, 4> lanes{0x9E3779B97F4A7C15, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x27D4EB2F165667C5};
    u64 size = 0;

    static u64 mix(u64 lane, u64 word) {
        lane = (lane ^ word) * 0xFF51AFD7ED558CCDull;
        return lane ^ lane >> 29;
    }
    void add(const void *data, std::size_t bytes) {
        const auto *at = static_cast<const u8 *>(data);
        size += bytes;
        for (; bytes >= 32; at += 32, bytes -= 32)
            for (u32 i = 0; i < 4; ++i) {
                u64 word;
                std::memcpy(&word, at + 8 * i, 8);
                lanes[i] = mix(lanes[i], word);
            }
        if (!bytes)
            return;
        std::array<u64, 4> tail{};
        std::memcpy(tail.data(), at, bytes);
        for (u32 i = 0; i < 4; ++i)
            lanes[i] = mix(lanes[i], tail[i]);
    }
    void add(u64 word) { lanes[0] = mix(lanes[0], word); }
    void add(const VramRect &rect) {
        add(static_cast<u64>(static_cast<u32>(rect.x)) << 32 | static_cast<u32>(rect.y));
        add(static_cast<u64>(static_cast<u32>(rect.w)) << 32 | static_cast<u32>(rect.h));
    }
    void add(const DrawKey &key, DrawParts parts) {
        add(static_cast<u64>(key.blend) | u64{key.texelBlend} << 8 | u64{key.setMask} << 16 | u64{parts} << 24 |
            u64{key.wideCopy} << 32);
        add(key.area);
    }
    u64 get() const {
        u64 value = size;
        for (const u64 lane : lanes)
            value = mix(value, lane);
        return value;
    }
};
}

u64 Renderer::hashSubmit() const {
    Hasher hasher;
    for (const Entry &entry : entries) {
        if (entry.kind == Entry::Kind::present)
            continue;
        hasher.add(static_cast<u64>(entry.kind) << 32 | entry.first);
        hasher.add(entry.count);
        hasher.add(entry.key, entry.parts);
        hasher.add(entry.bounds);
        if (entry.kind == Entry::Kind::refresh)
            hasher.add(&entry.tiles, sizeof entry.tiles);
    }
    hasher.add(vertices.data(), vertices.size() * sizeof(DrawVertex));
    for (const Transfer &transfer : transfers) {
        hasher.add(static_cast<u64>(transfer.kind));
        hasher.add(transfer.rect);
        hasher.add(transfer.source);
        hasher.add(transfer.pixels.data(), transfer.pixels.size() * sizeof(u16));
        hasher.add(transfer.wideRect);
    }
    return hasher.get();
}

u64 Renderer::hashJob(const RedrawJob &job) const {
    Hasher hasher;
    hasher.add(static_cast<u64>(static_cast<u32>(job.originX)) << 32 | static_cast<u32>(job.originY));
    hasher.add(job.width);
    for (const RedrawSpan &span : job.spans) {
        hasher.add(static_cast<u64>(span.entry) << 32 | span.count);
        hasher.add(span.key, span.parts);
        hasher.add(&vertices[span.first], span.count * sizeof(DrawVertex));
    }
    return hasher.get();
}

u64 SubmitHistory::findRepeat(const SubmitRecord &submit) const {
    if (!submit.repeatable)
        return 0;
    for (auto record = records.rbegin(); record != records.rend(); ++record) {
        if (record->hash == submit.hash)
            return record->serial;
        // A submit since then changed what this one reads or writes.
        if (record->vramWrites.any(submit.vramReads) || record->vramWrites.any(submit.vramWrites) ||
            record->sampleWrites.any(submit.sampleReads) || record->sampleWrites.any(submit.sampleWrites))
            return 0;
    }
    return 0;
}

void SubmitHistory::add(const SubmitRecord &submit, bool skipped) {
    if (records.size() == size)
        records.pop_front();
    SubmitRecord &record = records.emplace_back();
    record.hash = submit.hash;
    record.repeatable = submit.repeatable;
    record.repeats = submit.repeats;
    record.serial = ++serial;
    if (!skipped) {
        record.vramWrites = submit.vramWrites;
        record.sampleWrites = submit.sampleWrites;
    }
}

bool CellMask::any(const VramRect &rect) const {
    const VramRect clipped = clipRect(rect);
    if (!clipped.w || !clipped.h)
        return false;
    const u64 bits = getCellBits(clipped);
    for (s32 y = clipped.y; y < clipped.y + clipped.h; ++y)
        if (rows[y] & bits)
            return true;
    return false;
}

bool CellMask::any(const CellMask &other) const {
    for (u32 y = 0; y < vramHeight; ++y)
        if (rows[y] & other.rows[y])
            return true;
    return false;
}

bool CellMask::all(const VramRect &rect) const {
    const VramRect clipped = clipRect(rect);
    if (!clipped.w || !clipped.h)
        return true;
    const u64 bits = getCellBits(clipped);
    for (s32 y = clipped.y; y < clipped.y + clipped.h; ++y)
        if ((rows[y] & bits) != bits)
            return false;
    return true;
}

void CellMask::setInside(const VramRect &rect) {
    const VramRect clipped = clipRect(rect);
    const s32 left = (clipped.x + 15) / 16 * 16, right = (clipped.x + clipped.w) / 16 * 16;
    if (clipped.h && left < right)
        set({left, clipped.y, right - left, clipped.h});
}

CellMask &CellMask::operator|=(const CellMask &other) {
    for (u32 y = 0; y < vramHeight; ++y)
        rows[y] |= other.rows[y];
    return *this;
}

Renderer::Renderer(Memory &memory, Gpu &gpu, Display &display, const RenderSettings &settings)
    : memory(memory), gpu(gpu), display(display), settings(settings), vram(vramPixels), redraw(std::make_unique<Redraw>()) {
    this->settings.internalScale = std::clamp(getResolvedInternalScale(settings.internalScale,
        display.windowPixelHeight.load()), 1u, maxInternalScale);
    if (this->settings.widescreen == Widescreen::automatic)
        this->settings.widescreen = display.widescreen.load();
    getGte().screenTable.setEnabled(usesScreenTable(this->settings));
    getGte().viewPercent = getViewPercent(this->settings);
    redraw->wideMargin = getWideMargin();
    if (gpu.mode != GpuMode::none) {
        gpu.addUser({[](void *self) { static_cast<Renderer *>(self)->releaseDevice(); }, nullptr, this});
        // The thread makes the GPU objects first (300 ms on dzn), while the game boots; recording waits for it.
        submitQueued = true;
        submitThread = std::thread([this] { runSubmitThread(); });
    }
}

void Renderer::runSubmitThread() {
    setThreadName("render");
    makeObjects();
    std::unique_lock hold(submitMutex);
    submitQueued = false;
    submitChanged.notify_all();
    for (;;) {
        submitChanged.wait(hold, [&] { return submitQueued || runQueued || submitStopping; });
        // Taken work first: a submit queued after it takes new work. The game records again once the work is taken.
        if (runQueued) {
            hold.unlock();
            runTakenWork();
            hold.lock();
            runQueued = false;
        } else if (submitQueued) {
            hold.unlock();
            const bool taken = takeRecording(queuedVblanks);
            hold.lock();
            submitQueued = false;
            runQueued = taken;
        } else
            return;
        submitChanged.notify_all();
    }
}

void Renderer::queueSubmitJob(std::atomic<bool> &queued) {
    {
        std::lock_guard hold(submitMutex);
        queued = true;
    }
    submitChanged.notify_all();
}

void Renderer::waitForSubmitThread() {
    if (!submitQueued.load(std::memory_order_acquire) && !runQueued.load(std::memory_order_acquire))
        return;
    std::unique_lock hold(submitMutex);
    const StallTimer timer(StallKind::submit);
    submitChanged.wait(hold, [&] { return !submitQueued && !runQueued; });
}

void Renderer::waitForRecording() {
    if (!submitQueued.load(std::memory_order_acquire))
        return;
    std::unique_lock hold(submitMutex);
    const StallTimer timer(StallKind::submit);
    submitChanged.wait(hold, [&] { return !submitQueued; });
}

void Renderer::stopSubmitThread() {
    if (!submitThread.joinable())
        return;
    {
        std::lock_guard hold(submitMutex);
        submitStopping = true;
    }
    submitChanged.notify_all();
    submitThread.join();
}

void Renderer::drawOTag(GameAddr packet) {
    waitForRecording();
    ++drawnLists;
    if (primitiveLog)
        std::fprintf(primitiveLog, "L %08x\n", packet);
    primitiveSlot = 0;
    if (keepsFrames()) {
        redraw->listStart = redraw->slot = packet;
        redraw->slotOrder = 0;
        if (KeptFrame *frame = redraw->getCurrent()) {
            ++frame->lists;
            if (!frame->view.valid && readView)
                readView(frame->view);
        }
    }
    for (u32 count = 0; packet != linkEnd; ++count) {
        if (primitiveLog && !(read32(static_cast<const u8 *>(memory.getPointer(packet, 4))) >> 24))
            primitiveSlot = packet;
        drawPacket(packet);
        const u32 link = read32(static_cast<const u8 *>(memory.getPointer(packet, 4))) & linkMask;
        packet = link == linkEnd ? linkEnd : memory.getLinkAddress(link);
        if (count > memory.getSection().size() / 4) {
            logError("%s: the list does not end", __func__);
            std::abort();
        }
    }
}

void Renderer::drawPacket(GameAddr packet) {
    waitForRecording();
    // The tag's top byte is the number of GP0 words after it; an OT entry has none.
    const u32 tag = read32(static_cast<const u8 *>(memory.getPointer(packet, 4)));
    const u32 length = tag >> 24;
    const bool keeps = keepsFrames();
    if (!length) {
        if (keeps) {
            redraw->slot = packet;
            redraw->slotOrder = 0;
        }
        return;
    }
    const auto *body = static_cast<const u32 *>(memory.getPointer(packet + 4, 4 * length));
    std::span<const u32> words(body, length);
    if (dumpWriter)
        dumpWriter->writeGp0(words);
    const ScreenTable &table = getGte().screenTable;
    const ScreenLookup screen{table.isEnabled() ? &table : nullptr,
        settings.geometryPrecision == GeometryPrecision::subpixel, settings.textureFiltering == TextureFiltering::bilinear};
    Command command;
    std::string error;
    while (!words.empty()) {
        const DrawState before = state;
        const u32 used = decodeCommand(state, words, command, error, screen);
        if (!used) {
            logError("%s: packet %08x: %s", __func__, packet, error.c_str());
            std::abort();
        }
        if (primitiveLog) {
            std::fprintf(primitiveLog, "P %llu %08x %08x %u", static_cast<unsigned long long>(drawnLists), primitiveSlot,
                packet, command.gtePoints);
            for (u32 word : words.first(used))
                std::fprintf(primitiveLog, " %08x", word);
            const u32 code = words[0] >> 24;
            if (command.gtePoints && code >= 0x20 && code < 0x40) {
                // Each vertex's point before projection, from the screen table (0 0 0 when it has none).
                const bool gouraud = code & 0x10, textured = code & 4;
                const GameAddr first = packet + 4 + 4 * static_cast<u32>(words.data() - body);
                std::fputs(" |", primitiveLog);
                for (u32 v = 0, at = 1; v < (code & 8 ? 4u : 3u); ++v) {
                    at += gouraud && v > 0;
                    const ScreenPoint *point = table.find(first + 4 * at, words[at]);
                    std::fprintf(primitiveLog, " %.2f,%.2f,%.2f", point ? point->cameraX : 0.0f,
                        point ? point->cameraY : 0.0f, point ? point->cameraZ : 0.0f);
                    at += 1 + textured;
                }
            }
            std::fputc('\n', primitiveLog);
        }
        setTexelPasses(command);
        recordCommand(command);
        if (keeps && command.kind == Command::Kind::draw && !command.vertices.empty())
            redraw->keepDraw(before, words.first(used), command, screen.table, runStart);
        words = words.subspan(used);
    }
}

void Renderer::setTexelPasses(Command &command) const {
    const VramRect &clut = command.clut;
    if (command.kind != Command::Kind::draw || !command.key.texelBlend || !clut.w ||
        clut.x + clut.w > static_cast<s32>(vramWidth) || shadowStaleCells.any(clut))
        return;
    bool blended = false, opaque = false;
    for (u16 word : std::span(&vram[clut.y * vramWidth + clut.x], clut.w)) {
        blended |= word >> 15 != 0;
        opaque |= word != 0 && word >> 15 == 0;
    }
    if (blended && opaque)
        return;
    command.key.texelBlend = false;
    if (!blended)
        command.key.blend = Blend::opaque;
}

void Renderer::recordCommand(const Command &command) {
    waitForRecording();
    switch (command.kind) {
    case Command::Kind::none: return;
    case Command::Kind::draw: recordDraw(command); return;
    case Command::Kind::fill: {
        const VramRect rect = clipRect(command.rect);
        if (rect.w && rect.h)
            recordFill(rect, command.color);
        return;
    }
    case Command::Kind::copy: copyImage(command.source, command.rect.x, command.rect.y); return;
    }
}

DrawParts getDrawParts(std::span<const DrawVertex> vertices) {
    DrawParts parts = 0;
    for (const DrawVertex &vertex : vertices) {
        if ((vertex.flags & vertexFlags::polygon) && !(vertex.flags & vertexFlags::subpixel))
            parts |= drawParts::walk;
        if ((vertex.flags & vertexFlags::textured) && (vertex.flags & vertexFlags::filtered))
            parts |= drawParts::filter;
    }
    return parts;
}

void Renderer::submitPresent() {
    if (entries.empty() || entries.back().kind != Entry::Kind::present || !display.hasSlots())
        return;
    waitForSubmitThread();
    if (!submitThread.joinable()) {
        submit(false);
        return;
    }
    // The render thread waits for the window's present and runs the work; the game records the next frame meanwhile.
    bool taken = false;
    {
        const StallTimer timer(StallKind::submit);
        taken = takeRecording(display.vblanks.load(std::memory_order_relaxed));
    }
    if (taken)
        queueSubmitJob(runQueued);
}

bool Renderer::takeRecording(u32 vblanks) {
    if (entries.empty())
        return false;
    std::shared_lock device = lockDevice();
    if (!device)
        return false;
    try {
        takeWork(false, vblanks);
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
        dropCommands();
        dropWork();
        return false;
    }
    return true;
}

void Renderer::recordDraw(const Command &command) {
    submitPresent();
    culled += command.culled;
    points += command.points;
    gtePoints += command.gtePoints;
    if (!command.vertices.empty() && (command.vertices[0].flags & vertexFlags::filtered))
        ++filteredPrimitives;
    if (command.vertices.empty())
        return;
    if (state.checkMask) {
        logError("%s: drawing with the mask check is not implemented", __func__);
        std::abort();
    }
    ++primitives;
    // Cells, not tiles, decide: CLUTs share tiles with the framebuffer above them.
    if (command.page.w && (sampleStaleCells.any(command.page) || sampleStaleCells.any(command.clut))) {
        const TileMask stale = (getTiles(command.page) | getTiles(command.clut)) & sampleStale;
        if (stale.any()) {
            Entry refresh;
            refresh.kind = Entry::Kind::refresh;
            refresh.tiles = stale;
            entries.push_back(refresh);
            sampleStale &= ~stale;
            recordSampleChange(sampleStaleCells.takeTiles(stale));
            runStart = static_cast<u32>(entries.size());
        }
    }
    addDraw(command.vertices, command.key, command.bounds);
    if (command.page.w) {
        submitRecord.sampleReads.set(command.page);
        submitRecord.sampleReads.set(command.clut);
    }
    shadowStaleCells.set(command.bounds);
}

void Renderer::addDraw(std::span<const DrawVertex> drawn, const DrawKey &key, const VramRect &bounds) {
    // The latest draw entry it can share whose later entries it does not overlap, so moving it there keeps the order
    // of each pixel's writes. A two pass primitive (isTwoPass) may not join an entry that holds its pixels already.
    const bool clipped = isClipped(drawn, key.area);
    u32 target = static_cast<u32>(entries.size());
    for (u32 i = target; i-- > runStart;) {
        const bool overlaps = intersects(entries[i].bounds, bounds);
        if (canShareDraw(entries[i].key, key) && (entries[i].key.area == key.area || !(entries[i].clipped || clipped)) &&
            !(isTwoPass(key) && overlaps)) {
            target = i;
            break;
        }
        if (overlaps)
            break;
    }
    if (target == entries.size()) {
        Entry draw;
        draw.first = static_cast<u32>(vertices.size());
        draw.key = key;
        draw.key.blend = getPipelineBlend(key.blend);
        entries.push_back(draw);
    }
    Entry &entry = entries[target];
    entry.key.area = getUnion(entry.key.area, key.area);
    entry.bounds = getUnion(entry.bounds, bounds);
    entry.clipped |= clipped;
    const u32 first = static_cast<u32>(vertices.size());
    vertices.insert(vertices.end(), drawn.begin(), drawn.end());
    setDrawState(std::span(vertices).subspan(first), key);
    if (!vertexRuns.empty() && vertexRuns.back().entry == target)
        vertexRuns.back().count += static_cast<u32>(drawn.size());
    else {
        verticesSplit |= entry.count != 0;
        vertexRuns.push_back({target, first, static_cast<u32>(drawn.size())});
    }
    entry.count += static_cast<u32>(drawn.size());
    entry.parts |= getDrawParts(drawn);
    // A blend over pixels this submit did not fill would blend again over its own output when repeated.
    if ((key.blend != Blend::opaque || key.texelBlend) && !submitFilled.all(bounds))
        submitRecord.repeatable = false;
    recordWrite(bounds);
    sampleStale |= getTiles(bounds);
    sampleStaleCells.set(bounds);
}

void Renderer::sortVertices() {
    if (verticesSplit) {
        std::ranges::stable_sort(vertexRuns, {}, &VertexRun::entry);
        std::vector<DrawVertex> sorted;
        sorted.reserve(vertices.size());
        u32 last = ~0u;
        for (const VertexRun &run : vertexRuns) {
            if (run.entry != last)
                entries[run.entry].first = static_cast<u32>(sorted.size());
            last = run.entry;
            sorted.insert(sorted.end(), vertices.begin() + run.first, vertices.begin() + run.first + run.count);
        }
        vertices = std::move(sorted);
    }
    vertexRuns.clear();
    verticesSplit = false;
}

void Renderer::recordFill(const VramRect &rect, u16 color) {
    submitPresent();
    for (s32 y = 0; y < rect.h; ++y)
        std::fill_n(&vram[(rect.y + y) * vramWidth + rect.x], rect.w, color);
    // A flat rectangle whose raw flag keeps the 15-bit color (draw.frag.hlsl), so the GPU VRAM matches the CPU copy.
    DrawVertex corner;
    corner.x = static_cast<s16>(rect.x);
    corner.y = static_cast<s16>(rect.y);
    corner.r = static_cast<u8>((color & 0x1F) << 3);
    corner.g = static_cast<u8>((color >> 5 & 0x1F) << 3);
    corner.b = static_cast<u8>((color >> 10 & 0x1F) << 3);
    corner.flags = vertexFlags::raw;
    DrawVertex right = corner, bottom = corner, far = corner;
    right.x = far.x = static_cast<s16>(rect.x + rect.w);
    bottom.y = far.y = static_cast<s16>(rect.y + rect.h);
    const std::array<DrawVertex, 6> quad{corner, right, far, corner, far, bottom};
    DrawKey key;
    key.area = rect;
    addDraw(quad, key, rect);
    submitFilled.setInside(rect);
    if (keepsFrames()) {
        redraw->dropCopies(rect);
        if (rect.w >= keptFrameMinWidth && rect.h >= keptFrameMinHeight)
            redraw->startFrame(rect, color, runStart);
        else
            redraw->keepFill(rect, color, runStart);
    }
}

void Renderer::writeShadow(const Transfer &transfer) {
    const VramRect &rect = transfer.rect;
    switch (transfer.kind) {
    case Transfer::Kind::upload:
        for (s32 y = 0; y < rect.h; ++y)
            std::memcpy(&vram[(rect.y + y) * vramWidth + rect.x], &transfer.pixels[y * rect.w], rect.w * sizeof(u16));
        return;
    case Transfer::Kind::copy: {
        // A copy of pixels the CPU copy does not hold leaves the destination stale too.
        if (shadowStaleCells.any(transfer.source))
            shadowStaleCells.set(rect);
        std::vector<u16> source(static_cast<std::size_t>(rect.w) * rect.h);
        for (s32 y = 0; y < rect.h; ++y)
            std::memcpy(&source[y * rect.w], &vram[(transfer.source.y + y) * vramWidth + transfer.source.x],
                rect.w * sizeof(u16));
        for (s32 y = 0; y < rect.h; ++y)
            std::memcpy(&vram[(rect.y + y) * vramWidth + rect.x], &source[y * rect.w], rect.w * sizeof(u16));
        return;
    }
    }
}

void Renderer::recordTransfer(Transfer &&transfer) {
    submitPresent();
    if (transfer.kind == Transfer::Kind::copy) {
        submitRecord.vramReads.set(transfer.source);
        submitReadCells.set(transfer.source);
    }
    recordWrite(transfer.rect);
    submitFilled.setInside(transfer.rect);
    writeShadow(transfer);
    sampleStale |= getTiles(transfer.rect);
    Entry entry;
    entry.kind = Entry::Kind::transfer;
    entry.first = static_cast<u32>(transfers.size());
    entries.push_back(entry);
    // A copy goes through the sample copy, which then holds the source as VRAM does.
    if (transfer.kind == Transfer::Kind::copy)
        recordSampleChange(sampleStaleCells.take(transfer.source));
    sampleStaleCells.set(transfer.rect);
    if (keepsFrames()) {
        redraw->spoil(transfer.rect);
        if (transfer.kind == Transfer::Kind::copy) {
            transfer.wideRect = redraw->addCopy(transfer.source, transfer.rect);
            if (transfer.wideRect.w > 0)
                transfer.wideSerial = redraw->serial;
        } else {
            redraw->dropCopies(transfer.rect);
        }
    }
    transfers.push_back(std::move(transfer));
    runStart = static_cast<u32>(entries.size());
}

void Renderer::clearImage(const VramRect &rect, u32 color) {
    waitForRecording();
    if (dumpWriter)
        dumpWriter->writeFill(rect, color);
    const VramRect clipped = clipRect(rect);
    if (clipped.w && clipped.h)
        recordFill(clipped, getPixel(color));
}

void Renderer::loadImage(const VramRect &rect, std::span<const u16> pixels) {
    waitForRecording();
    if (state.setMask || state.checkMask) {
        logError("%s: an upload with mask bits set is not implemented", __func__);
        std::abort();
    }
    if (dumpWriter)
        dumpWriter->writeUpload(rect, pixels);
    Transfer transfer;
    transfer.kind = Transfer::Kind::upload;
    transfer.rect = clipRect(rect);
    if (!transfer.rect.w || !transfer.rect.h)
        return;
    transfer.pixels.resize(static_cast<std::size_t>(transfer.rect.w) * transfer.rect.h);
    for (s32 y = 0; y < transfer.rect.h; ++y)
        std::memcpy(&transfer.pixels[y * transfer.rect.w],
            &pixels[(transfer.rect.y - rect.y + y) * rect.w + transfer.rect.x - rect.x], transfer.rect.w * sizeof(u16));
    recordTransfer(std::move(transfer));
}

void Renderer::moveImage(const VramRect &source, s32 x, s32 y) {
    waitForRecording();
    if (dumpWriter)
        dumpWriter->writeCopy(source, x, y);
    copyImage(source, x, y);
}

void Renderer::copyImage(const VramRect &source, s32 x, s32 y) {
    if (state.setMask || state.checkMask) {
        logError("%s: a copy with mask bits set is not implemented", __func__);
        std::abort();
    }
    // Both rectangles clipped to VRAM, at the same size. A copy onto itself changes nothing (the game moves 2x1 at
    // 0,0 each frame).
    const s32 dx = x - source.x, dy = y - source.y;
    if (!dx && !dy)
        return;
    const VramRect from = clipRect(source), to = clipRect({from.x + dx, from.y + dy, from.w, from.h});
    Transfer transfer;
    transfer.kind = Transfer::Kind::copy;
    transfer.source = {to.x - dx, to.y - dy, to.w, to.h};
    transfer.rect = to;
    if (to.w && to.h)
        recordTransfer(std::move(transfer));
}

void Renderer::storeImage(const VramRect &rect, std::span<u16> pixels) {
    waitForSubmitThread();
    if (dumpWriter)
        dumpWriter->writeStore(rect);
    const VramRect clipped = clipRect(rect);
    if (clipped.w && clipped.h && shadowStaleCells.any(clipped)) {
        if (gpu.mode == GpuMode::none)
            logWarning("%s: no GPU device: %d,%d %dx%d has drawn pixels", __func__, rect.x, rect.y, rect.w, rect.h);
        logDebug("readback %d,%d %dx%d", clipped.x, clipped.y, clipped.w, clipped.h);
        submit(true, clipped);
    }
    for (s32 y = 0; y < clipped.h; ++y)
        std::memcpy(&pixels[(clipped.y - rect.y + y) * rect.w + clipped.x - rect.x],
            &vram[(clipped.y + y) * vramWidth + clipped.x], clipped.w * sizeof(u16));
}

bool Renderer::takeVramSnapshot(std::vector<u16> &cpuCopy, CellMask &staleCells) {
    waitForSubmitThread();
    if (gpu.mode == GpuMode::none || dumpWriter)
        return false;
    submitPresent();
    Entry entry;
    entry.kind = Entry::Kind::snapshotTake;
    entries.push_back(entry);
    runStart = static_cast<u32>(entries.size());
    submitRecord.repeatable = false;
    cpuCopy = vram;
    staleCells = shadowStaleCells;
    return true;
}

bool Renderer::restoreVramSnapshot(std::span<const u16> cpuCopy, const CellMask &staleCells) {
    waitForSubmitThread();
    // Runs the recorded take, if it is still waiting.
    submit(false);
    if (!snapshotTexture)
        return false;
    submitPresent();
    const VramRect all{0, 0, vramWidth, vramHeight};
    recordWrite(all);
    submitFilled.setInside(all);
    std::ranges::copy(cpuCopy, vram.begin());
    shadowStaleCells = staleCells;
    sampleStale |= getTiles(all);
    Entry entry;
    entry.kind = Entry::Kind::snapshotRestore;
    entries.push_back(entry);
    runStart = static_cast<u32>(entries.size());
    sampleStaleCells.set(all);
    submitRecord.repeatable = false;
    if (keepsFrames()) {
        redraw->spoil(all);
        redraw->dropCopies(all);
    }
    return true;
}

std::vector<u16> Renderer::readVram(const VramRect &rect) {
    waitForSubmitThread();
    const VramRect clipped = clipRect(rect);
    if (clipped.w && clipped.h && shadowStaleCells.any(clipped)) {
        logDebug("readback %d,%d %dx%d", clipped.x, clipped.y, clipped.w, clipped.h);
        submit(true, clipped);
    }
    std::vector<u16> pixels(static_cast<std::size_t>(clipped.w) * clipped.h);
    for (s32 y = 0; y < clipped.h; ++y)
        std::memcpy(&pixels[y * clipped.w], &vram[(clipped.y + y) * vramWidth + clipped.x], clipped.w * sizeof(u16));
    return pixels;
}

void Renderer::setDisplay(const DisplayState &next) {
    waitForRecording();
    if (dumpWriter)
        dumpWriter->writeDisplay(next);
    displayState = next;
    VramRect shown = next.rect;
    if (next.rgb24)
        shown.w = shown.w * 3 / 2;
    submitReadCells.set(shown);
    u64 frame = 0;
    if (keepsFrames())
        if (const KeptFrame *kept = redraw->getCurrent(); kept && kept->clean && kept->area.x <= next.rect.x &&
            kept->area.y <= next.rect.y && next.rect.x + next.rect.w <= kept->area.x + kept->area.w &&
            next.rect.y + next.rect.h <= kept->area.y + kept->area.h)
            frame = kept->serial;
    // PutDispEnv and SetDispMask come in pairs: one present shows both.
    if (!entries.empty() && entries.back().kind == Entry::Kind::present) {
        entries.back().display = next;
        entries.back().frame = frame;
        return;
    }
    Entry present;
    present.kind = Entry::Kind::present;
    present.display = next;
    present.frame = frame;
    entries.push_back(present);
    runStart = static_cast<u32>(entries.size());
}

void Renderer::drawSync() {
    // Queued behind taken work that may still wait for the window's present.
    waitForRecording();
    if (submitThread.joinable()) {
        queuedVblanks = display.vblanks.load(std::memory_order_relaxed);
        queueSubmitJob(submitQueued);
    } else
        submit(false);
    applyRequestedSettings();
    ScreenTable &table = getGte().screenTable;
    table.setEnabled(usesScreenTable(settings));
    getGte().viewPercent = getViewPercent(settings);
    if (primitives != tablePrimitives) {
        tablePrimitives = primitives;
        ++table.frame;
    }
}

void Renderer::requestSettings(const RenderSettings &next) {
    std::lock_guard hold(requestMutex);
    requested = next;
}

void Renderer::applyRequestedSettings() {
    RenderSettings next;
    {
        std::lock_guard hold(requestMutex);
        if (!requested)
            return;
        next = *requested;
        requested.reset();
    }
    waitForSubmitThread();
    next.internalScale = std::clamp(getResolvedInternalScale(next.internalScale, display.windowPixelHeight.load()),
        1u, maxInternalScale);
    if (next.widescreen == Widescreen::automatic)
        next.widescreen = display.widescreen.load();
    if (next == settings)
        return;
    logInfo("renderer: internal scale %u, dithering %s, geometry %s, textures %s, interpolation %s, width %u", next.internalScale,
        next.dithering == Dithering::original ? "original" : "off",
        next.geometryPrecision == GeometryPrecision::original ? "original" : "subpixel",
        next.textureFiltering == TextureFiltering::nearest ? "nearest" : "bilinear", next.frameInterpolation ? "on" : "off",
        getScreenWidth(next.widescreen));
    bool made = false;
    {
        std::shared_lock device(gpu.deviceMutex);
        made = vramTexture != nullptr;
    }
    if (!made) {
        settings = next;
        resetRedraw();
        return;
    }
    submit(true);
    {
        std::shared_lock device(gpu.deviceMutex);
        releaseObjects();
    }
    // The redraw targets go with the objects, so the kept frames start again.
    settings = next;
    resetRedraw();
    Transfer transfer;
    transfer.kind = Transfer::Kind::upload;
    transfer.rect = {0, 0, vramWidth, vramHeight};
    transfer.pixels = vram;
    recordTransfer(std::move(transfer));
}

void Renderer::resetRedraw() {
    submitHistory = {};
    wideHashes = {};
    redraw = std::make_unique<Redraw>();
    redraw->wideMargin = getWideMargin();
}

s32 Renderer::getWideMargin() const {
    return static_cast<s32>(getScreenWidth(settings.widescreen) - screenWidth) / 2;
}

s32 Renderer::getWideHudMargin() const {
    const u32 width = getScreenWidth(settings.widescreen);
    const s32 hidden = (static_cast<s32>(width) - getShownSize(getOverscanCrop(), width).x) / 2;
    return std::max(getWideMargin() - hidden, 0);
}

// Set again each frame the map is drawn: a call for a range or anchor already given replaces it.
void Renderer::addWideRange(GameAddr start, u32 size) {
    waitForRecording();
    if (!keepsFrames())
        return;
    auto &ranges = redraw->nextMap.ranges;
    if (std::ranges::find(ranges, std::pair{start, start + size}) == ranges.end())
        ranges.emplace_back(start, start + size);
}

void Renderer::addWideDraws(GameAddr anchor, std::span<const u32> words) {
    waitForRecording();
    if (!keepsFrames())
        return;
    auto &draws = redraw->nextMap.draws;
    auto found = std::ranges::find(draws, anchor, &std::pair<GameAddr, std::vector<u32>>::first);
    if (found == draws.end())
        found = draws.insert(draws.end(), {anchor, {}});
    found->second.assign(words.begin(), words.end());
}

void Renderer::addWideSpreadRange(GameAddr start, u32 size) {
    waitForRecording();
    if (!keepsFrames())
        return;
    auto &ranges = redraw->nextMap.spreadRanges;
    if (std::ranges::find(ranges, std::pair{start, start + size}) == ranges.end())
        ranges.emplace_back(start, start + size);
    redraw->nextMap.margin = getWideMargin();
}

void Renderer::addWidePanel(GameAddr start, u32 size) {
    waitForRecording();
    if (!keepsFrames())
        return;
    auto &panels = redraw->nextMap.panels;
    if (std::ranges::none_of(panels, [&](const WidePanel &panel) { return panel.start == start; }))
        panels.push_back({.start = start, .end = start + size, .placed = false, .shift = 0, .bounds = {}});
    redraw->nextMap.margin = getWideMargin();
    redraw->nextMap.hudMargin = getWideHudMargin();
}

void Renderer::addWideFrameRange(GameAddr start, u32 size, s32 inset) {
    waitForRecording();
    if (!keepsFrames())
        return;
    auto &ranges = redraw->nextMap.frameRanges;
    if (std::ranges::find(ranges, std::pair{start, start + size}) == ranges.end())
        ranges.emplace_back(start, start + size);
    redraw->nextMap.margin = getWideMargin();
    redraw->nextMap.hudMargin = getWideHudMargin();
    redraw->nextMap.frameInset = inset;
}

bool Renderer::keepsFrames() const {
    return settings.frameInterpolation || settings.widescreen != Widescreen::off;
}

void writeVram(Renderer &renderer, const std::string &path) {
    const std::vector<u16> pixels = renderer.readVram({0, 0, vramWidth, vramHeight});
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file || std::fwrite(pixels.data(), sizeof(u16), pixels.size(), file) != pixels.size()) {
        logError("%s: can't write %s", __func__, path.c_str());
        std::abort();
    }
    std::fclose(file);
}
}
