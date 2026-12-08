// Polygons the libgs draw functions drop near the camera, clipped and drawn for widescreen. GsTMDfastTG3L, TG4L and
// their fog variants skip a polygon whose RTPT or RTPS sets the GTE FLAG error bit (a vertex behind or right in front
// of the camera); the wide picture shows those polygons beside the lower HUD.
#include "game.h"
#include "gte.h"
#include "runtime.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace smt {
namespace {
/// GTE data and control registers by their index in Gte::registers.
enum GteRegister : u32 {
    vxy0 = 0,
    rgbc = 6,
    sxy2 = 14,
    sz3 = 19,
    rgb0 = 20,
    mac0 = 24,
    rotation = 32,
    translation = 37,
    offsetX = 56,
    offsetY = 57,
    zScale3 = 61,
    zScale4 = 62,
    flag = 63,
};

/// The command words GsTMDfast* issue.
constexpr u32 rtpt = 0x280030;
constexpr u32 rtps = 0x180001;
constexpr u32 nclip = 0x1400006;
constexpr u32 nccs = 0x108041B;
constexpr u32 ncct = 0x118043F;
constexpr u32 ncds = 0xE80413;
constexpr u32 ncdt = 0xF80416;

/// TMD polygon layouts: words from the polygon's start.
constexpr u32 triangleSize = 0x1C, quadSize = 0x24;
constexpr u32 triangleIndices = 16, quadIndices = 20;
constexpr u32 uvWords = 4;
constexpr u32 gt3Size = 0x28, gt3Words = 9;
constexpr u8 gt3Code = 0x34;
constexpr u8 codeFlags = 0x03;  ///< raw texture and semi transparency

/// The clip region past the screen centre in pixels: polygons stay inside the GPU's 1023 x 511 limit.
constexpr double guardX = 480, guardY = 240;
constexpr u32 maxPoints = 4 + 5;
/// Where hidden pieces' points go: off screen, so the frame draws nothing of them.
constexpr u32 hiddenWord = 0xFC00FC00;  // x -1024, y -1024
/// The near plane in camera units, far nearer than the GTE's H / 2: the guard band bounds what it lets through.
constexpr double nearZ = 16;

enum ClipKind : u32 { quadBit = 1, fogBit = 2 };

struct Point {
    double x, y, z;       ///< camera space
    double u, v;
    double r, g, b;
    s32 original = -1;    ///< the polygon's vertex it is, or -1 for a point on a clipped edge
};

struct Vertex {
    double x, y, z;
    u32 word, sz;
    ScreenPoint screen;
    bool projected;  ///< RTPS gave its screen point without an error
};

u32 &getWord(GameAddr address, u32 offset = 0) { return at<u32>(address + offset); }

/// The polygon's colours as GsTMDfast* light them, its vertices already through RTPT (and RTPS for a quad): the fog
/// variants mix with IR0 of the last vertex, the quad's first colour takes the fourth normal's X and Y.
std::array<u32, 4> lightPolygon(Gte &gte, GameAddr normals, const std::array<u32, 4> &normalIndex, bool quad, bool fog,
    u32 colour) {
    const auto normal = [&](u32 i, u32 half) { return getWord(normals + normalIndex[i] * 8, 4 * half); };
    std::array<u32, 4> colours{};
    gte.writeData(rgbc, colour);
    if (quad) {
        gte.writeData(vxy0, normal(3, 0));
        gte.writeData(vxy0 + 1, normal(3, 1));
        gte.execute(fog ? ncds : nccs);
        colours[3] = gte.readData(rgb0 + 2);
        gte.writeData(vxy0 + 1, normal(0, 1));
    } else {
        gte.writeData(vxy0, normal(0, 0));
        gte.writeData(vxy0 + 1, normal(0, 1));
    }
    for (u32 i = 1; i < 3; ++i) {
        gte.writeData(vxy0 + 2 * i, normal(i, 0));
        gte.writeData(vxy0 + 2 * i + 1, normal(i, 1));
    }
    gte.execute(fog ? ncdt : ncct);
    for (u32 i = 0; i < 3; ++i)
        colours[i] = gte.readData(rgb0 + i);
    return colours;
}

/// Sutherland-Hodgman against `inside(point) >= 0`, attributes interpolated along the cut edges.
template <typename Inside>
u32 clipPolygon(const std::array<Point, maxPoints> &in, u32 count, std::array<Point, maxPoints> &out, Inside inside) {
    u32 n = 0;
    for (u32 i = 0; i < count; ++i) {
        const Point &a = in[i], &b = in[(i + 1) % count];
        const double da = inside(a), db = inside(b);
        if (da >= 0)
            out[n++] = a;
        if ((da >= 0) != (db >= 0)) {
            const double t = da / (da - db);
            const auto mix = [t](double p, double q) { return p + (q - p) * t; };
            out[n++] = {mix(a.x, b.x), mix(a.y, b.y), mix(a.z, b.z), mix(a.u, b.u), mix(a.v, b.v), mix(a.r, b.r),
                mix(a.g, b.g), mix(a.b, b.b), -1};
        }
    }
    return n;
}

u32 getChannel(double value) { return static_cast<u32>(std::clamp(std::lround(value), 0l, 255l)); }

class NearClip {
public:
    /// Hidden pieces go from `hiddenPacket` to `hiddenEnd`; none with frame interpolation off.
    NearClip(Gte &gte, u32 kind, GameAddr vertices, GameAddr normals, GameAddr hiddenPacket, GameAddr hiddenEnd) :
        gte(gte), quad(kind & quadBit), fog(kind & fogBit),
        hidden(getRuntime().renderer.settings.frameInterpolation), vertices(vertices), normals(normals),
        hiddenPacket(hiddenPacket), hiddenEnd(hiddenEnd) {
        h = gte.getViewDistance();
        centreX = static_cast<s32>(gte.readControl(offsetX - 32)) / 65536.0;
        centreY = static_cast<s32>(gte.readControl(offsetY - 32)) / 65536.0;
    }

