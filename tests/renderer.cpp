#include "game.h"
#include "gte.h"
#include "play.h"
#include "present.h"
#include "redraw.h"
#include "renderer.h"
#include "vblank.h"
#include <SDL3/SDL_timer.h>
#include <doctest.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <tuple>

using namespace smt;

namespace {
constexpr u32 linkEnd = 0xFFFFFF;

Command decode(DrawState &state, std::initializer_list<u32> words, u32 expectedLength) {
    Command command;
    std::string error;
    const u32 used = decodeCommand(state, {words.begin(), words.size()}, command, error);
    CHECK_MESSAGE(used == expectedLength, error);
    return command;
}

Command decode(std::initializer_list<u32> words, u32 expectedLength) {
    DrawState state;
    return decode(state, words, expectedLength);
}

// Packets written into the game heap, as the game builds them.
struct Packets {
    Memory memory;
    u32 used = 0;

    GameAddr getBase() const { return memory.getAddress(memory.getHeap().data()); }
    /// A packet whose tag links to `link`. @return its address
    GameAddr add(std::initializer_list<u32> words, u32 link = linkEnd) {
        const GameAddr address = getBase() + used;
        at<u32>(address) = static_cast<u32>(words.size()) << 24 | (link & linkMask);
        u32 offset = 4;
        for (const u32 word : words) {
            at<u32>(address + offset) = word;
            offset += 4;
        }
        used += offset;
        return address;
    }
};

// libgpu's DRAWENV, with its DR_ENV packet.
struct DrawEnv {
    s16 clip[4];
    s16 ofs[2];
    s16 tw[4];
    u16 tpage;
    u8 dtd, dfe, isbg, r0, g0, b0;
    u32 tag;
    u32 code[15];
};
static_assert(sizeof(DrawEnv) == 0x5C);

// Fills env.tag and env.code with the translated SetDrawEnv2, VRAM 1024x512 as ResetGraph leaves it.
void setDrawEnv(DrawEnv &env) {
    at<u16>(findGameAddress(0x800B5968)) = vramWidth;   // _gpu_env_w
    at<u16>(findGameAddress(0x800B596A)) = vramHeight;  // _gpu_env_h
    static u32 words[4];
    words[0] = getGameAddress(&env.tag);
    words[1] = getGameAddress(&env);
    findGameEntry("SetDrawEnv2")(words);
}
}

TEST_CASE("a semi transparent flat quad (the boot's fade)") {
    DrawState state;
    decode(state, {0xE509B0A0}, 1);
    decode(state, {0xE1000640}, 1);
    const Command command = decode(state, {0x2AFFFFFF, 0xFFBAFF60, 0xFFBA00A0, 0x00AAFF60, 0x00AA00A0}, 5);
    CHECK(command.kind == Command::Kind::draw);
    REQUIRE(command.vertices.size() == 6);
    // Triangles 1 3 2 then 0 1 2, as the PS1 splits a quad.
    CHECK(command.vertices[0].x == 320);
    CHECK(command.vertices[0].y == 240);
    CHECK(command.vertices[1].y == 480);
    CHECK(command.vertices[3].x == 0);
    CHECK(command.vertices[3].y == 240);
    CHECK(command.vertices[0].r == 0xFF);
    CHECK(command.vertices[0].flags == vertexFlags::polygon);
    CHECK(command.vertices[0].edgeY == std::array<s16, 4>{240, 480, 480, 0});
    CHECK(command.key.blend == Blend::subtract);
    CHECK_FALSE(command.key.texelBlend);
    CHECK(command.bounds == VramRect{0, 240, 321, 241});
    CHECK(command.page.w == 0);
}

TEST_CASE("the boot's sprites") {
    DrawState state;
    decode(state, {0xE1000609}, 1);
    const Command free = decode(state, {0x64808080, 0xFFFBFFD6, 0x00000000, 0x006E0054}, 4);
    REQUIRE(free.vertices.size() == 6);
    CHECK(free.vertices[0].x == -42);
    CHECK(free.vertices[0].y == -5);
    CHECK(free.vertices[2].x == 42);
    CHECK(free.vertices[2].y == 105);
    CHECK(free.vertices[2].u == 84);
    CHECK(free.vertices[2].v == 110);
    CHECK(free.vertices[0].flags == vertexFlags::textured);
    CHECK(free.page == VramRect{576, 0, 64, 256});
    CHECK(free.clut == VramRect{0, 0, 16, 1});
    CHECK(free.key.blend == Blend::opaque);
    CHECK(free.bounds == VramRect{0, 0, 43, 106});

    const Command raw = decode(state, {0x65808080, 0xFFBA0000, 0x7D400000, 0x00F000A0}, 4);
    REQUIRE(raw.vertices.size() == 6);
    CHECK(raw.vertices[0].flags == (vertexFlags::textured | vertexFlags::raw));
    CHECK(raw.vertices[0].clut == 0x7D40);
    CHECK(raw.clut == VramRect{0, 501, 16, 1});
    CHECK(raw.vertices[2].x == 160);
    CHECK(raw.vertices[2].y == 170);

    decode(state, {0xE1000629}, 1);
    const Command semi = decode(state, {0x662A2A2A, 0x005C0046, 0x7D800A0A, 0x000A000A}, 4);
    REQUIRE(semi.vertices.size() == 6);
    CHECK(semi.vertices[0].r == 0x2A);
    CHECK(semi.vertices[0].u == 10);
    CHECK(semi.vertices[0].v == 10);
    CHECK(semi.key.blend == Blend::add);
    CHECK(semi.key.texelBlend);
    CHECK(semi.bounds == VramRect{70, 92, 11, 11});
}

TEST_CASE("the boot's copy") {
    const Command copy = decode({0x80000000, 0x00000000, 0x00000000, 0x00010002}, 4);
    CHECK(copy.kind == Command::Kind::copy);
    CHECK(copy.source == VramRect{0, 0, 2, 1});
    CHECK(copy.rect == VramRect{0, 0, 2, 1});
}

TEST_CASE("fill rounds x and w to 16 pixels") {
    const Command fill = decode({0x02FF0000, 0x01900021, 0x00020014}, 3);
    CHECK(fill.kind == Command::Kind::fill);
    CHECK(fill.rect == VramRect{32, 400, 32, 2});
    CHECK(fill.color == 0x7C00);
}

TEST_CASE("E1-E6 set the draw state") {
    DrawState state;
    decode(state, {0xE1003FFF}, 1);
    CHECK(state.mode == 0x3FFF);
    decode(state, {0xE20FFFFF}, 1);
    CHECK(state.window == 0xFFFFF);
    decode(state, {0xE3000000 | 240 << 10 | 16}, 1);
    CHECK(state.left == 16);
    CHECK(state.top == 240);
    decode(state, {0xE4000000 | 479 << 10 | 319}, 1);
    CHECK(state.right == 319);
    CHECK(state.bottom == 479);
    decode(state, {0xE5000000 | (0x7FF & -8) << 11 | 0x7FF}, 1);
    CHECK(state.offsetX == -1);
    CHECK(state.offsetY == -8);
    decode(state, {0xE6000003}, 1);
    CHECK(state.setMask);
    CHECK(state.checkMask);
    // NOPs.
    decode(state, {0x00000000}, 1);
    decode(state, {0x01000000}, 1);
}

TEST_CASE("every primitive code has its length") {
    for (u32 code = 0x20; code < 0x40; ++code) {
        const bool gouraud = code & 0x10, quad = code & 0x08, textured = code & 0x04;
        const u32 points = quad ? 4 : 3;
        const u32 length = 1 + points + (textured ? points : 0) + (gouraud ? points - 1 : 0);
        std::vector<u32> words(length, 0);
        words[0] = code << 24;
        DrawState state;
        Command command;
        std::string error;
        CHECK_MESSAGE(decodeCommand(state, words, command, error) == length, code);
        CHECK(decodeCommand(state, std::span<const u32>(words).first(length - 1), command, error) == 0);
    }
    for (u32 code = 0x40; code < 0x60; ++code) {
        const bool gouraud = code & 0x10, polyline = code & 0x08;
        const u32 points = polyline ? 3 : 2;
        u32 length = 1 + points + (gouraud ? points - 1 : 0);
        std::vector<u32> words(length, 0x00010001);
        words[0] = code << 24;
        if (polyline) {
            words.push_back(0x55555555);
            ++length;
        }
        DrawState state;
        Command command;
        std::string error;
        CHECK_MESSAGE(decodeCommand(state, words, command, error) == length, code);
        CHECK(command.vertices.size() == 6 * (points - 1));
    }
    for (u32 code = 0x60; code < 0x80; ++code) {
        const u32 size = code >> 3 & 3;
        const bool textured = code & 0x04;
        const u32 length = 2 + (textured ? 1 : 0) + (size == 0 ? 1 : 0);
        std::vector<u32> words(length, 0x00010001);
        words[0] = code << 24;
        DrawState state;
        Command command;
        std::string error;
        CHECK_MESSAGE(decodeCommand(state, words, command, error) == length, code);
        CHECK(command.vertices.size() == 6);
    }
}

TEST_CASE("a polygon's page word sets the draw mode page") {
    DrawState state;
    state.mode = 0x600;
    const Command command =
        decode(state, {0x2C808080, 0x00000000, 0x7D400000, 0x00000010, 0x008A1000, 0x00100000, 0x00001010, 0x00100010,
                          0x00001010},
            9);
    CHECK(state.mode == 0x68A);
    CHECK(command.page == VramRect{640, 0, 128, 256});
    CHECK(command.clut == VramRect{0, 501, 256, 1});
}

TEST_CASE("SetDrawEnv2 writes state words that decode to the DRAWENV") {
    Packets packets;
    auto &env = at<DrawEnv>(packets.getBase());
    env = {};
    env.clip[0] = 0;
    env.clip[1] = 240;
    env.clip[2] = 320;
    env.clip[3] = 240;
    env.ofs[0] = 0;
    env.ofs[1] = 240;
    env.tpage = 0x0A;
    env.dtd = 1;
    setDrawEnv(env);
    CHECK((env.tag >> 24) == 6);
    CHECK(env.code[0] == (0xE3000000 | 240 << 10));
    CHECK(env.code[1] == (0xE4000000 | 479 << 10 | 319));
    CHECK(env.code[2] == (0xE5000000 | 240 << 11));
    CHECK(env.code[3] == 0xE100020A);
    CHECK(env.code[4] == 0xE2000000);
    CHECK(env.code[5] == 0xE6000000);
    DrawState state;
    for (u32 i = 0; i < 6; ++i)
        decode(state, {env.code[i]}, 1);
    CHECK(state.left == 0);
    CHECK(state.top == 240);
    CHECK(state.right == 319);
    CHECK(state.bottom == 479);
    CHECK(state.offsetX == 0);
    CHECK(state.offsetY == 240);
    CHECK(state.mode == 0x20A);

    env.tw[0] = 16;
    env.tw[1] = 8;
    env.tw[2] = 32;
    env.tw[3] = 64;
    env.isbg = 1;
    env.r0 = 0x10;
    env.g0 = 0x20;
    env.b0 = 0x30;
    setDrawEnv(env);
    CHECK((env.tag >> 24) == 9);
    CHECK(env.code[4] == (0xE2000000 | 1 << 15 | 2 << 10 | 24 << 5 | 28));
    // The background is a fill of the clip rectangle.
    CHECK(env.code[6] == 0x02302010);
    const Command fill = decode(state, {env.code[6], env.code[7], env.code[8]}, 3);
    CHECK(fill.kind == Command::Kind::fill);
    CHECK(fill.rect == VramRect{0, 240, 320, 240});
}

TEST_CASE("an OT walks by tag length to the end") {
    Packets packets;
    Memory &memory = packets.memory;
    Gpu gpu(GpuMode::offscreen);
    Display display;
    auto renderer = std::make_unique<Renderer>(memory, gpu, display);
    // ClearOTag's terminator: a tag of length 4 and four NOPs.
    const GameAddr end = packets.add({0, 0, 0, 0});
    const GameAddr sprite = packets.add({0x65808080, 0x00100010, 0x7D400000, 0x00100010}, end);
    const GameAddr entry = packets.add({}, sprite);
    const GameAddr mode = packets.add({0xE1000629, 0x00000000}, entry);
    renderer->drawOTag(mode);
    CHECK(renderer->drawnLists == 1);
    CHECK(renderer->primitives == 1);
    CHECK(renderer->state.mode == 0x629);
    CHECK(renderer->vertices.size() == 6);
    renderer->drawOTag(end);
    CHECK(renderer->primitives == 1);
    // DrawPrim draws one packet without its link.
    renderer->drawPacket(sprite);
    CHECK(renderer->primitives == 2);
}

namespace {
u32 getXy(s32 x, s32 y) { return static_cast<u32>(y & 0xFFFF) << 16 | static_cast<u32>(x & 0xFFFF); }

// A renderer on the offscreen device, with packets in the game heap.
struct Scene {
    explicit Scene(const RenderSettings &settings = {})
        : renderer(std::make_unique<Renderer>(packets.memory, gpu, display, settings)) {}

