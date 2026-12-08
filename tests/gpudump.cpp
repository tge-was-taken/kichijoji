#include "game.h"
#include "gpudump.h"
#include <doctest.h>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <memory>

using namespace smt;

namespace {
constexpr u32 linkEnd = 0xFFFFFF;

u32 getXy(s32 x, s32 y) { return static_cast<u32>(y & 0xFFFF) << 16 | static_cast<u32>(x & 0xFFFF); }

u32 getLength(std::initializer_list<u32> words) { return getCommandLength({words.begin(), words.size()}); }

// A renderer on the offscreen device, with packets in the game heap.
struct Scene {
    Memory memory;
    Gpu gpu{GpuMode::offscreen};
    Display display;
    std::unique_ptr<Renderer> renderer = std::make_unique<Renderer>(memory, gpu, display);
    u32 used = 0;

    void draw(std::initializer_list<u32> words) {
        const GameAddr address = memory.getAddress(memory.getHeap().data()) + used;
        at<u32>(address) = static_cast<u32>(words.size()) << 24 | linkEnd;
        u32 offset = 4;
        for (const u32 word : words) {
            at<u32>(address + offset) = word;
            offset += 4;
        }
        used += offset;
        renderer->drawPacket(address);
    }
    std::vector<u16> readAll() { return renderer->readVram({0, 0, vramWidth, vramHeight}); }
};

// Plays the dump at path to its end, or to command stopAfter. @return VRAM then
std::vector<u16> play(const std::string &path, u64 stopAfter, std::vector<u32> *cut = nullptr) {
    Scene scene;
    GpuDumpPlayer player(*scene.renderer);
    player.stopAfter = stopAfter;
    std::string error;
    REQUIRE(player.open(path, error));
    for (GpuDumpPlayer::Step step; (step = player.play()) != GpuDumpPlayer::Step::end;)
        if (step == GpuDumpPlayer::Step::stopped) {
            if (cut)
                *cut = player.getCut();
            break;
        }
    CHECK(player.skipped == 0);
    return scene.readAll();
}
}

TEST_CASE("command lengths") {
    CHECK(getLength({0x2C808080, 0, 0, 0, 0, 0, 0, 0, 0}) == 9);
    CHECK(getLength({0x2C808080, 0, 0}) == 0);
    CHECK(getLength({0x3C808080, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}) == 12);
    CHECK(getLength({0x40000000, 0, 0}) == 3);
    CHECK(getLength({0x50000000, 0, 0, 0}) == 4);
    CHECK(getLength({0x48000000, 0, 0, 0, 0x55555555, 0}) == 5);
    CHECK(getLength({0x48000000, 0, 0, 0}) == 0);
    CHECK(getLength({0x58000000, 0, 0, 0, 0x55555555}) == 5);
    CHECK(getLength({0x64808080, 0, 0, 0}) == 4);
    CHECK(getLength({0x74808080, 0, 0}) == 3);
    CHECK(getLength({0x02000000, 0, 0}) == 3);
    CHECK(getLength({0x80000000, 0, 0, 0}) == 4);
    CHECK(getLength({0xA0000000, 0, getXy(3, 1), 0, 0}) == 5);
    CHECK(getLength({0xA0000000, 0, getXy(3, 1), 0}) == 0);
    CHECK(getLength({0xE1000000}) == 1);
}

TEST_CASE("a written dump plays back to the same VRAM, and a cut to the VRAM at its command") {
    const std::string path = "gpudump-test.gpd";
    std::vector<u16> written;
    {
        Scene scene;
        const std::vector<u16> texture(16 * 16, 0x7C1F);
        scene.renderer->loadImage({640, 0, 16, 16}, texture);
        GpuDumpWriter writer(path);
        writer.begin(*scene.renderer);
        scene.draw({0xE1000600 | 10, 0xE3000000, 0xE4000000 | 511 << 10 | 1023, 0xE5000000});
        scene.draw({0x280000FF, getXy(10, 10), getXy(60, 12), getXy(8, 70), getXy(66, 64)});
        scene.draw({0x3800FF00, getXy(100, 100), 0x000000FF, getXy(150, 100), 0x00FF0000, getXy(100, 150), 0x00808080,
            getXy(150, 150)});
        writer.writeVsync();
        scene.draw({0x64808080, getXy(200, 20), 0, getXy(16, 16)});
        // The GPU rounds a fill's x down and width up to 16 pixels; the ClearImage native fills the rect as given.
        scene.renderer->clearImage({304, 300, 32, 8}, 0x0000FF);
        scene.renderer->moveImage({0, 0, 64, 64}, 400, 100);
        const std::vector<u16> pixels(5 * 3, 0x1234);
        scene.renderer->loadImage({500, 400, 5, 3}, pixels);
        scene.renderer->setDisplay({{0, 240, 320, 240}, false, true});
        writer.writeVsync();
        written = scene.readAll();
    }
    CHECK(play(path, 0) == written);

    std::vector<u32> cut;
    const std::vector<u16> stopped = play(path, 7, &cut);  // the upload and the state restore
    CHECK(stopped[100 * vramWidth + 100] == 0);
    const std::string cutPath = "gpudump-test-cut.gpd";
    {
        std::ofstream out(cutPath, std::ios::binary);
        out.write(reinterpret_cast<const char *>(cut.data()), static_cast<std::streamsize>(cut.size() * sizeof(u32)));
    }
    CHECK(play(cutPath, 0) == stopped);
    const std::vector<u16> polygon = play(path, 12);  // then four state words and the flat quad
    CHECK(polygon[11 * vramWidth + 11] == 0x001F);
    CHECK(polygon[110 * vramWidth + 110] == 0);
    std::remove(path.c_str());
    std::remove(cutPath.c_str());
}