    /// Adds polygon `polygon`'s visible part as GT3 packets when the game dropped it on a FLAG error.
    GameAddr addPolygon(GameAddr polygon, GameAddr packet, GameAddr packetEnd, GameAddr ot, s32 shift, u32 semitrans) {
        const u32 corners = quad ? 4 : 3;
        std::array<u32, 4> vertexIndex{}, normalIndex{};
        for (u32 i = 0; i < corners; ++i) {
            const u32 word = getWord(polygon, (quad ? quadIndices : triangleIndices) + 4 * i);
            vertexIndex[i] = word >> 16;
            normalIndex[i] = word & 0xFFFF;
        }
        if (!isDropped(vertexIndex, corners))
            return packet;
        const u32 code = static_cast<u32>(static_cast<s32>(at<s8>(polygon + 3)) | semitrans << 1) << 24;
        const std::array<u32, 4> colours = lightPolygon(gte, normals, normalIndex, quad, fog, code | 0x808080);
        std::array<Vertex, 4> corner{};
        for (u32 i = 0; i < corners; ++i)
            corner[i] = transform(vertexIndex[i]);
        // Corners in order around the polygon: a quad's are 0 1 3 2.
        static constexpr std::array<u32, 4> around{0, 1, 3, 2};
        std::array<Point, maxPoints> points{};
        for (u32 k = 0; k < corners; ++k) {
            const u32 i = quad ? around[k] : k;
            const u32 uv = getWord(polygon, uvWords + 4 * i);
            const Vertex &c = corner[i];
            points[k] = {c.x, c.y, c.z, static_cast<double>(uv & 0xFF), static_cast<double>(uv >> 8 & 0xFF),
                static_cast<double>(colours[i] & 0xFF), static_cast<double>(colours[i] >> 8 & 0xFF),
                static_cast<double>(colours[i] >> 16 & 0xFF), static_cast<s32>(i)};
        }
        for (const Point &p : points)
            if (p.original >= 0 && p.z > 0xFFFF)
                return packet;  // far: the game's far limit stays
        std::array<Point, maxPoints> front{};
        const u32 count = clipPolygon(points, corners, front, [&](const Point &p) { return p.z - nearZ; });
        const auto maxX = [&](const Point &p) { return guardX * p.z - h * p.x; };
        const auto minX = [&](const Point &p) { return guardX * p.z + h * p.x; };
        const auto maxY = [&](const Point &p) { return guardY * p.z - h * p.y; };
        const auto minY = [&](const Point &p) { return guardY * p.z + h * p.y; };
        const auto addPart = [&](const std::array<Point, maxPoints> &from, u32 n, bool shown, const auto &...planes) {
            std::array<Point, maxPoints> part = from, clipped{};
            ((n = clipPolygon(part, n, clipped, planes), part = clipped), ...);
            if (shown)
                packet = addPieces(part, n, true, corner, polygon, code, packet, packetEnd, ot, shift);
            else
                hiddenPacket = addPieces(part, n, false, corner, polygon, code, hiddenPacket, hiddenEnd, ot, shift);
        };
        addPart(front, count, true, maxX, minX, maxY, minY);
        // Frame interpolation draws this frame's 3D again from cameras between this frame's and the last, which see
        // past the guard band. The rest goes in as hidden pieces: off screen, their points in the table.
        if (hidden && isFacing(points)) {
            addPart(front, count, false, [&](const Point &p) { return -minY(p); });
            addPart(front, count, false, [&](const Point &p) { return -maxY(p); });
            addPart(front, count, false, [&](const Point &p) { return -minX(p); }, maxY, minY);
            addPart(front, count, false, [&](const Point &p) { return -maxX(p); }, maxY, minY);
        }
        return packet;
    }