    Packets packets;
    Gpu gpu{GpuMode::offscreen};
    Display display;
    std::unique_ptr<Renderer> renderer;

    void draw(std::initializer_list<u32> words) { renderer->drawPacket(packets.add(words)); }
    void load(const VramRect &rect, std::initializer_list<u16> pixels) {
        renderer->loadImage(rect, {pixels.begin(), pixels.size()});
    }
    std::vector<u16> read(s32 x, s32 y, s32 w) { return renderer->readVram({x, y, w, 1}); }
    u16 read(s32 x, s32 y) { return read(x, y, 1)[0]; }
    /// DrawSync, then waits for its submit, as a test reads what it drew.
    void sync() {
        renderer->drawSync();
        renderer->waitForSubmitThread();
    }
};

u16 getPixel(u32 r, u32 g, u32 b) { return static_cast<u16>(r | g << 5 | b << 10); }
// A 24-bit color whose top 5 bits per channel are r, g, b.
u32 getColor(u32 r, u32 g, u32 b) { return r << 3 | g << 11 | b << 19; }
}

TEST_CASE("flat polygons fill their pixels") {
    Scene scene;
    scene.draw({0x280000FF, getXy(10, 10), getXy(20, 10), getXy(10, 20), getXy(20, 20)});
    scene.draw({0x2000FF00, getXy(100, 100), getXy(110, 100), getXy(100, 110)});
    CHECK(scene.read(10, 10) == 0x001F);
    CHECK(scene.read(19, 19) == 0x001F);
    CHECK(scene.read(20, 15) == 0);
    CHECK(scene.read(15, 20) == 0);
    CHECK(scene.read(9, 15) == 0);
    CHECK(scene.read(100, 100) == 0x03E0);
    CHECK(scene.read(108, 100) == 0x03E0);
    CHECK(scene.read(100, 108) == 0x03E0);
    CHECK(scene.read(109, 109) == 0);
    CHECK(scene.read(110, 100) == 0);
    CHECK(scene.renderer->primitives == 2);
}

TEST_CASE("textured sprites read 4, 8 and 15-bit texels") {
    Scene scene;
    scene.renderer->clearImage({200, 0, 64, 8}, 0xF8F8F8);
    scene.load({640, 0, 1, 1}, {0x3210});
    scene.load({0, 480, 4, 1}, {0x0000, 0x001F, 0x03E0, 0x7C00});
    scene.load({704, 0, 1, 1}, {0x0201});
    scene.load({0, 481, 3, 1}, {0x0000, 0x1234, 0x4321});
    scene.load({768, 0, 2, 1}, {0x1111, 0x2222});
    scene.draw({0xE100000A, 0x65808080, getXy(200, 0), 0x7800u << 16, getXy(4, 1)});
    scene.draw({0xE100008B, 0x65808080, getXy(200, 1), 0x7840u << 16, getXy(2, 1)});
    scene.draw({0xE100010C, 0x65808080, getXy(200, 2), 0, getXy(2, 1)});
    scene.draw({0x64808080, getXy(200, 3), 0, getXy(2, 1)});
    scene.draw({0x64404040, getXy(200, 4), 0, getXy(2, 1)});
    // Texel 0 is transparent: the background stays.
    CHECK(scene.read(200, 0, 4) == std::vector<u16>{0x7FFF, 0x001F, 0x03E0, 0x7C00});
    CHECK(scene.read(200, 1, 2) == std::vector<u16>{0x1234, 0x4321});
    CHECK(scene.read(200, 2, 2) == std::vector<u16>{0x1111, 0x2222});
    // Modulation by 0x80 leaves the texel, by 0x40 halves it.
    CHECK(scene.read(200, 3, 2) == std::vector<u16>{0x1111, 0x2222});
    CHECK(scene.read(200, 4, 2) == std::vector<u16>{getPixel(8, 4, 2), getPixel(1, 8, 4)});
    CHECK(scene.renderer->refreshes >= 1);
}

TEST_CASE("the four semi transparency modes") {
    Scene scene;
    scene.renderer->clearImage({300, 100, 16, 4}, getColor(12, 16, 20));
    for (u32 mode = 0; mode < 4; ++mode)
        scene.draw({0xE1000000 | mode << 5, 0x62000000 | getColor(8, 20, 31), getXy(300, 100 + mode), getXy(4, 1)});
    CHECK(scene.read(300, 100) == getPixel(10, 18, 25));
    CHECK(scene.read(303, 100) == getPixel(10, 18, 25));
    CHECK(scene.read(300, 101) == getPixel(20, 31, 31));
    CHECK(scene.read(300, 102) == getPixel(4, 0, 0));
    CHECK(scene.read(300, 103) == getPixel(14, 21, 27));
    // The average rounds down: (1 + 2) / 2, (30 + 31) / 2, (31 + 31) / 2.
    scene.renderer->clearImage({300, 104, 16, 1}, getColor(1, 30, 31));
    scene.draw({0xE1000000, 0x62000000 | getColor(2, 31, 31), getXy(300, 104), getXy(1, 1)});
    CHECK(scene.read(300, 104) == getPixel(1, 30, 31));
}

TEST_CASE("only STP texels of a semi transparent sprite blend") {
    Scene scene;
    scene.renderer->clearImage({300, 110, 16, 1}, getColor(12, 16, 20));
    scene.load({768, 1, 2, 1}, {0x801F, 0x03E0});
    scene.draw({0xE100012C, 0x66808080, getXy(300, 110), 0x0100, getXy(2, 1)});
    CHECK(scene.read(300, 110, 2) == std::vector<u16>{static_cast<u16>(0x8000 | getPixel(31, 16, 20)), 0x03E0});
}

TEST_CASE("the set mask bit") {
    Scene scene;
    scene.draw({0xE6000001, 0x600000F8, getXy(320, 120), getXy(1, 1), 0xE6000000});
    CHECK(scene.read(320, 120) == 0x801F);
}

