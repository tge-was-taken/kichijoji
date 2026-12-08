#include "cd.h"
#include <algorithm>
#include <cstdint>
#include <doctest.h>
#include <fstream>

using namespace smt;

namespace {
alignas(16) u8 buffer[8 * sectorSize];

std::filesystem::path makeDisc() {
    const std::filesystem::path disc = std::filesystem::temp_directory_path() / "smt-cd-test";
    std::filesystem::create_directories(disc);
    std::ofstream manifest(disc / "manifest.tsv");
    manifest << "file\tlba\tsize\tsha256\nSYSTEM.CNF\t23\t68\tx\nDATA.BIN\t360\t" << 8 * sectorSize << "\tx\nMOVIE.STR\t900\t4096\t-\n";
    std::ofstream data(disc / "DATA.BIN", std::ios::binary);
    for (u32 sector = 0; sector < 8; ++sector)
        for (u32 i = 0; i < sectorSize; ++i)
            data.put(static_cast<char>(sector * 16 + i % 7));
    return disc;
}
}

TEST_CASE("files are found by their game names") {
    const Cd cd(makeDisc());
    const DiscFile *file = cd.findFile("\\DATA.BIN;1");
    REQUIRE(file);
    CHECK(file->lba == 360);
    CHECK(cd.findFile("DATA.BIN") == file);
    CHECK(cd.findFile("\\MISSING.BIN;1") == nullptr);
}

TEST_CASE("sector numbers and positions convert both ways") {
    u8 minute, second, frame;
    getPosition(360, minute, second, frame);
    CHECK(minute == 0x00);
    CHECK(second == 0x06);
    CHECK(frame == 0x60);
    CHECK(getSectorOfPosition(minute, second, frame) == 360);
}

TEST_CASE("a read completes at once with the file's bytes") {
    Cd cd(makeDisc());
    std::ranges::fill(buffer, 0xEE);
    cd.read(361, 3, static_cast<GameAddr>(reinterpret_cast<std::uintptr_t>(buffer)));
    CHECK(cd.getRemaining() == 0);
    CHECK(buffer[0] == 1 * 16);
    CHECK(buffer[sectorSize + 1] == 2 * 16 + 1);
    CHECK(buffer[3 * sectorSize] == 0xEE);
    // A sector no file holds fails.
    cd.read(5000, 1, static_cast<GameAddr>(reinterpret_cast<std::uintptr_t>(buffer)));
    CHECK(cd.getRemaining() == -1);
}