    GameAddr getHiddenPacket() const { return hiddenPacket; }

private:
    Gte &gte;
    bool quad, fog, hidden;
    GameAddr vertices, normals;
    GameAddr hiddenPacket, hiddenEnd;
    double h = 0, centreX = 0, centreY = 0;

    /// Adds the clipped polygon `part` of `polygon` as GT3 packets sorted at its mean depth; hidden ones off screen.
    GameAddr addPieces(const std::array<Point, maxPoints> &part, u32 count, bool shown,
        const std::array<Vertex, 4> &corner, GameAddr polygon, u32 code, GameAddr packet, GameAddr packetEnd,
        GameAddr ot, s32 shift) {
        if (count < 3)
            return packet;
        const u32 corners = quad ? 4 : 3;
        std::array<Vertex, maxPoints> screen{};
        u32 szSum = 0;
        for (u32 k = 0; k < count; ++k) {
            const Point &p = part[k];
            screen[k] = shown && p.original >= 0 && corner[p.original].projected ? corner[p.original] : project(p);
            szSum += screen[k].sz;
        }
        if (shown) {
            double area = 0;
            for (u32 k = 0; k < count; ++k) {
                const ScreenPoint &a = screen[k].screen, &b = screen[(k + 1) % count].screen;
                area += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
            }
            if (area <= 0)
                return packet;
        }
        // OTZ as AVSZ3 or AVSZ4 gives it, from the mean depth of the clipped polygon.
        const u32 zScale = gte.readControl((quad ? zScale4 : zScale3) - 32) & 0xFFFF;
        const s64 average = s64{static_cast<s16>(zScale)} * corners * szSum / count;
        const u32 otz = static_cast<u32>(std::clamp<s64>(average >> 12, 0, 0xFFFF));
        const GameAddr entry = getWord(ot, 4) + ((otz - getWord(ot, 8)) >> (shift & 31) & 0xFFFF) * 4;
        const u32 clut = getWord(polygon, uvWords) & 0xFFFF0000u;
        const u32 tpage = getWord(polygon, uvWords + 4) & 0xFFFF0000u;
        const u32 gpuCode = (gt3Code | (code >> 24 & codeFlags)) << 24;
        for (u32 k = 1; k + 1 < count; ++k) {
            if (packet + gt3Size > packetEnd)
                break;
            const std::array<u32, 3> fan{0, k, k + 1};
            for (u32 j = 0; j < 3; ++j) {
                const Point &p = part[fan[j]];
                const Vertex &v = screen[fan[j]];
                const u32 colour = getChannel(p.r) | getChannel(p.g) << 8 | getChannel(p.b) << 16;
                const u32 uv = getChannel(p.u) | getChannel(p.v) << 8;
                getWord(packet, 4 + 12 * j) = colour | (j ? code : gpuCode);
                ScreenPoint point = v.screen;
                // A hidden piece is a one pixel triangle, so the GPU keeps it.
                point.word = shown ? v.word : hiddenWord + (j == 1 ? 1 : j == 2 ? 0x10000 : 0);
                getWord(packet, 8 + 12 * j) = point.word;
                getWord(packet, 12 + 12 * j) = uv | (j == 0 ? clut : j == 1 ? tpage : 0);
                if (gte.screenTable.isEnabled())
                    gte.screenTable.store(packet + 8 + 12 * j, point);
            }
            u32 &link = getWord(entry);
            getWord(packet) = gt3Words << 24 | (link & 0xFFFFFF);
            link = (link & 0xFF000000u) | (packet & 0xFFFFFF);
            packet += gt3Size;
        }
        return packet;
    }

    void loadVertex(u32 slot, u32 index) {
        gte.writeData(vxy0 + 2 * slot, getWord(vertices + index * 8));
        gte.writeData(vxy0 + 2 * slot + 1, getWord(vertices + index * 8, 4));
    }