TEST_CASE("the texture window") {
    Scene scene;
    scene.load({768, 2, 16, 1}, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    scene.draw({0xE100010C, 0xE2000401, 0x65808080, getXy(340, 130), 0x0200, getXy(4, 1), 0xE2000000});
    CHECK(scene.read(340, 130, 4) == std::vector<u16>{9, 10, 11, 12});
}

TEST_CASE("the draw area clips and the offset moves") {
    Scene scene;
    scene.draw({0xE3000000 | 300 << 10 | 300, 0xE4000000 | 309 << 10 | 309, 0xE5000000 | 5 << 11 | 5,
        0x60F8F8F8, getXy(285, 285), getXy(30, 30)});
    CHECK(scene.read(300, 300) == 0x7FFF);
    CHECK(scene.read(309, 309) == 0x7FFF);
    CHECK(scene.read(310, 305) == 0);
    CHECK(scene.read(299, 305) == 0);
    CHECK(scene.read(305, 299) == 0);
}

TEST_CASE("fill 0x02 covers 16 pixel columns") {
    Scene scene;
    scene.draw({0x02FF0000, getXy(33, 400), getXy(20, 2)});
    CHECK(scene.read(32, 400) == 0x7C00);
    CHECK(scene.read(63, 401) == 0x7C00);
    CHECK(scene.read(31, 400) == 0);
    CHECK(scene.read(64, 400) == 0);
}

TEST_CASE("an overlapping 0x80 copy moves the source as it was") {
    Scene scene;
    scene.load({400, 450, 8, 1}, {1, 2, 3, 4, 5, 6, 7, 8});
    scene.draw({0x80000000, getXy(400, 450), getXy(402, 450), getXy(8, 1)});
    const std::vector<u16> expected{1, 2, 1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<u16> stored(10);
    scene.renderer->storeImage({400, 450, 10, 1}, stored);
    CHECK(stored == expected);
    CHECK(scene.renderer->readbacks == 0);
    CHECK(scene.read(400, 450, 10) == expected);
}

TEST_CASE("StoreImage reads the GPU only where it drew") {
    Scene scene;
    scene.draw({0x600000F8, getXy(10, 10), getXy(4, 4)});
    std::vector<u16> pixels(16, 0xFFFF);
    scene.renderer->storeImage({600, 300, 4, 4}, pixels);
    CHECK(scene.renderer->readbacks == 0);
    CHECK(pixels == std::vector<u16>(16, 0));
    scene.renderer->storeImage({10, 10, 4, 4}, pixels);
    CHECK(scene.renderer->readbacks == 1);
    CHECK(pixels == std::vector<u16>(16, 0x001F));
    scene.renderer->storeImage({10, 10, 4, 4}, pixels);
    CHECK(scene.renderer->readbacks == 1);
}

TEST_CASE("StoreImage of a CPU-written row beside drawn pixels does not read the GPU") {
    Scene scene;
    scene.draw({0x600000F8, getXy(40, 10), getXy(4, 4)});
    scene.load({0, 10, 16, 1}, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    std::vector<u16> pixels(16);
    scene.renderer->storeImage({0, 11, 16, 1}, pixels);
    CHECK(scene.renderer->readbacks == 0);
    scene.renderer->storeImage({0, 13, 16, 1}, pixels);
    CHECK(scene.renderer->readbacks == 0);
    scene.renderer->storeImage({16, 10, 16, 1}, pixels);
    CHECK(scene.renderer->readbacks == 0);
    scene.renderer->storeImage({32, 10, 16, 1}, pixels);
    CHECK(scene.renderer->readbacks == 1);
}

TEST_CASE("a clipped readback matches the same pixels of a full one") {
    Scene scene;
    scene.draw({0x600000F8, getXy(10, 10), getXy(20, 6)});
    scene.draw({0x2000FF00, getXy(200, 100), getXy(230, 100), getXy(200, 130)});
    const auto part = scene.renderer->readVram({12, 11, 7, 3});
    CHECK(scene.renderer->readbacks == 1);
    const auto rest = scene.renderer->readVram({0, 0, vramWidth, vramHeight});
    CHECK(scene.renderer->readbacks == 2);
    for (s32 y = 0; y < 3; ++y)
        for (s32 x = 0; x < 7; ++x)
            CHECK(part[y * 7 + x] == rest[(11 + y) * vramWidth + 12 + x]);
    CHECK(part[0] == 0x001F);
    CHECK(rest[101 * vramWidth + 205] == 0x03E0);
}

TEST_CASE("each drawSync with a present shows the next screen of the ring") {
    Scene scene;
    Screen screen;
    CHECK_FALSE(scene.display.takeScreen(screen));
    const DisplayState shown{{0, 0, 320, 240}, false, true};
    std::vector<Screen> taken;
    for (u32 frame = 0; frame < 3; ++frame) {
        // PutDispEnv and SetDispMask: one present.
        scene.renderer->setDisplay(shown);
        scene.renderer->setDisplay(shown);
        scene.sync();
        REQUIRE(scene.display.takeScreen(screen));
        CHECK(screen.texture);
        CHECK(screen.width == screenWidth);
        taken.push_back(screen);
    }
    CHECK(taken[0] != taken[1]);
    CHECK(taken[2] != taken[0]);
    CHECK(scene.renderer->presents == 3);
    CHECK_FALSE(scene.display.takeScreen(screen));
}

TEST_CASE("with the window's slots a present's submit runs while the next frame records") {
    Scene scene;
    scene.display.takeSlot(Display::Clock::now());
    REQUIRE(scene.display.hasSlots());
    const DisplayState shown{{0, 0, 320, 240}, false, true};
    for (u32 frame = 0; frame < 3; ++frame) {
        scene.renderer->setDisplay(shown);
        // The first draw takes the present's submit; the others record beside it.
        for (s32 y = 0; y < 8; ++y)
            scene.draw({0x280000FF, getXy(10, 10 + y), getXy(20, 10 + y), getXy(10, 11 + y), getXy(20, 11 + y)});
        scene.sync();
    }
    CHECK(scene.renderer->presents == 3);
    CHECK(scene.read(15, 12) == getPixel(31, 0, 0));
}

TEST_CASE("the average rounds down for every pair of 5-bit values") {
    Scene scene;
    for (u32 b = 0; b < 32; ++b) {
        scene.renderer->clearImage({0, static_cast<s32>(200 + b), 32, 1}, getColor(b, b, b));
        for (u32 f = 0; f < 32; ++f)
            scene.draw({0xE1000000, 0x62000000 | getColor(f, f, f), getXy(f, 200 + b), getXy(1, 1)});
    }
    const auto pixels = scene.renderer->readVram({0, 200, 32, 32});
    u32 wrong = 0;
    for (u32 b = 0; b < 32; ++b)
        for (u32 f = 0; f < 32; ++f) {
            const u32 average = (b + f) / 2;
            wrong += pixels[b * 32 + f] != getPixel(average, average, average);
        }
    CHECK(wrong == 0);
}

// The encounter gauge: four dithered Gouraud quads whose blue runs 0x4F to 0 and wraps to 0xFF. The rows are Redux's
// (blue of each pixel in base 32) for the packets the field map draws at y 199.
TEST_CASE("dithered Gouraud quads of the encounter gauge") {
    Scene scene;
    const auto quad = [&](s32 left, s32 right, u32 blueLeft, u32 blueRight) {
        const auto color = [](u32 blue) { return blue << 16; };
        scene.draw({0xE100021B, 0x38000000 | color(blueLeft), getXy(left, 199), color(blueRight), getXy(right, 199),
                    color(blueLeft), getXy(left, 201), color(blueRight), getXy(right, 201)});
    };
    quad(280, 299, 0, 0x4F);
    quad(238, 280, 0x4F, 0xFF);
    quad(196, 238, 0xFF, 0x4F);
    quad(177, 196, 0x4F, 0);
    const char *expected[2] = {
        "9988776655443322110VVVUUTTSSRQPQPONNMMLLKKJJIIHHGGFFEEDDCCBBAAABBCCDDEEFFGGHHIIJJKKLLMMNNOOQQQQSSTTUUVV0011223344556677889",
        "9997766554433221100VVUUTTSSRRQQPPOONNMMKKKKIIHHGGFFEEDDCCBBAA9AABBCCDDEEFFGGHHIIJKLKLMNNOOPPQQRRSSTTUUV0001122334455667789"};
    for (u32 row = 0; row < 2; ++row) {
        const auto pixels = scene.read(177, 199 + row, 122);
        u32 wrong = 0;
        for (u32 i = 0; i < 122; ++i) {
            const char c = expected[row][i];
            wrong += pixels[i] != (c - (c <= '9' ? '0' : 'A' - 10)) << 10;
        }
        CHECK_MESSAGE(wrong == 0, "row ", row);
    }
}

namespace {
// Every kind of command once: fills, uploads, a copy, flat, Gouraud, dithered and textured polygons at angles, sprites
// in the semi transparency modes, lines and the mask bit.
void drawSample(Scene &scene) {
    scene.renderer->clearImage({0, 0, 320, 240}, getColor(4, 8, 12));
    std::vector<u16> indices(4 * 16), texture(16 * 16), clut(16);
    for (u32 i = 0; i < indices.size(); ++i)
        indices[i] = static_cast<u16>(0x1000 * (i % 16) + 0x0321 * (i % 5) + i);
    for (u32 i = 0; i < texture.size(); ++i)
        texture[i] = getPixel(i % 32, (i / 16) * 2, (i * 7) % 32) | (i % 9 == 0 ? 0x8000 : 0);
    for (u32 i = 0; i < clut.size(); ++i)
        clut[i] = getPixel(31 - i, i * 2, (i * 5) % 32) | (i % 4 == 3 ? 0x8000 : 0);
    scene.renderer->loadImage({640, 0, 4, 16}, indices);
    scene.renderer->loadImage({768, 0, 16, 16}, texture);
    scene.renderer->loadImage({0, 480, 16, 1}, clut);
    const u32 clutWord = 0x7800u << 16, page4 = 0x0Au << 16, page15 = 0x10Cu << 16;
    // Flat and dithered Gouraud polygons.
    scene.draw({0x2000A0F0, getXy(5, 5), getXy(150, 20), getXy(40, 130)});
    scene.draw({0xE100020A, 0x38200010, getXy(160, 10), 0x0080F040, getXy(300, 30), 0x00F02080, getXy(150, 100),
        0x00104FFF, getXy(290, 120)});
    // Textured Gouraud quads, 4-bit and 15-bit, at an angle.
    scene.draw({0x3C808080, getXy(40, 140), clutWord | 0x0000, 0x00406080, getXy(110, 150), page4 | 0x000F, 0x00A0A0A0,
        getXy(30, 220), 0x0F00, 0x00FF8040, getXy(105, 235), 0x0F0F});
    scene.draw({0x3C808080, getXy(130, 130), 0x0000, 0x00808080, getXy(200, 145), page15 | 0x000F, 0x00808080,
        getXy(125, 200), 0x0F00, 0x00808080, getXy(190, 215), 0x0F0F});
    // A semi transparent textured quad (average) and sprites in the four modes.
    scene.draw({0x2E808080, getXy(210, 130), 0x0000, getXy(260, 135), page15 | 0x20u << 16 | 0x000F, getXy(205, 180),
        0x0F00, getXy(255, 190), 0x0F0F});
    for (u32 mode = 0; mode < 4; ++mode) {
        scene.draw({0xE100010C | mode << 5, 0x66808080, getXy(270 + 12 * static_cast<s32>(mode), 130), 0x0404,
            getXy(10, 10)});
        scene.draw({0xE1000000 | mode << 5, 0x62000000 | getColor(8, 20, 31), getXy(270, 150 + 4 * mode), getXy(40, 3)});
    }
    // Lines, flat and Gouraud, and a polyline.
    scene.draw({0x40FFFFFF, getXy(10, 225), getXy(150, 238)});
    scene.draw({0x50FF0000, getXy(160, 225), 0x0000FF00, getXy(300, 236)});
    scene.draw({0x480000FF, getXy(5, 100), getXy(30, 90), getXy(50, 120), 0x55555555});
    // A drawn texture read at UV steps other than one, as the game's corridor effects do.
    scene.draw({0x38FF0000, getXy(768, 64), 0x0000FF00, getXy(832, 64), 0x000000FF, getXy(768, 128), 0x00FFFFFF,
        getXy(832, 128)});
    scene.draw({0x2D808080, getXy(600, 0), 0x4000, getXy(670, 0), page15 | 0x403F, getXy(600, 60), 0x7F00,
        getXy(670, 60), 0x7F3F});
    // The mask bit, then a copy of drawn pixels.
    scene.draw({0xE6000001, 0x600000F8, getXy(300, 200), getXy(8, 8), 0xE6000000});
    scene.draw({0x80000000, getXy(150, 0), getXy(400, 300), getXy(64, 64)});
    std::vector<u16> stored(64 * 64);
    scene.renderer->storeImage({400, 300, 64, 64}, stored);
    scene.renderer->loadImage({500, 300, 64, 64}, stored);
}

std::vector<u16> readAll(Scene &scene) { return scene.renderer->readVram({0, 0, vramWidth, vramHeight}); }

// The sample at 1x. A scene of its own, since one Gpu at a time owns SDL.
std::vector<u16> getSampleAt1x() {
    Scene scene;
    drawSample(scene);
    return readAll(scene);
}

// Pixels with a channel more than `maxStep` 5-bit steps from `expected`, where `maxStep` is `wideStep` inside `wide`
// and one elsewhere.
u32 countOverStep(const std::vector<u16> &expected, const std::vector<u16> &pixels, VramRect wide, s32 wideStep) {
    u32 count = 0;
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        const s32 x = static_cast<s32>(i % vramWidth), y = static_cast<s32>(i / vramWidth);
        const bool inWide = x >= wide.x && x < wide.x + wide.w && y >= wide.y && y < wide.y + wide.h;
        const s32 maxStep = inWide ? wideStep : 1;
        for (u32 shift = 0; shift < 15; shift += 5) {
            const s32 a = expected[i] >> shift & 0x1F, b = pixels[i] >> shift & 0x1F;
            if (std::abs(a - b) > maxStep) {
                ++count;
                break;
            }
        }
    }
    return count;
}
}

TEST_CASE("a scaled target reads back the PS1's pixels") {
    const std::vector<u16> expected = getSampleAt1x();
    for (const u32 scale : {2u, 3u, 4u, 8u}) {
        Scene scene({.internalScale = scale});
        drawSample(scene);
        const std::vector<u16> pixels = readAll(scene);
        u32 wrong = 0;
        for (std::size_t i = 0; i < pixels.size(); ++i)
            wrong += pixels[i] != expected[i];
        CHECK_MESSAGE(wrong == 0, "scale ", scale);
    }
}

TEST_CASE("true color is within one step of the PS1 and undithered") {
    const std::vector<u16> expected = getSampleAt1x();
    // The 4-bit Gouraud quad has shades above 0x80, which double the 8-bit texel. That texel is about 3% above the
    // PS1's 5-bit value times 8, so brightened texels drift up to two steps.
    const VramRect brightened = {30, 140, 81, 96};
    for (const u32 scale : {1u, 4u}) {
        Scene scene({.internalScale = scale, .dithering = Dithering::off});
        drawSample(scene);
        CHECK_MESSAGE(countOverStep(expected, readAll(scene), brightened, 2) == 0, "scale ", scale);
        // One blue of a dithered Gouraud quad: 9 and 10 dithered, 0x4F >> 3 undithered.
        scene.draw({0xE100021B, 0x384F0000, getXy(600, 400), 0x4F0000, getXy(640, 400), 0x4F0000, getXy(600, 404),
            0x4F0000, getXy(640, 404)});
        CHECK(scene.read(600, 400, 40) == std::vector<u16>(40, 9 << 10));
    }
}

TEST_CASE("a settings change keeps VRAM") {
    Scene scene;
    drawSample(scene);
    const std::vector<u16> expected = readAll(scene);
    for (const RenderSettings settings : {RenderSettings{.internalScale = 4}, RenderSettings{.internalScale = 2,
             .dithering = Dithering::off}, RenderSettings{}}) {
        scene.renderer->requestSettings(settings);
        scene.sync();
        CHECK(scene.renderer->settings == settings);
        CHECK(readAll(scene) == expected);
    }
}

TEST_CASE("a lost device is made again with VRAM from the CPU copy") {
    // Pixels the GPU drew before the loss and never read back are gone; the CPU copy has the read back sample.
    const auto drawAfter = [](Scene &scene) {
        scene.draw({0x280000FF, getXy(700, 10), getXy(720, 10), getXy(700, 30), getXy(720, 30)});
    };
    for (const RenderSettings settings : {RenderSettings{}, RenderSettings{.internalScale = 4, .dithering = Dithering::off}}) {
        // One Scene at a time: a Gpu's SDL_Quit ends SDL for any other.
        std::vector<u16> expected;
        {
            Scene expectedScene(settings);
            drawSample(expectedScene);
            readAll(expectedScene);
            drawAfter(expectedScene);
            expected = readAll(expectedScene);
        }

        Scene scene(settings);
        drawSample(scene);
        readAll(scene);
        scene.gpu.loseDevice();
        CHECK(scene.gpu.lost);
        drawAfter(scene);
        CHECK(readAll(scene) == expected);
        CHECK_FALSE(scene.gpu.lost);
        // A present after the loss shows a screen of the new device.
        const DisplayState shown{{0, 0, 320, 240}, false, true};
        scene.renderer->setDisplay(shown);
        scene.sync();
        Screen screen;
        REQUIRE(scene.display.takeScreen(screen));
        Screen read;
        CHECK(scene.renderer->readScreen(read).size() == screen.width * screen.height);
    }
}

TEST_CASE("a VRAM snapshot restores on the GPU without a readback") {
    const auto drawBefore = [](Scene &scene) {
        drawSample(scene);
        scene.load({0, 10, 16, 1}, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    };
    const auto drawAfter = [](Scene &scene) {
        scene.draw({0x280000FF, getXy(700, 10), getXy(720, 10), getXy(700, 30), getXy(720, 30)});
        scene.load({0, 10, 16, 1}, {16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1});
    };
    for (const RenderSettings settings : {RenderSettings{}, RenderSettings{.internalScale = 4, .dithering = Dithering::off}}) {
        std::vector<u16> expected;
        {
            Scene expectedScene(settings);
            drawBefore(expectedScene);
            expected = readAll(expectedScene);
        }
        Scene scene(settings);
        drawBefore(scene);
        std::vector<u16> cpuCopy;
        CellMask stale;
        scene.sync();
        const u64 before = scene.renderer->readbacks;
        REQUIRE(scene.renderer->takeVramSnapshot(cpuCopy, stale));
        scene.sync();
        CHECK(scene.renderer->readbacks == before);
        drawAfter(scene);
        scene.sync();
        const u64 beforeRestore = scene.renderer->readbacks;
        REQUIRE(scene.renderer->restoreVramSnapshot(cpuCopy, stale));
        scene.sync();
        CHECK(scene.renderer->readbacks == beforeRestore);
        CHECK(readAll(scene) == expected);
        // A second restore, and one after a lost device that has no snapshot texture.
        drawAfter(scene);
        REQUIRE(scene.renderer->restoreVramSnapshot(cpuCopy, stale));
        CHECK(readAll(scene) == expected);
        scene.gpu.loseDevice();
        scene.draw({0x600000F8, getXy(10, 10), getXy(4, 4)});
        scene.sync();
        CHECK_FALSE(scene.renderer->restoreVramSnapshot(cpuCopy, stale));
    }
}

TEST_CASE("the widescreen field of view sets the GTE's view percent only with widescreen on") {
    Scene scene({.wideFov = 80});
    CHECK(getGte().viewPercent == 100u);
    scene.renderer->requestSettings({.widescreen = Widescreen::wide21x9, .wideFov = 80});
    scene.sync();
    CHECK(getGte().viewPercent == 80u);
    scene.renderer->requestSettings({});
    scene.sync();
    CHECK(getGte().viewPercent == 100u);
}

TEST_CASE("polygon vertices take the screen table's sub-pixel points while the word is the GTE's") {
    Scene scene({.internalScale = 4, .geometryPrecision = GeometryPrecision::subpixel});
    ScreenTable &table = getGte().screenTable;
    REQUIRE(table.isEnabled());
    // Flat quads from x 10 to 20 whose corners the GTE put 0.75 pixels further right, and the same at x 100 where
    // the game changed each vertex word after the GTE stored it.
    const auto addQuad = [&](s32 left, s32 storedLeft) {
        const GameAddr quad = scene.packets.add(
            {0x280000FF, getXy(left, 10), getXy(left + 10, 10), getXy(left, 20), getXy(left + 10, 20)});
        for (u32 i = 0; i < 4; ++i) {
            const s32 x = (i & 1 ? 10 : 0) + storedLeft, y = i & 2 ? 20 : 10;
            table.store(quad + 8 + 4 * i, {getXy(x, y), static_cast<float>(x) + 0.75f, static_cast<float>(y)});
        }
        return quad;
    };
    scene.renderer->drawPacket(addQuad(10, 10));
    scene.renderer->drawPacket(addQuad(100, 101));
    CHECK(scene.renderer->points == 8);
    CHECK(scene.renderer->gtePoints == 4);
    // Read back from each pixel's top left target pixel: the moved quad (grown by half a pixel, 10.25 to 21.25) no
    // longer covers it at x 10, but at x 21.
    CHECK(scene.read(10, 15) == 0);
    CHECK(scene.read(21, 15) == 0x001F);
    CHECK(scene.read(100, 15) == 0x001F);
    CHECK(scene.read(110, 15) == 0);
    // Points from two frames before are not used.
    const GameAddr old = addQuad(200, 200);
    const GameAddr flat = scene.packets.add({0x280000FF, getXy(0, 30), getXy(5, 30), getXy(0, 35), getXy(5, 35)});
    scene.sync();
    scene.renderer->drawPacket(flat);
    scene.sync();
    scene.renderer->drawPacket(old);
    CHECK(scene.renderer->gtePoints == 4);
    // A DrawSync with no draws since the one before (a LoadImage's wait) does not age them.
    const GameAddr loaded = addQuad(200, 200);
    scene.sync();
    scene.sync();
    scene.renderer->drawPacket(loaded);
    CHECK(scene.renderer->gtePoints == 8);
}

TEST_CASE("sub-pixel meshes that meet on whole pixels leave no gap between them") {
    Scene scene({.internalScale = 4, .geometryPrecision = GeometryPrecision::subpixel});
    ScreenTable &table = getGte().screenTable;
    const auto addQuad = [&](u32 command, s32 left, float preciseLeft, float preciseRight) {
        const GameAddr quad = scene.packets.add(
            {command, getXy(left, 10), getXy(left + 10, 10), getXy(left, 20), getXy(left + 10, 20)});
        for (u32 i = 0; i < 4; ++i) {
            const s32 x = left + (i & 1 ? 10 : 0), y = i & 2 ? 20 : 10;
            table.store(quad + 8 + 4 * i, {getXy(x, y), i & 1 ? preciseRight : preciseLeft, static_cast<float>(y)});
        }
        scene.renderer->drawPacket(quad);
    };
    // Red quads whose words meet at x 20 while the GTE put the first's right edge at 20.2 and the second's left at
    // 20.8: the PS1 draws no gap, and a gap would leave the target's columns at 20.25 and 20.5 black.
    addQuad(0x280000FF, 10, 10.0f, 20.2f);
    addQuad(0x280000FF, 20, 20.8f, 30.0f);
    // A blended quad does not grow: drawn twice where it overlaps a neighbour, the overlap would show.
    addQuad(0x2A00FF00, 40, 40.0f, 50.0f);
    const DisplayState shown{{0, 0, 320, 240}, false, true};
    scene.renderer->setDisplay(shown);
    scene.renderer->setDisplay(shown);
    scene.sync();
    Screen screen;
    const std::vector<u32> pixels = scene.renderer->readScreen(screen);
    REQUIRE(screen.width == 4 * screenWidth);
    const u32 *row = &pixels[60 * screen.width];
    u32 black = 0;
    for (u32 x = 4 * 11; x < 4 * 29; ++x)
        black += (row[x] & 0xFFFFFF) == 0;
    CHECK(black == 0);
    CHECK((row[4 * 40 - 1] & 0xFFFFFF) == 0);
    CHECK((row[4 * 40] & 0xFFFFFF) != 0);
}

TEST_CASE("original geometry leaves the screen table off") {
    Scene scene;
    CHECK_FALSE(getGte().screenTable.isEnabled());
}

namespace {
// A raw textured quad from x `left` to left + 20, y 10 to 12, over texels u 0 to 1 of the 15-bit page at x 640. With
// `fromGte` the screen table holds its vertex words, which makes it 3D.
void drawTexelQuad(Scene &scene, s32 left, bool fromGte) {
    constexpr u32 page = 10 | 2 << 7;
    const GameAddr quad = scene.packets.add({0x2D808080, getXy(left, 10), 0, getXy(left + 20, 10), 1 | page << 16,
        getXy(left, 12), 0, getXy(left + 20, 12), 1});
    for (u32 i = 0; fromGte && i < 4; ++i) {
        const s32 x = left + (i & 1 ? 20 : 0), y = i & 2 ? 12 : 10;
        getGte().screenTable.store(quad + 8 + 8 * i, {getXy(x, y), static_cast<float>(x), static_cast<float>(y)});
    }
    scene.renderer->drawPacket(quad);
}

u16 getRed(u16 pixel) { return pixel & 0x1F; }
u16 getBlue(u16 pixel) { return pixel >> 10 & 0x1F; }
}

TEST_CASE("bilinear filtering blends the texels of 3D polygons only") {
    for (const u32 scale : {1u, 4u}) {
        Scene scene({.internalScale = scale, .textureFiltering = TextureFiltering::bilinear});
        REQUIRE(getGte().screenTable.isEnabled());
        scene.load({640, 0, 2, 1}, {0x001F, 0x7C00});
        drawTexelQuad(scene, 10, true);
        drawTexelQuad(scene, 100, false);
        CHECK(scene.renderer->filteredPrimitives == 1);
        // Texel centers are at whole UVs: u 0 at x 10 is red, u 0.5 at x 20 half red and half blue.
        CHECK(scene.read(10, 11) == 0x001F);
        const u16 middle = scene.read(20, 11);
        CHECK_MESSAGE((getRed(middle) >= 15 && getRed(middle) <= 17 && getBlue(middle) >= 15 && getBlue(middle) <= 17),
            "scale ", scale, ": ", middle);
        const u16 quarter = scene.read(15, 11);
        CHECK_MESSAGE((getRed(quarter) > getBlue(quarter) && getBlue(quarter) > 0), "scale ", scale, ": ", quarter);
        // The 2D quad keeps the PS1's texels: u rounds to 0 or 1 (where it crosses a half, x 110, depends on the walk).
        CHECK(scene.read(100, 11, 9) == std::vector<u16>(9, 0x001F));
        CHECK(scene.read(111, 11, 9) == std::vector<u16>(9, 0x7C00));
    }
}

TEST_CASE("bilinear filtering gives transparent texels no weight") {
    Scene scene({.textureFiltering = TextureFiltering::bilinear});
    scene.load({640, 0, 2, 1}, {0x001F, 0x0000});
    drawTexelQuad(scene, 10, true);
    // Red keeps its full value up to where the transparent texel weighs more than half; past that nothing is drawn.
    CHECK(scene.read(10, 11, 9) == std::vector<u16>(9, 0x001F));
    CHECK(scene.read(22, 11, 8) == std::vector<u16>(8, 0));
}

TEST_CASE("nearest textures leave the screen table off") {
    Scene scene({.textureFiltering = TextureFiltering::nearest});
    CHECK_FALSE(getGte().screenTable.isEnabled());
}

namespace {
// A screen texture of `scale` times `pixelWidth`x240 holding `color(x, y)` of each pixel, in screen pixels.
template <typename Color>
Screen makeScreen(Gpu &gpu, u32 scale, Color color, u32 pixelWidth = screenWidth) {
    const u32 width = pixelWidth * scale, height = screenHeight * scale;
    SDL_GPUTexture *texture = createTexture(gpu.device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height);
    SDL_GPUTransferBuffer *buffer =
        createTransferBuffer(gpu.device, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, width * height * sizeof(u32));
    auto *pixels = static_cast<u32 *>(SDL_MapGPUTransferBuffer(gpu.device, buffer, false));
    for (u32 y = 0; y < height; ++y)
        for (u32 x = 0; x < width; ++x)
            pixels[y * width + x] = color(x, y) | 0xFF000000u;
    SDL_UnmapGPUTransferBuffer(gpu.device, buffer);
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(gpu.device);
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(commands);
    const SDL_GPUTextureTransferInfo source{buffer, 0, width, height};
    SDL_GPUTextureRegion destination{};
    destination.texture = texture;
    destination.w = width;
    destination.h = height;
    destination.d = 1;
    SDL_UploadToGPUTexture(pass, &source, &destination, false);
    SDL_EndGPUCopyPass(pass);
    SDL_SubmitGPUCommandBuffer(commands);
    SDL_ReleaseGPUTransferBuffer(gpu.device, buffer);
    return {texture, width, height};
}

// A screen texture at `scale` with a different color in every pixel.
Screen makeScreen(Gpu &gpu, u32 scale, u32 pixelWidth = screenWidth) {
    return makeScreen(
        gpu, scale, [scale](u32 x, u32 y) { return (y * screenWidth * scale + x) * 2654435761u; }, pixelWidth);
}

// The screen drawn into a width x height target by Present, read back.
std::vector<u32> drawPicture(Gpu &gpu, Present &present, const Screen &screen, u32 width, u32 height,
    const DisplaySettings &display) {
    SDL_GPUTexture *target = createTexture(gpu.device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height);
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(gpu.device);
    present.draw(commands, screen, {target, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height}, display);
    SDL_SubmitGPUCommandBuffer(commands);
    std::vector<u32> pixels = readTexture(gpu.device, target, width, height);
    SDL_ReleaseGPUTexture(gpu.device, target);
    return pixels;
}


constexpr u32 opaqueBlack = 0xFF000000u;

u32 countDifferent(const std::vector<u32> &a, const std::vector<u32> &b) {
    u32 count = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        count += a[i] != b[i];
    return count;
}

// The nearest picture by present.frag's rule, on the CPU: the screen pixel under each target pixel's center, a center
// on the edge between two taking the right or lower one; black around the picture.
std::vector<u32> drawNearest(const std::vector<u32> &source, u32 sourceWidth, const SDL_Rect &crop,
    const SDL_Rect &area, u32 width, u32 height) {
    std::vector<u32> pixels(width * height, opaqueBlack);
    for (s32 y = 0; y < area.h; ++y)
        for (s32 x = 0; x < area.w; ++x) {
            const s32 sourceX = crop.x + (2 * x + 1) * crop.w / (2 * area.w);
            const s32 sourceY = crop.y + (2 * y + 1) * crop.h / (2 * area.h);
            pixels[static_cast<u32>(area.y + y) * width + static_cast<u32>(area.x + x)] =
                source[static_cast<u32>(sourceY) * sourceWidth + static_cast<u32>(sourceX)];
        }
    return pixels;
}

// One axis of a sharp bilinear pixel: the screen pixels it reads and whether it lies in a pixel's interior, where
// it must equal nearest, or in the band between two, where it blends them. Neither within a margin of the band edge.
struct SharpAxis {
    s32 low = 0, high = 0;
    bool interior = false, blended = false;
};

SharpAxis getSharpAxis(s32 pixel, s32 cropStart, s32 cropSize, s32 areaSize, s32 textureSize) {
    constexpr float margin = 1.0e-3f;
    const float texel = (static_cast<float>(pixel) + 0.5f) * static_cast<float>(cropSize) /
        static_cast<float>(areaSize);
    const float factor = std::max(std::floor(static_cast<float>(areaSize) / static_cast<float>(cropSize)), 1.0f);
    const float range = 0.5f - 0.5f / factor;
    const s32 start = static_cast<s32>(std::floor(texel));
    const float centered = texel - static_cast<float>(start) - 0.5f;
    SharpAxis axis;
    axis.interior = std::fabs(centered) < range - margin;
    axis.blended = std::fabs(centered) > range + margin;
    const s32 low = cropStart + start - (centered < 0.0f && axis.blended ? 1 : 0);
    axis.low = std::clamp(low, 0, textureSize - 1);
    axis.high = axis.blended ? std::clamp(low + 1, 0, textureSize - 1) : axis.low;
    return axis;
}

// Whether every channel of `pixel` lies between the lowest and highest of the screen pixels the axes read.
bool isBetween(u32 pixel, const std::vector<u32> &source, u32 sourceWidth, const SharpAxis &x, const SharpAxis &y) {
    for (u32 shift = 0; shift < 24; shift += 8) {
        u32 lowest = 0xFF, highest = 0;
        for (const s32 sourceY : {y.low, y.high})
            for (const s32 sourceX : {x.low, x.high}) {
                const u32 channel =
                    source[static_cast<u32>(sourceY) * sourceWidth + static_cast<u32>(sourceX)] >> shift & 0xFF;
                lowest = std::min(lowest, channel);
                highest = std::max(highest, channel);
            }
        const u32 channel = pixel >> shift & 0xFF;
        if (channel < lowest || channel > highest)
            return false;
    }
    return true;
}
}

TEST_CASE("the nearest present takes the screen pixel under each pixel's center") {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    for (const auto [scale, pixelWidth] : {std::pair{1u, screenWidth}, {4u, screenWidth}, {1u, getScreenWidth(Widescreen::wide16x9)},
             {2u, getScreenWidth(Widescreen::wide21x9)}}) {
        const Screen screen = makeScreen(gpu, scale, pixelWidth);
        const std::vector<u32> source = readTexture(gpu.device, screen.texture, screen.width, screen.height);
        for (const DisplaySettings &display : {DisplaySettings{}, DisplaySettings{.aspect = Aspect::stretch},
                 DisplaySettings{.integerScale = true}, DisplaySettings{.overscanCrop = OverscanCrop::safeArea},
                 DisplaySettings{.integerScale = true, .overscanCrop = OverscanCrop::safeArea}}) {
            for (const auto [width, height] :
                {std::pair{960u, 720u}, {1280u, 720u}, {1000u, 700u}, {333u, 250u}, {200u, 150u}, {641u, 479u}}) {
                const std::vector<u32> expected = drawNearest(source, screen.width,
                    getScreenCrop(screen, display.overscanCrop), getPictureRect(width, height, display, pixelWidth),
                    width, height);
                CHECK_MESSAGE(countDifferent(drawPicture(gpu, present, screen, width, height, display), expected) == 0,
                    "scale ", scale, " width ", pixelWidth, " target ", width, "x", height, " aspect ", static_cast<u32>(display.aspect),
                    " integer ", display.integerScale, " crop ", static_cast<u32>(display.overscanCrop));
            }
        }
        SDL_ReleaseGPUTexture(gpu.device, screen.texture);
    }
}

TEST_CASE("a wide screen keeps its aspect in the window") {
    const u32 wide = getScreenWidth(Widescreen::wide16x9), ultra = getScreenWidth(Widescreen::wide21x9);
    CHECK(getPictureRect(1920, 1080, {}, wide).w == 1920);
    CHECK(std::abs(getPictureRect(1920, 1080, {}, wide).h - 1080) <= 4);
    CHECK(getPictureRect(1920, 1080, {}, screenWidth).w == 1440);
    const SDL_Rect ultraPicture = getPictureRect(2560, 1080, {}, ultra);
    CHECK(ultraPicture.h == 1080);
    CHECK(std::abs(ultraPicture.w - 2520) <= 4);
    // Integer scale: whole multiples of the wide screen.
    const SDL_Rect whole = getPictureRect(1920, 1080, {.integerScale = true}, wide);
    CHECK(whole.w == static_cast<s32>(wide * 4));
    CHECK(whole.h == static_cast<s32>(screenHeight * 4));
    // The safe area of a wide screen: 90% of its width, even, so both edges lose the same.
    CHECK(getShownSize(OverscanCrop::safeArea, wide).x == 384);
    CHECK(getShownSize(OverscanCrop::safeArea, ultra).x == 504);
}

TEST_CASE("a whole display scale without crop repeats each screen pixel") {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    struct Case {
        u32 scale, width, height;
        DisplaySettings display;
    };
    for (const Case &test : {Case{1, 640, 480, {}}, Case{1, 960, 720, {}}, Case{1, 1000, 700, {.integerScale = true}},
             Case{1, 1280, 720, {.aspect = Aspect::stretch, .integerScale = true}}, Case{2, 1280, 960, {}},
             Case{1, 320, 240, {}}}) {
        const Screen screen = makeScreen(gpu, test.scale);
        const std::vector<u32> source = readTexture(gpu.device, screen.texture, screen.width, screen.height);
        const SDL_Rect area = getPictureRect(test.width, test.height, test.display);
        const u32 factorX = static_cast<u32>(area.w) / screen.width, factorY = static_cast<u32>(area.h) / screen.height;
        REQUIRE(factorX * screen.width == static_cast<u32>(area.w));
        REQUIRE(factorY * screen.height == static_cast<u32>(area.h));
        std::vector<u32> expected(test.width * test.height, opaqueBlack);
        for (u32 y = 0; y < static_cast<u32>(area.h); ++y)
            for (u32 x = 0; x < static_cast<u32>(area.w); ++x)
                expected[(static_cast<u32>(area.y) + y) * test.width + static_cast<u32>(area.x) + x] =
                    source[y / factorY * screen.width + x / factorX];
        CHECK_MESSAGE(countDifferent(drawPicture(gpu, present, screen, test.width, test.height, test.display),
                          expected) == 0,
            "scale ", test.scale, " target ", test.width, "x", test.height);
        SDL_ReleaseGPUTexture(gpu.device, screen.texture);
    }
}

TEST_CASE("sharp bilinear keeps pixel interiors and blends only between neighbours") {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    const Screen screen = makeScreen(gpu, 1);
    const std::vector<u32> source = readTexture(gpu.device, screen.texture, screen.width, screen.height);
    // At a whole multiple, sharp bilinear is nearest.
    CHECK(countDifferent(drawPicture(gpu, present, screen, 960, 720, {.screenFilter = ScreenFilter::sharpBilinear}),
              drawPicture(gpu, present, screen, 960, 720, {})) == 0);
    for (const auto &[width, height, display] :
        {std::tuple{800u, 600u, DisplaySettings{}}, {1000u, 700u, DisplaySettings{.aspect = Aspect::stretch}},
            {900u, 700u, DisplaySettings{.overscanCrop = OverscanCrop::safeArea}}}) {
        DisplaySettings sharpDisplay = display;
        sharpDisplay.screenFilter = ScreenFilter::sharpBilinear;
        const std::vector<u32> sharp = drawPicture(gpu, present, screen, width, height, sharpDisplay);
        const std::vector<u32> nearest = drawPicture(gpu, present, screen, width, height, display);
        const SDL_Rect area = getPictureRect(width, height, display);
        const SDL_Rect crop = getScreenCrop(screen, display.overscanCrop);
        u32 interior = 0, blended = 0, blendedDifferent = 0, wrongInterior = 0, outside = 0;
        for (s32 y = 0; y < area.h; ++y) {
            const SharpAxis axisY = getSharpAxis(y, crop.y, crop.h, area.h, static_cast<s32>(screen.height));
            for (s32 x = 0; x < area.w; ++x) {
                const SharpAxis axisX = getSharpAxis(x, crop.x, crop.w, area.w, static_cast<s32>(screen.width));
                if (!(axisX.interior || axisX.blended) || !(axisY.interior || axisY.blended))
                    continue;
                const u32 at = static_cast<u32>(area.y + y) * width + static_cast<u32>(area.x + x);
                if (axisX.interior && axisY.interior) {
                    ++interior;
                    wrongInterior += sharp[at] != nearest[at];
                } else {
                    ++blended;
                    blendedDifferent += sharp[at] != nearest[at];
                    outside += !isBetween(sharp[at], source, screen.width, axisX, axisY);
                }
            }
        }
        INFO("target ", width, "x", height, ": ", interior, " interior, ", blended, " blended");
        CHECK(interior > 0);
        CHECK(blendedDifferent > 0);
        CHECK(wrongInterior == 0);
        CHECK(outside == 0);
    }
    SDL_ReleaseGPUTexture(gpu.device, screen.texture);
}

TEST_CASE("present: overscan crop and brightness") {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    const Screen screen = makeScreen(gpu, 1);
    const std::vector<u32> source = readTexture(gpu.device, screen.texture, screen.width, screen.height);
    // The safe area fills the picture: 288x216 shown three times in 864x648, its first pixel the screen's (16, 12).
    const std::vector<u32> cropped =
        drawPicture(gpu, present, screen, 864, 648, {.overscanCrop = OverscanCrop::safeArea});
    CHECK(cropped[0] == source[12 * screenWidth + 16]);
    CHECK(cropped[647 * 864 + 863] == source[227 * screenWidth + 303]);
    // Brightness 200 lifts every channel but black; 100 is the default picture.
    const std::vector<u32> bright = drawPicture(gpu, present, screen, 320, 240, {.brightness = 200});
    for (u32 i = 0; i < 64; ++i)
        for (u32 shift = 0; shift < 24; shift += 8) {
            const u32 before = source[i] >> shift & 0xFF, after = bright[i] >> shift & 0xFF;
            CHECK((before == 0 || before >= 0xF0 ? after >= before : after > before));
        }
    CHECK(countDifferent(drawPicture(gpu, present, screen, 320, 240, {.brightness = 100}), source) == 0);
    SDL_ReleaseGPUTexture(gpu.device, screen.texture);
}

namespace {
constexpr u32 crtWidth = 1920, crtHeight = 1080;
// The 4:3 picture in a 1920x1080 window.
constexpr SDL_Rect crtArea = {240, 0, 1440, 1080};

u32 getChannel(u32 pixel, u32 channel) { return pixel >> (channel * 8) & 0xFF; }

u32 getPixel(const std::vector<u32> &pixels, s32 x, s32 y) {
    return pixels[static_cast<u32>(y) * crtWidth + static_cast<u32>(x)];
}

// The sum of every channel inside the picture.
u64 sumPicture(const std::vector<u32> &pixels) {
    u64 sum = 0;
    for (s32 y = crtArea.y; y < crtArea.y + crtArea.h; ++y)
        for (s32 x = crtArea.x; x < crtArea.x + crtArea.w; ++x)
            for (u32 channel = 0; channel < 3; ++channel)
                sum += getChannel(getPixel(pixels, x, y), channel);
    return sum;
}

// Whether the size x size block at the picture's top left corner is all black.
bool isCornerBlack(const std::vector<u32> &pixels, s32 size) {
    for (s32 y = 0; y < size; ++y)
        for (s32 x = 0; x < size; ++x)
            if (getPixel(pixels, crtArea.x + x, crtArea.y + y) != opaqueBlack)
                return false;
    return true;
}
}

TEST_CASE("the CRT filter draws only the picture and the same picture at any internal scale") {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    const DisplaySettings crt{.screenFilter = ScreenFilter::crt};
    const auto color = [](u32 x, u32 y) { return (y * screenWidth + x) * 2654435761u; };
    const Screen small = makeScreen(gpu, 1, color);
    const Screen large = makeScreen(gpu, 4, [&](u32 x, u32 y) { return color(x / 4, y / 4); });
    const std::vector<u32> picture = drawPicture(gpu, present, small, crtWidth, crtHeight, crt);
    u32 outside = 0;
    for (s32 y = 0; y < static_cast<s32>(crtHeight); ++y)
        for (s32 x = 0; x < static_cast<s32>(crtWidth); ++x)
            if (x < crtArea.x || x >= crtArea.x + crtArea.w)
                outside += getPixel(picture, x, y) != opaqueBlack;
    CHECK(outside == 0);
    CHECK(sumPicture(picture) > 0);
    // The box pass averages each 4x4 block of equal pixels back to the 1x pixel.
    CHECK(countDifferent(drawPicture(gpu, present, large, crtWidth, crtHeight, crt), picture) == 0);
    SDL_ReleaseGPUTexture(gpu.device, small.texture);
    SDL_ReleaseGPUTexture(gpu.device, large.texture);
}

TEST_CASE("the CRT filter draws phosphor stripes, slots, curvature and brightness") {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    const Screen gray = makeScreen(gpu, 1, [](u32, u32) { return 0x808080u; });
    const DisplaySettings grille{.screenFilter = ScreenFilter::crt};
    const std::vector<u32> stripes = drawPicture(gpu, present, gray, crtWidth, crtHeight, grille);
    // A gray picture is emitted by R, G and B stripes: across a scanline each channel leads by half in its stripes.
    const s32 row = crtArea.y + crtArea.h / 2 + 2;
    for (u32 channel = 0; channel < 3; ++channel) {
        u32 leading = 0;
        for (s32 x = crtArea.x; x < crtArea.x + crtArea.w; ++x) {
            const u32 pixel = getPixel(stripes, x, row);
            const u32 value = getChannel(pixel, channel);
            const u32 others = std::max(getChannel(pixel, (channel + 1) % 3), getChannel(pixel, (channel + 2) % 3));
            leading += 2 * value > 3 * others;
        }
        CAPTURE(channel);
        CHECK(leading > static_cast<u32>(crtArea.w) / 8);
    }
    const std::vector<u32> slots = drawPicture(gpu, present, gray, crtWidth, crtHeight,
        {.screenFilter = ScreenFilter::crt, .crtMask = CrtMask::slot});
    CHECK(countDifferent(slots, stripes) > static_cast<u32>(crtArea.w * crtArea.h) / 4);
    // A strong curvature bends the corners off the tube; flat leaves light there.
    const std::vector<u32> curved = drawPicture(gpu, present, gray, crtWidth, crtHeight,
        {.screenFilter = ScreenFilter::crt, .crtCurvature = CrtCurvature::strong});
    CHECK(isCornerBlack(curved, 8));
    CHECK_FALSE(isCornerBlack(stripes, 8));
    const std::vector<u32> bright =
        drawPicture(gpu, present, gray, crtWidth, crtHeight, {.brightness = 150, .screenFilter = ScreenFilter::crt});
    CHECK(sumPicture(bright) > sumPicture(stripes) * 11 / 10);
    // Intensity 0 is the plain picture; 50 differs from both.
    const std::vector<u32> plain = drawPicture(gpu, present, gray, crtWidth, crtHeight, {});
    CHECK(countDifferent(drawPicture(gpu, present, gray, crtWidth, crtHeight,
              {.screenFilter = ScreenFilter::crt, .crtIntensity = 0}), plain) == 0);
    const std::vector<u32> half = drawPicture(gpu, present, gray, crtWidth, crtHeight,
        {.screenFilter = ScreenFilter::crt, .crtIntensity = 50});
    CHECK(countDifferent(half, plain) > 0);
    CHECK(countDifferent(half, stripes) > 0);
    SDL_ReleaseGPUTexture(gpu.device, gray.texture);
}

TEST_CASE("present frame time" * doctest::skip()) {
    Gpu gpu(GpuMode::offscreen);
    Present present(gpu);
    constexpr u32 frames = 200;
    for (const u32 scale : {1u, 4u}) {
        const Screen screen = makeScreen(gpu, scale);
        for (const auto [width, height] : {std::pair{1920u, 1080u}, std::pair{3840u, 2160u}})
            for (const auto &[name, display] : {std::pair{"nearest", DisplaySettings{}},
                     std::pair{"crt", DisplaySettings{.screenFilter = ScreenFilter::crt}},
                     std::pair{"crt slot curved", DisplaySettings{.screenFilter = ScreenFilter::crt,
                         .crtMask = CrtMask::slot, .crtCurvature = CrtCurvature::normal}}}) {
                SDL_GPUTexture *target = createTexture(gpu.device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height);
                const PresentTarget into{target, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height};
                double milliseconds = 0.0;
                for (const u32 count : {frames / 10, frames}) {
                    const u64 start = SDL_GetTicksNS();
                    SDL_GPUFence *fence = nullptr;
                    for (u32 i = 0; i < count; ++i) {
                        SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(gpu.device);
                        present.draw(commands, screen, into, display);
                        if (i + 1 < count)
                            SDL_SubmitGPUCommandBuffer(commands);
                        else
                            fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
                    }
                    SDL_WaitForGPUFences(gpu.device, true, &fence, 1);
                    SDL_ReleaseGPUFence(gpu.device, fence);
                    milliseconds = static_cast<double>(SDL_GetTicksNS() - start) / 1.0e6 / count;
                }
                MESSAGE("screen ", scale, "x, window ", width, "x", height, ", ", std::string(name), ": ", milliseconds,
                    " ms per frame");
                SDL_ReleaseGPUTexture(gpu.device, target);
            }
        SDL_ReleaseGPUTexture(gpu.device, screen.texture);
    }
}

TEST_CASE("a grown sub-pixel polygon does not show the texel on an edge the PS1 leaves out") {
    Scene scene({.internalScale = 4, .geometryPrecision = GeometryPrecision::subpixel});
    ScreenTable &table = getGte().screenTable;
    // A red 15-bit texture whose column 0 is dark, drawn mirrored: u runs from 15 at the left edge to 0 at the right
    // one, which the PS1 does not draw, so it never shows column 0.
    std::vector<u16> texture(16 * 16, 0x001F);
    for (u32 y = 0; y < 16; ++y)
        texture[16 * y] = getPixel(2, 2, 2);
    scene.renderer->loadImage({768, 0, 16, 16}, texture);
    const GameAddr quad = scene.packets.add({0x2D000000, getXy(10, 10), 0x000F, getXy(20, 10), 0x10Cu << 16,
        getXy(10, 20), 0x0F0F, getXy(20, 20), 0x0F00});
    for (u32 i = 0; i < 4; ++i) {
        const s32 x = i & 1 ? 20 : 10, y = i & 2 ? 20 : 10;
        table.store(quad + 8 + 8 * i, {getXy(x, y), static_cast<float>(x), static_cast<float>(y)});
    }
    scene.renderer->drawPacket(quad);
    const DisplayState shown{{0, 0, 320, 240}, false, true};
    scene.renderer->setDisplay(shown);
    scene.renderer->setDisplay(shown);
    scene.sync();
    Screen screen;
    const std::vector<u32> pixels = scene.renderer->readScreen(screen);
    const u32 *row = &pixels[60 * screen.width];
    const u32 red = row[4 * 15] & 0xFFFFFF;
    // The quad grows to x 20.5, over the target columns at 20 and 20.25.
    for (u32 x = 4 * 19; x < 4 * 20 + 2; ++x)
        CHECK_MESSAGE((row[x] & 0xFFFFFF) == red, "column ", x);
}

TEST_CASE("the cropped picture at an integer scale fills a window of the cropped size") {
    for (const OverscanCrop crop : {OverscanCrop::none, OverscanCrop::safeArea}) {
        const DisplaySettings display{.scale = 5, .integerScale = true, .overscanCrop = crop};
        const SDL_Point shown = getShownSize(crop);
        const u32 width = static_cast<u32>(shown.x) * display.scale, height = static_cast<u32>(shown.y) * display.scale;
        const SDL_Rect area = getPictureRect(width, height, display);
        CHECK(area.x == 0);
        CHECK(area.y == 0);
        CHECK(area.w == static_cast<s32>(width));
        CHECK(area.h == static_cast<s32>(height));
    }
}

namespace {
// The RGBA8 pixel of a screen at PS1 pixel x, y.
u32 readScreenPixel(Scene &scene, const Screen &screen, u32 x, u32 y) {
    const std::vector<u32> pixels = readTexture(scene.gpu.device, screen.texture, screen.width, screen.height);
    const u32 scale = screen.height / screenHeight;
    return pixels[y * scale * screen.width + x * scale] & 0xFFFFFF;
}
constexpr u32 screenRed = 0x0000FF;
// The draw area (E3, E4) over a 320x240 buffer at y `top`, and the draw offset (E5) to it.
void setBuffer(Scene &scene, s32 top) {
    scene.draw({0xE3000000 | static_cast<u32>(top) << 10, 0xE4000000 | static_cast<u32>(top + 239) << 10 | 319,
        0xE5000000 | static_cast<u32>(top) << 11});
}
}

TEST_CASE("frame interpolation draws a 2D sprite half its move between two frames") {
    Scene scene({.frameInterpolation = true});
    scene.display.refreshRate = 60;
    // Frame 1 in the top buffer, frame 2 in the bottom one with the sprite 2 pixels right: the same OT place.
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    setBuffer(scene, 0);
    scene.draw({0x600000FF, getXy(100, 50), getXy(8, 8)});
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.renderer->clearImage({0, 240, 320, 240}, 0);
    setBuffer(scene, 240);
    scene.draw({0x600000FF, getXy(102, 50), getXy(8, 8)});
    scene.sync();
    REQUIRE(scene.renderer->inBetweenCount == 1);
    const Screen between = scene.renderer->inBetweens[0];
    CHECK(readScreenPixel(scene, between, 100, 50) == 0);
    CHECK(readScreenPixel(scene, between, 101, 50) == screenRed);
    CHECK(readScreenPixel(scene, between, 108, 50) == screenRed);
    CHECK(readScreenPixel(scene, between, 109, 50) == 0);
    // The frame shown is VRAM's, unmoved.
    Screen screen;
    REQUIRE(scene.display.getNextDue());
    REQUIRE(scene.display.takeScreen(screen, *scene.display.getNextDue()));
    CHECK(readScreenPixel(scene, screen, 100, 50) == screenRed);
    CHECK(readScreenPixel(scene, screen, 108, 50) == 0);
    // A frame with nothing moved has no images between.
    scene.renderer->setDisplay({{0, 240, 320, 240}, false, true});
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    setBuffer(scene, 0);
    scene.draw({0x600000FF, getXy(102, 50), getXy(8, 8)});
    scene.sync();
    CHECK(scene.renderer->inBetweenCount == 0);
}

TEST_CASE("frame interpolation pairs the 2D map's tiles when its wide only draws change in number") {
    Scene scene({.frameInterpolation = true, .widescreen = Widescreen::wide16x9});
    scene.display.refreshRate = 60;
    const s32 offset = (428 - 320) / 2;
    // Each frame: a tile with the wide only draws after it, then two tiles in the same OT entry, 2 pixels right in the
    // second frame, which has one wide only draw more.
    const auto drawFrame = [&](s32 y, s32 move, u32 wideCount) {
        const GameAddr second = scene.packets.add({0x60FF0000, getXy(120 + move, 50), getXy(8, 8)});
        const GameAddr first = scene.packets.add({0x600000FF, getXy(100 + move, 50), getXy(8, 8)}, second);
        const GameAddr anchor = scene.packets.add({0x6000FF00, getXy(move, 100), getXy(8, 8)}, first);
        std::vector<u32> wide;
        for (u32 i = 0; i < wideCount; ++i)
            wide.insert(wide.end(), {0x6000FF00, getXy(-16 * static_cast<s32>(i + 1) + move, 100), getXy(8, 8)});
        scene.renderer->addWideRange(anchor, 16);
        scene.renderer->addWideDraws(anchor, wide);
        scene.renderer->clearImage({0, y, 320, 240}, 0);
        setBuffer(scene, static_cast<u32>(y));
        scene.renderer->drawOTag(anchor);
        scene.sync();
        scene.renderer->setDisplay({{0, y, 320, 240}, false, true});
    };
    drawFrame(0, 0, 1);
    drawFrame(240, 2, 2);
    REQUIRE(scene.renderer->inBetweenCount == 1);
    const Screen between = scene.renderer->inBetweens[0];
    CHECK(readScreenPixel(scene, between, offset + 100, 50) == 0);
    CHECK(readScreenPixel(scene, between, offset + 101, 50) == screenRed);
    CHECK(readScreenPixel(scene, between, offset + 121, 50) != 0);
}

TEST_CASE("frame interpolation moves 3D points as the camera between two views sees them") {
    // View 1 looks down +z from z -1000; view 2 has turned 11.25 degrees about y and moved 100 along x.
    const float angle = 11.25f * 3.14159265f / 180.0f, distance = 150.0f;
    const auto getView = [&](float turn, float x) {
        FrameView view;
        view.rotation = {std::cos(turn), 0, -std::sin(turn), 0, 1, 0, std::sin(turn), 0, std::cos(turn)};
        // t = -R p with the camera at (x, 0, -1000).
        view.translation = {-(view.rotation[0] * x + view.rotation[2] * -1000.0f), 0,
            -(view.rotation[6] * x + view.rotation[8] * -1000.0f)};
        view.distance = distance;
        view.valid = true;
        return view;
    };
    const auto toCamera = [](const FrameView &view, std::array<float, 3> w) {
        const auto &m = view.rotation;
        return std::array<float, 3>{m[0] * w[0] + m[1] * w[1] + m[2] * w[2] + view.translation[0],
            m[3] * w[0] + m[4] * w[1] + m[5] * w[2] + view.translation[1],
            m[6] * w[0] + m[7] * w[1] + m[8] * w[2] + view.translation[2]};
    };
    Redraw redraw;
    redraw.startFrame({0, 0, 320, 240}, 0, 0);
    redraw.getCurrent()->view = getView(0, 0);
    redraw.startFrame({0, 240, 320, 240}, 0, 0);
    KeptFrame &frame = *redraw.getCurrent();
    frame.view = getView(angle, 100);
    const std::array<std::array<float, 3>, 3> world = {{{-200, -100, 500}, {300, -50, 800}, {0, 200, 600}}};
    KeptDraw draw;
    draw.state.offsetX = 160;
    draw.state.offsetY = 240 + 120;
    draw.firstWord = 0;
    draw.wordCount = 4;
    draw.is3d = true;
    draw.pointMask = 7;
    frame.words = {0x220000FF, 0, 0, 0};
    for (u32 i = 0; i < 3; ++i) {
        const auto c = toCamera(frame.view, world[i]);
        const float x = distance * c[0] / c[2], y = distance * c[1] / c[2];
        const u32 word = getXy(static_cast<s32>(std::floor(x)), static_cast<s32>(std::floor(y)));
        frame.words[1 + i] = word;
        draw.points[i] = {word, x, y, c[0], c[1], c[2]};
    }
    frame.draws.push_back(draw);
    std::vector<DrawVertex> vertices;
    std::vector<RedrawSpan> spans;
    redraw.buildImage(frame, 1, 0.5f, true, {nullptr, true, false}, 0, 240, 320, false, vertices, spans);
    REQUIRE(vertices.size() == 3);
    const FrameView middle = getView(angle / 2, 50);
    for (u32 i = 0; i < 3; ++i) {
        const auto c = toCamera(middle, world[i]);
        const float x = 160 + distance * c[0] / c[2], y = 360 + distance * c[1] / c[2];
        const bool found = std::any_of(vertices.begin(), vertices.end(), [&](const DrawVertex &v) {
            return std::abs(v.x + v.subX / 256.0f - x) < 0.02f && std::abs(v.y + v.subY / 256.0f - y) < 0.02f;
        });
        CHECK_MESSAGE(found, "vertex " << i << " at " << x << "," << y);
    }
    // At t = 1 the points are frame 2's.
    vertices.clear();
    spans.clear();
    redraw.buildImage(frame, 1, 1.0f, true, {nullptr, true, false}, 0, 240, 320, false, vertices, spans);
    REQUIRE(vertices.size() == 3);
    for (u32 i = 0; i < 3; ++i) {
        const float x = 160 + draw.points[i].x, y = 360 + draw.points[i].y;
        CHECK(std::any_of(vertices.begin(), vertices.end(), [&](const DrawVertex &v) {
            return std::abs(v.x + v.subX / 256.0f - x) < 0.02f && std::abs(v.y + v.subY / 256.0f - y) < 0.02f;
        }));
    }
}

TEST_CASE("a frame set early is due at its vblank's place on the timeline of the frames before it") {
    Display display;
    using namespace std::chrono_literals;
    const Display::Clock::time_point start{};
    display.setScreen({nullptr, 1, 1}, start + 10ms);
    Screen screen;
    REQUIRE(display.takeScreen(screen, start + 10ms));
    // Vblanks released in bursts: the next frame two vblanks on comes 10 ms early and waits for its place.
    display.vblanks += 2;
    display.setScreen({nullptr, 2, 1}, start + 33ms);
    const auto place = start + 10ms + std::chrono::duration_cast<Display::Clock::duration>(
        std::chrono::duration<double>(2 / vblankRate));
    REQUIRE(display.getNextDue());
    const auto due = *display.getNextDue();
    CHECK(due < place);
    CHECK(due > place - 1ms);
    CHECK_FALSE(display.takeScreen(screen, start + 40ms));
    REQUIRE(display.takeScreen(screen, due));
    CHECK(screen.width == 2);
    // One later than its place is due at once.
    display.vblanks += 2;
    display.setScreen({nullptr, 3, 1}, start + 90ms);
    REQUIRE(display.takeScreen(screen, start + 90ms));
    CHECK(screen.width == 3);
}

TEST_CASE("widescreen draws the 2D map's packets across the wide screen and its wide only draws after them") {
    Scene scene({.widescreen = Widescreen::wide16x9});
    const u32 offset = (428 - 320) / 2;
    // Two rectangles left of the 4:3 frame: one from a packet the map gives as wide, one not.
    const GameAddr map = scene.packets.add({0x600000FF, getXy(-20, 10), getXy(8, 8)});
    const GameAddr other = scene.packets.add({0x600000FF, getXy(-20, 50), getXy(8, 8)});
    const std::array<u32, 3> wideOnly = {0x6000FF00, getXy(-40, 10), getXy(8, 8)};
    scene.renderer->addWideRange(map, 16);
    scene.renderer->addWideDraws(map, wideOnly);
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    setBuffer(scene, 0);
    scene.renderer->drawPacket(map);
    scene.renderer->drawPacket(other);
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.sync();
    Screen screen;
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    CHECK(readScreenPixel(scene, screen, offset - 20, 10) == screenRed);
    CHECK(readScreenPixel(scene, screen, offset - 40, 10) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, offset - 20, 50) == 0);
    // VRAM has neither.
    CHECK(scene.renderer->readVram({0, 10, 1, 1})[0] == 0);
    // The next frame without them draws the packet in the 4:3 frame only.
    scene.renderer->clearImage({0, 240, 320, 240}, 0);
    setBuffer(scene, 240);
    scene.renderer->drawPacket(map);
    scene.sync();
    scene.renderer->setDisplay({{0, 240, 320, 240}, false, true});
    scene.sync();
    REQUIRE(scene.display.takeScreen(screen));
    CHECK(readScreenPixel(scene, screen, offset - 20, 10) == 0);
    CHECK(readScreenPixel(scene, screen, offset - 40, 10) == 0);
}

TEST_CASE("widescreen moves the frame art to the screen's edges and draws 3D or the frame's fill below the 3D view") {
    Scene scene({.widescreen = Widescreen::wide16x9});
    ScreenTable &table = getGte().screenTable;
    REQUIRE(table.isEnabled());
    const s32 offset = (428 - 320) / 2;
    const GameAddr side = scene.packets.add({0x60FF0000, getXy(0, 0), getXy(16, 240)});
    const GameAddr bar = scene.packets.add({0x2800FF00, getXy(0, 230), getXy(320, 230), getXy(0, 240), getXy(320, 240)});
    scene.renderer->addWideFrameRange(side, 12, 16);
    scene.renderer->addWideFrameRange(bar, 20, 16);
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    scene.renderer->moveImage({0, 0, 2, 1}, 0, 0);
    setBuffer(scene, 0);
    // The frame art's left side and a bar across the bottom, after a panel under the left side and a 3D triangle with
    // the draw area ending at row 135.
    scene.draw({0x60FFFFFF, getXy(2, 20), getXy(8, 8)});
    const GameAddr triangle = scene.packets.add({0x200000FF, getXy(100, 10), getXy(200, 10), getXy(150, 100)});
    // A second 3D triangle left of the 4:3 picture, below the draw area: drawn in the side below the 3D view.
    const GameAddr below = scene.packets.add({0x200000FF, getXy(-50, 140), getXy(-10, 140), getXy(-50, 180)});
    const auto store = [&](GameAddr packet, const std::array<std::pair<s32, s32>, 3> &corners) {
        for (u32 i = 0; i < 3; ++i)
            table.store(packet + 8 + 4 * i, {getXy(corners[i].first, corners[i].second),
                                                static_cast<float>(corners[i].first),
                                                static_cast<float>(corners[i].second), 1, 1, 100});
    };
    store(triangle, {{{100, 10}, {200, 10}, {150, 100}}});
    store(below, {{{-50, 140}, {-10, 140}, {-50, 180}}});
    scene.draw({0xE4000000 | 135u << 10 | 319});
    scene.renderer->drawPacket(triangle);
    scene.renderer->drawPacket(below);
    scene.draw({0xE4000000 | 239u << 10 | 319});
    scene.renderer->drawPacket(side);
    scene.renderer->drawPacket(bar);
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.sync();
    Screen screen;
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    CHECK(readScreenPixel(scene, screen, 2, 100) == 0xFF0000);
    CHECK(readScreenPixel(scene, screen, 2, 235) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, 425, 235) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, offset + 4, 22) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 4, 100) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 4, 200) == 0xFF0000);
    CHECK(readScreenPixel(scene, screen, 30, 100) == 0);
    CHECK(readScreenPixel(scene, screen, 30, 200) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 150, 20) == screenRed);
    CHECK(readScreenPixel(scene, screen, 30, 142) == screenRed);
    // VRAM has the 4:3 frame as drawn.
    CHECK(scene.renderer->readVram({4, 22, 1, 1})[0] == 0x7C00);
}

TEST_CASE("widescreen fades the 3D drawn below the 3D view with the rest of the 3D") {
    Scene scene({.widescreen = Widescreen::wide16x9});
    ScreenTable &table = getGte().screenTable;
    REQUIRE(table.isEnabled());
    const GameAddr side = scene.packets.add({0x60FF0000, getXy(0, 0), getXy(16, 240)});
    scene.renderer->addWideFrameRange(side, 12, 16);
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    scene.renderer->moveImage({0, 0, 2, 1}, 0, 0);
    setBuffer(scene, 0);
    const GameAddr below = scene.packets.add({0x200000FF, getXy(-50, 140), getXy(-10, 140), getXy(-50, 180)});
    const GameAddr triangle = scene.packets.add({0x200000FF, getXy(100, 10), getXy(200, 10), getXy(150, 100)});
    const auto store = [&](GameAddr packet, const std::array<std::pair<s32, s32>, 3> &corners) {
        for (u32 i = 0; i < 3; ++i)
            table.store(packet + 8 + 4 * i, {getXy(corners[i].first, corners[i].second),
                                                static_cast<float>(corners[i].first),
                                                static_cast<float>(corners[i].second), 1, 1, 100});
    };
    store(triangle, {{{100, 10}, {200, 10}, {150, 100}}});
    store(below, {{{-50, 140}, {-10, 140}, {-50, 180}}});
    scene.draw({0xE4000000 | 135u << 10 | 319});
    scene.renderer->drawPacket(triangle);
    scene.renderer->drawPacket(below);
    // A half transparent black fade over the 3D view.
    scene.draw({0xE1000000 | 2u << 5});
    scene.draw({0x62808080, getXy(0, 0), getXy(320, 135)});
    scene.draw({0xE4000000 | 239u << 10 | 319});
    scene.renderer->drawPacket(side);
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.sync();
    Screen screen;
    REQUIRE(scene.display.takeScreen(screen));
    const u32 inView = readScreenPixel(scene, screen, 54 + 150, 20), beside = readScreenPixel(scene, screen, 30, 142);
    CHECK(inView != screenRed);
    CHECK(beside != screenRed);
    CHECK(beside != 0);
}