    /// The game's test: RTPT's FLAG, then NCLIP, then the quad's RTPS FLAG. Leaves IR0 as the game's lighting wants.
    bool isDropped(const std::array<u32, 4> &vertexIndex, u32 corners) {
        for (u32 i = 0; i < 3; ++i)
            loadVertex(i, vertexIndex[i]);
        gte.execute(rtpt);
        const bool flagged = gte.readControl(flag - 32) & gteFlag::error;
        if (!flagged) {
            gte.execute(nclip);
            if (static_cast<s32>(gte.readData(mac0)) <= 0)
                return false;
        }
        if (corners == 4) {
            loadVertex(0, vertexIndex[3]);
            gte.execute(rtps);
            return flagged || (gte.readControl(flag - 32) & gteFlag::error);
        }
        return flagged;
    }

    /// Camera space position and, when RTPS projects it without an error, the GTE's screen point and depth.
    Vertex transform(u32 index) {
        const GameAddr v = vertices + index * 8;
        const s64 x = at<s16>(v), y = at<s16>(v + 2), z = at<s16>(v + 4);
        std::array<double, 3> c{};
        for (u32 n = 0; n < 3; ++n) {
            const auto m = [&](u32 col) {
                const u32 k = n * 3 + col;
                return s64{static_cast<s16>(gte.readControl(rotation - 32 + k / 2) >> (k % 2 * 16))};
            };
            const s64 t = static_cast<s32>(gte.readControl(translation - 32 + n));
            c[n] = static_cast<double>((t << 12) + m(0) * x + m(1) * y + m(2) * z) / 4096.0;
        }
        Vertex out{c[0], c[1], c[2], 0, 0, {}, false};
        if (c[2] < nearZ)
            return out;
        loadVertex(0, index);
        gte.execute(rtps);
        out.projected = !(gte.readControl(flag - 32) & gteFlag::error);
        out.word = gte.readData(sxy2);
        out.sz = gte.readData(sz3) & 0xFFFF;
        if (gte.screenTable.isEnabled())
            out.screen = gte.screenPoints[2];
        else
            out.screen = {out.word, static_cast<float>(static_cast<s16>(out.word)),
                static_cast<float>(static_cast<s16>(out.word >> 16))};
        return out;
    }

    /// Whether the polygon faces the camera, as a positive screen area says for one in front of it.
    static bool isFacing(const std::array<Point, maxPoints> &p) {
        const double x = p[1].y * p[2].z - p[1].z * p[2].y, y = p[1].z * p[2].x - p[1].x * p[2].z,
                     z = p[1].x * p[2].y - p[1].y * p[2].x;
        return p[0].x * x + p[0].y * y + p[0].z * z > 0;
    }

    /// A point on a clipped edge projected as RTPS would.
    Vertex project(const Point &p) const {
        const double sx = centreX + p.x * h / p.z, sy = centreY + p.y * h / p.z;
        const u32 word = getRtpsWord(p.x, p.y, p.z, static_cast<u16>(h), static_cast<s32>(gte.readControl(offsetX - 32)),
            static_cast<s32>(gte.readControl(offsetY - 32)));
        Vertex out{p.x, p.y, p.z, word, static_cast<u32>(std::clamp(std::lround(p.z), 0l, 0xFFFFl)), {}, true};
        out.screen = {out.word, static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(p.x),
            static_cast<float>(p.y), static_cast<float>(p.z)};
        return out;
    }
};
}
}

/// The hidden pieces' packets: their screen points each get a table entry, so other packets' points never move them.
extern "C" void smtSetNearHiddenArea(smt::u32 area, smt::u32 size) { smt::getGte().screenTable.setRange(area, size); }

/// Clips and draws the polygons of one GsTMDfastTG3L/TG4L(FG) group that the GTE's FLAG dropped; returns the packet
/// pointer after the added GT3 packets. Hidden pieces go after the packet pointer at game address `hidden`, up to
/// `hiddenEnd`. The GTE registers are as before.
extern "C" smt::u32 smtClipNearPolygons(smt::u32 polygons, smt::u32 count, smt::u32 kind, smt::u32 vertices,
    smt::u32 normals, smt::u32 packet, smt::u32 packetEnd, smt::u32 hidden, smt::u32 hiddenEnd, smt::u32 ot,
    smt::s32 shift, smt::u32 semitrans) {
    using namespace smt;
    Gte &gte = getGte();
    const std::array<u32, 64> registers = gte.registers;
    const std::array<ScreenPoint, 3> screenPoints = gte.screenPoints;
    NearClip clip(gte, kind, vertices, normals, getWord(hidden), hiddenEnd);
    const u32 size = kind & quadBit ? quadSize : triangleSize;
    for (u32 i = 0; i < count; ++i)
        packet = clip.addPolygon(polygons + i * size, packet, packetEnd, ot, shift, semitrans);
    getWord(hidden) = clip.getHiddenPacket();
    gte.registers = registers;
    gte.screenPoints = screenPoints;
    return packet;
}