TEST_CASE("widescreen moves HUD panels and the text inside them to the wide screen's edge on their side") {
    Scene scene({.widescreen = Widescreen::wide16x9});
    const s32 offset = (428 - 320) / 2;
    // A panel left of the centre, one across it, and a glyph inside the first after it.
    const GameAddr left = scene.packets.add({0x600000FF, getXy(20, 20), getXy(60, 20)});
    const GameAddr across = scene.packets.add({0x600000FF, getXy(140, 20), getXy(40, 20)});
    const GameAddr glyph = scene.packets.add({0x6000FF00, getXy(30, 24), getXy(8, 8)});
    scene.renderer->addWidePanel(left, 12);
    scene.renderer->addWidePanel(across, 12);
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    scene.renderer->moveImage({0, 0, 2, 1}, 0, 0);
    setBuffer(scene, 0);
    scene.renderer->drawPacket(left);
    scene.renderer->drawPacket(across);
    scene.renderer->drawPacket(glyph);
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.sync();
    Screen screen;
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    CHECK(readScreenPixel(scene, screen, 20, 21) == screenRed);
    CHECK(readScreenPixel(scene, screen, offset + 70, 21) == 0);
    CHECK(readScreenPixel(scene, screen, 32, 26) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, offset + 32, 26) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 150, 21) == screenRed);
}

TEST_CASE("with the safe area, widescreen moves HUD panels only to the edge of the picture shown") {
    applyOverscanCrop(OverscanCrop::safeArea);
    Scene scene({.widescreen = Widescreen::wide16x9});
    const s32 offset = (428 - 320) / 2, hidden = (428 - 384) / 2;
    CHECK(scene.renderer->getWideHudMargin() == offset - hidden);
    const GameAddr left = scene.packets.add({0x600000FF, getXy(20, 20), getXy(60, 20)});
    scene.renderer->addWidePanel(left, 12);
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    scene.renderer->moveImage({0, 0, 2, 1}, 0, 0);
    setBuffer(scene, 0);
    scene.renderer->drawPacket(left);
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.sync();
    applyOverscanCrop(OverscanCrop::none);
    Screen screen;
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    CHECK(readScreenPixel(scene, screen, hidden + 20, 21) == screenRed);
    CHECK(readScreenPixel(scene, screen, 20, 21) == 0);
}

TEST_CASE("widescreen draws 3D across the wide screen and the rest centred") {
    Scene scene({.geometryPrecision = GeometryPrecision::subpixel, .widescreen = Widescreen::wide16x9});
    ScreenTable &table = getGte().screenTable;
    REQUIRE(table.isEnabled());
    scene.renderer->clearImage({0, 0, 320, 240}, 0);
    // The game's move of 2x1 at 0,0 onto itself each frame keeps the frame.
    scene.renderer->moveImage({0, 0, 2, 1}, 0, 0);
    setBuffer(scene, 0);
    // A 3D triangle from x -100 to 400 (its points in the screen table) and a 2D rectangle at the left edge.
    const GameAddr triangle =
        scene.packets.add({0x200000FF, getXy(-100, 10), getXy(400, 10), getXy(150, 100)});
    const std::array<std::pair<s32, s32>, 3> corners = {{{-100, 10}, {400, 10}, {150, 100}}};
    for (u32 i = 0; i < 3; ++i)
        table.store(triangle + 8 + 4 * i, {getXy(corners[i].first, corners[i].second),
                                              static_cast<float>(corners[i].first), static_cast<float>(corners[i].second),
                                              1, 1, 100});
    scene.renderer->drawPacket(triangle);
    scene.draw({0x6000FF00, getXy(0, 150), getXy(8, 8)});
    scene.sync();
    scene.renderer->setDisplay({{0, 0, 320, 240}, false, true});
    scene.sync();
    Screen screen;
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    const u32 offset = (428 - 320) / 2;
    CHECK(readScreenPixel(scene, screen, 2, 12) == screenRed);
    CHECK(readScreenPixel(scene, screen, 425, 12) == screenRed);
    CHECK(readScreenPixel(scene, screen, offset, 150) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, offset - 1, 150) == 0);
    CHECK(readScreenPixel(scene, screen, 2, 150) == 0);
    // A frame VRAM changed outside the kept draws shows as VRAM has it, centred.
    scene.renderer->clearImage({0, 240, 320, 240}, 0);
    setBuffer(scene, 240);
    scene.renderer->drawPacket(triangle);
    scene.load({0, 300, 1, 1}, {0x7FFF});
    scene.sync();
    scene.renderer->setDisplay({{0, 240, 320, 240}, false, true});
    scene.sync();
    REQUIRE(scene.display.takeScreen(screen));
    CHECK(readScreenPixel(scene, screen, 2, 12) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 10, 12) == screenRed);
}

TEST_CASE("widescreen widens a full screen effect and puts black bars beside a picture over the 3D") {
    Scene scene({.widescreen = Widescreen::wide16x9});
    ScreenTable &table = getGte().screenTable;
    const u32 offset = (428 - 320) / 2;
    const auto drawFrame = [&](u32 y, bool picture) {
        scene.renderer->clearImage({0, static_cast<s32>(y), 320, 240}, 0);
        setBuffer(scene, y);
        const GameAddr triangle =
            scene.packets.add({0x200000FF, getXy(-100, 10), getXy(400, 10), getXy(150, 200)});
        const std::array<std::pair<s32, s32>, 3> corners = {{{-100, 10}, {400, 10}, {150, 200}}};
        for (u32 i = 0; i < 3; ++i)
            table.store(triangle + 8 + 4 * i, {getXy(corners[i].first, corners[i].second),
                                                  static_cast<float>(corners[i].first),
                                                  static_cast<float>(corners[i].second), 1, 1, 100});
        scene.renderer->drawPacket(triangle);
        if (picture) {
            scene.renderer->clearImage({512, 0, 256, 256}, 0x00FF00);
            scene.draw({0xE1000000 | 8 | 2 << 7});
            scene.draw({0x657F7F7F, getXy(0, 0), 0, getXy(320, 240)});
        } else {
            scene.draw({0x6000FF00, getXy(0, 100), getXy(320, 120)});
        }
        scene.sync();
        scene.renderer->setDisplay({{0, static_cast<s32>(y), 320, 240}, false, true});
        scene.sync();
    };
    Screen screen;
    // An untextured rectangle across the 4:3 picture spans the wide one.
    drawFrame(0, false);
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    CHECK(readScreenPixel(scene, screen, 2, 160) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, 425, 160) == 0x00FF00);
    CHECK(readScreenPixel(scene, screen, 2, 12) == screenRed);
    // An opaque picture over all of the 3D leaves black at the sides, not the 3D beside it.
    drawFrame(240, true);
    REQUIRE(scene.display.takeScreen(screen));
    CHECK(readScreenPixel(scene, screen, 2, 12) == 0);
    CHECK(readScreenPixel(scene, screen, 425, 12) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 150, 12) != screenRed);
}

TEST_CASE("widescreen keeps HUD panels at their 4:3 places over a picture that covers the 3D") {
    Scene scene({.widescreen = Widescreen::wide16x9});
    ScreenTable &table = getGte().screenTable;
    const u32 offset = (428 - 320) / 2;
    const GameAddr panel = scene.packets.add({0x600000FF, getXy(20, 20), getXy(30, 20)});
    const auto drawFrame = [&](u32 y, bool picture) {
        scene.renderer->addWidePanel(panel, 12);
        scene.renderer->clearImage({0, static_cast<s32>(y), 320, 240}, 0);
        setBuffer(scene, y);
        const GameAddr triangle =
            scene.packets.add({0x20FFFFFF, getXy(-100, 10), getXy(400, 10), getXy(150, 200)});
        const std::array<std::pair<s32, s32>, 3> corners = {{{-100, 10}, {400, 10}, {150, 200}}};
        for (u32 i = 0; i < 3; ++i)
            table.store(triangle + 8 + 4 * i, {getXy(corners[i].first, corners[i].second),
                                                  static_cast<float>(corners[i].first),
                                                  static_cast<float>(corners[i].second), 1, 1, 100});
        scene.renderer->drawPacket(triangle);
        if (picture) {
            scene.renderer->clearImage({512, 0, 256, 256}, 0x00FF00);
            scene.draw({0xE1000000 | 8 | 2 << 7});
            scene.draw({0x657F7F7F, getXy(0, 0), 0, getXy(320, 240)});
        }
        scene.renderer->drawPacket(panel);
        scene.sync();
        scene.renderer->setDisplay({{0, static_cast<s32>(y), 320, 240}, false, true});
        scene.sync();
    };
    Screen screen;
    drawFrame(0, false);
    REQUIRE(scene.display.takeScreen(screen));
    REQUIRE(screen.width == 428);
    CHECK(readScreenPixel(scene, screen, 20, 21) == screenRed);
    drawFrame(240, true);
    REQUIRE(scene.display.takeScreen(screen));
    CHECK(readScreenPixel(scene, screen, 20, 21) == 0);
    CHECK(readScreenPixel(scene, screen, offset + 20, 21) == screenRed);
    CHECK(readScreenPixel(scene, screen, offset + 60, 21) == 0x00FF00);
}

namespace {
// A kept 2D sprite at x,y with texture word `texture`, the `order`th draw hanging from OT entry `slot`.
KeptDraw makeSprite(u32 slot, u32 order, s32 x, s32 y, u32 texture) {
    KeptDraw draw;
    draw.code = 0x64;
    draw.slot = slot;
    draw.order = order;
    draw.x = x;
    draw.y = y;
    draw.texture = texture;
    return draw;
}

KeptFrame &keepFrame(Redraw &redraw, u64 serial, std::vector<KeptDraw> draws) {
    KeptFrame &frame = redraw.frames[serial % Redraw::frameCount];
    frame = {};
    frame.serial = serial;
    frame.clean = true;
    frame.draws = std::move(draws);
    return frame;
}
}

TEST_CASE("a 2D draw that jumps from rest snaps, and draws that stay keep their place when others come") {
    Redraw redraw;
    keepFrame(redraw, 1, {makeSprite(8, 0, 100, 50, 1), makeSprite(8, 1, 40, 100, 2), makeSprite(8, 2, 52, 100, 3)});
    // The cursor moves a row down and a prompt is drawn before the two letters, so their order in the entry changes.
    KeptFrame &next = keepFrame(redraw, 2, {makeSprite(8, 0, 100, 66, 1), makeSprite(8, 1, 10, 10, 9),
                                               makeSprite(8, 2, 40, 100, 2), makeSprite(8, 3, 52, 100, 3)});
    redraw.pairDraws(next, 0);
    for (const KeptDraw &draw : next.draws)
        CHECK((draw.moveX == 0 && draw.moveY == 0));
    CHECK_FALSE(redraw.hasMotion(next));
}

TEST_CASE("2D map tiles keep their move when the scroll passes a tile's width") {
    // Tiles 16 apart in one OT entry move 2 pixels a frame; past a tile's width each tile takes its left neighbour's
    // texture, so tile k's pair from its order is 14 pixels the other way or another texture.
    const auto keepTiles = [](Redraw &redraw, u64 serial, s32 scroll, std::array<u32, 4> textures) -> KeptFrame & {
        std::vector<KeptDraw> draws;
        for (u32 k = 0; k < 4; ++k)
            draws.push_back(makeSprite(8, k, 16 * static_cast<s32>(k) + scroll, 50, textures[k]));
        return keepFrame(redraw, serial, std::move(draws));
    };
    Redraw redraw;
    keepTiles(redraw, 1, 12, {1, 1, 2, 3});
    redraw.pairDraws(keepTiles(redraw, 2, 14, {1, 1, 2, 3}), 0);
    KeptFrame &third = keepTiles(redraw, 3, 0, {7, 1, 1, 2});
    redraw.pairDraws(third, 0);
    for (const KeptDraw &draw : third.draws)
        CHECK((draw.moveX == 2 && draw.moveY == 0));
}

TEST_CASE("a 2D draw moving on keeps its move") {
    Redraw redraw;
    keepFrame(redraw, 1, {makeSprite(8, 0, 100, 50, 1)});
    redraw.pairDraws(keepFrame(redraw, 2, {makeSprite(8, 0, 102, 50, 1)}), 0);
    KeptFrame &third = keepFrame(redraw, 3, {makeSprite(8, 0, 110, 50, 1)});
    redraw.pairDraws(third, 0);
    CHECK(third.draws[0].moveX == 8);
    CHECK(redraw.hasMotion(third));
}

namespace {
SubmitRecord getRecord(u64 hash, const VramRect &writes) {
    SubmitRecord record;
    record.hash = hash;
    record.vramWrites.set(writes);
    return record;
}

constexpr VramRect topBuffer{0, 0, 320, 240}, bottomBuffer{0, 240, 320, 240};

// A double buffered frame: a fill, then a red rectangle at x in the buffer at `top`, its sample reads at 768,0.
void drawFrame(Scene &scene, s32 top, s32 x) {
    scene.renderer->clearImage({0, top, 320, 240}, 0);
    setBuffer(scene, top);
    scene.draw({0xE100010C, 0x600000FF, getXy(x, 50), getXy(8, 8)});
    scene.draw({0x65808080, getXy(x, 60), 0, getXy(2, 1)});
    scene.sync();
    scene.renderer->setDisplay({{0, top, 320, 240}, false, true});
}
}

TEST_CASE("a submit repeats the one two before when the one between writes elsewhere") {
    SubmitHistory history;
    const SubmitRecord front = getRecord(1, topBuffer), back = getRecord(2, bottomBuffer);
    CHECK(history.findRepeat(front) == 0);
    history.add(front, false);
    history.add(back, false);
    CHECK(history.findRepeat(front) == 1);
    CHECK(history.findRepeat(getRecord(3, topBuffer)) == 0);
    SubmitRecord changed = front;
    changed.repeatable = false;
    CHECK(history.findRepeat(changed) == 0);
}

TEST_CASE("a submit does not repeat one when a submit since wrote what it reads or writes") {
    const SubmitRecord front = getRecord(1, topBuffer);
    for (u32 kind = 0; kind < 4; ++kind) {
        CAPTURE(kind);
        SubmitHistory history;
        history.add(front, false);
        // The submit between draws into a texture page at 768,0 and refreshes the sample copy there.
        SubmitRecord between = getRecord(2, {768, 0, 64, 64});
        between.sampleWrites.set({768, 0, 64, 64});
        history.add(between, false);
        SubmitRecord again = front;
        if (kind == 0)
            again.vramReads.set({800, 10, 1, 1});
        else if (kind == 1)
            again.vramWrites.set({800, 10, 1, 1});
        else if (kind == 2)
            again.sampleReads.set({800, 10, 1, 1});
        else
            again.sampleWrites.set({800, 10, 1, 1});
        CHECK(history.findRepeat(again) == 0);
    }
}

TEST_CASE("a skipped submit writes nothing, and the history keeps the last submits") {
    SubmitHistory history;
    const SubmitRecord front = getRecord(1, topBuffer), back = getRecord(2, bottomBuffer);
    history.add(front, false);
    history.add(back, false);
    history.add(getRecord(3, bottomBuffer), true);
    CHECK(history.findRepeat(front) == 1);
    for (u64 hash = 10; hash < 10 + SubmitHistory::size; ++hash)
        history.add(getRecord(hash, {}), false);
    CHECK(history.findRepeat(front) == 0);
}

TEST_CASE("a still double buffered picture skips its VRAM work and keeps its pixels") {
    Scene scene;
    scene.load({768, 0, 2, 1}, {0x001F, 0x03E0});
    for (u32 frame = 0; frame < 6; ++frame)
        drawFrame(scene, frame % 2 * 240, 100);
    // Frames 3 to 5; frame 2 lacks frame 0's upload.
    CHECK(scene.renderer->skippedSubmits == 3);
    for (const s32 top : {0, 240}) {
        CHECK(scene.read(100, top + 50) == 0x001F);
        CHECK(scene.read(100, top + 60, 3) == std::vector<u16>{0x001F, 0x03E0, 0});
    }
    // A change draws again.
    drawFrame(scene, 0, 104);
    CHECK(scene.renderer->skippedSubmits == 3);
    CHECK(scene.read(100, 50) == 0);
    CHECK(scene.read(104, 50) == 0x001F);
}

TEST_CASE("a submit blending over pixels it did not fill draws each time") {
    Scene scene;
    for (u32 frame = 0; frame < 6; ++frame) {
        setBuffer(scene, frame % 2 * 240);
        scene.draw({0x620000F8, getXy(100, 50), getXy(8, 8)});
        scene.sync();
    }
    CHECK(scene.renderer->skippedSubmits == 0);
    // Frames 0, 2 and 4 average red 31 into the top buffer: 15, 23, 27.
    CHECK(scene.read(100, 50) == 27);
}

TEST_CASE("a still picture has no images between frames, though two frames before it differ") {
    Scene scene({.frameInterpolation = true});
    scene.display.refreshRate = 60;
    std::vector<u32> counts;
    for (u32 frame = 0; frame < 6; ++frame) {
        drawFrame(scene, frame % 2 * 240, 100 + frame % 2 * 2);
        counts.push_back(scene.renderer->inBetweenCount);
    }
    CHECK(counts == std::vector<u32>{0, 1, 1, 0, 0, 0});
    CHECK(scene.renderer->skippedSubmits == 4);
}
