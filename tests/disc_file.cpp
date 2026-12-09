#include "disc_file.h"
#include "disc_image.h"
#include <doctest.h>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace smt;

namespace {
// Made from the image makeDisc returns; tests/disc/README.txt has the commands.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
constexpr u8 discZip[] = {
#embed "disc/disc.zip"
};
constexpr u8 disc7z[] = {
#embed "disc/disc.7z"
};
constexpr u8 discChd[] = {
#embed "disc/disc.chd"
};
constexpr u8 otherConsoleChd[] = {
#embed "disc/other-console.chd"
};
constexpr u8 discChdZip[] = {
#embed "disc/disc-chd.zip"
};
constexpr u8 patchZip[] = {
#embed "disc/patch.zip"
};
constexpr u8 patch7z[] = {
#embed "disc/patch.7z"
};
#pragma clang diagnostic pop

constexpr u32 sectorBytes = 2352;
constexpr u32 sectorCount = 24;
constexpr u32 rootLba = 18, configLba = 19, movieLba = 20, movieSectors = 2;
constexpr std::string_view configText = "BOOT = cdrom:\\SLPS_000.00;1\r\n";
constexpr std::string_view patchText = "patch bytes";

std::filesystem::path makeFolder(const char *name) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    return folder;
}

void writeFile(const std::filesystem::path &path, std::span<const u8> bytes) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void putU32Both(u8 *at, u32 value) {
    for (u32 i = 0; i < 4; ++i) {
        at[i] = static_cast<u8>(value >> 8 * i);
        at[7 - i] = static_cast<u8>(value >> 8 * i);
    }
}

u8 toBcd(u32 value) { return static_cast<u8>(value / 10 * 16 + value % 10); }

// A root directory record of `name`, with the XA form 2 attribute when `formTwo`.
std::vector<u8> makeRecord(std::string_view name, u32 lba, u32 size, bool formTwo) {
    const u32 nameBytes = static_cast<u32>(name.size()), pad = nameBytes % 2 == 0 ? 1 : 0;
    std::vector<u8> record(33 + nameBytes + pad + 14);
    record[0] = static_cast<u8>(record.size());
    putU32Both(&record[2], lba);
    putU32Both(&record[10], size);
    record[32] = static_cast<u8>(nameBytes);
    std::memcpy(&record[33], name.data(), nameBytes);
    u8 *xa = &record[33 + nameBytes + pad];
    xa[4] = formTwo ? 0x15 : 0x0D;
    xa[6] = 'X';
    xa[7] = 'A';
    return record;
}

// A raw mode 2 image: a volume descriptor, a root directory with SYSTEM.CNF and a form 2 movie, and filler sectors.
// The filler is pseudo-random: chdman 0.276 writes a .chd it can't read when the data compresses to almost nothing.
std::vector<u8> makeDisc() {
    std::vector<u8> image(sectorCount * sectorBytes);
    u32 random = 1;
    for (u32 lba = 0; lba < sectorCount; ++lba) {
        const std::span<u8, sectorBytes> sector(&image[lba * sectorBytes], sectorBytes);
        const bool formTwo = lba >= movieLba && lba < movieLba + movieSectors;
        sector[0x12] = sector[0x16] = formTwo ? 0x24 : 0x08;
        u8 *data = &sector[0x18];
        for (u32 i = 0; i < (formTwo ? 2324u : 2048u); ++i)
            data[i] = static_cast<u8>((random = random * 1103515245 + 12345) >> 16);
        if (lba == 16) {
            std::memset(data, 0, 2048);
            data[0] = 1;
            std::memcpy(&data[1], "CD001", 5);
            const std::vector<u8> root = makeRecord(std::string_view("\0", 1), rootLba, 2048, false);
            std::memcpy(&data[156], root.data(), 34);
        } else if (lba == rootLba) {
            std::memset(data, 0, 2048);
            const std::vector<u8> config = makeRecord("SYSTEM.CNF;1", configLba, static_cast<u32>(configText.size()), false);
            const std::vector<u8> movie = makeRecord("MOVIE.STR;1", movieLba, movieSectors * 2048, true);
            std::memcpy(data, config.data(), config.size());
            std::memcpy(data + config.size(), movie.data(), movie.size());
        } else if (lba == configLba) {
            std::memset(data, 0, 2048);
            std::memcpy(data, configText.data(), configText.size());
        }
        rebuildEcmSector(sector, formTwo ? EcmSectorType::modeTwoFormTwo : EcmSectorType::modeTwoFormOne);
        const u32 address = lba + 150;
        sector[0x0C] = toBcd(address / 75 / 60);
        sector[0x0D] = toBcd(address / 75 % 60);
        sector[0x0E] = toBcd(address % 75);
    }
    return image;
}

void putEcmCount(std::vector<u8> &out, u8 type, u32 count) {
    u8 byte = static_cast<u8>(type | (count & 0x1F) << 2);
    for (count >>= 5; count; count >>= 7) {
        out.push_back(byte | 0x80);
        byte = count & 0x7F;
    }
    out.push_back(byte);
}

// An ECM file of `image`, one record per sector; `typeCounts` counts the sectors of each type.
std::vector<u8> encodeEcm(std::span<const u8> image, std::array<u32, 4> &typeCounts) {
    std::vector<u8> out{'E', 'C', 'M', 0};
    const auto putRaw = [&](std::span<const u8> bytes) {
        putEcmCount(out, 0, static_cast<u32>(bytes.size() - 1));
        out.insert(out.end(), bytes.begin(), bytes.end());
    };
    size_t at = 0;
    for (; at + sectorBytes <= image.size(); at += sectorBytes) {
        const std::span<const u8> sector = image.subspan(at, sectorBytes);
        std::array<u8, sectorBytes> rebuilt;
        u8 type = 0;
        for (const u8 candidate : {1, 2, 3}) {
            if (sector[0x0F] != (candidate == 1 ? 1 : 2))
                continue;
            std::memcpy(rebuilt.data(), sector.data(), sectorBytes);
            std::memset(rebuilt.data(), 0, 12);
            rebuildEcmSector(rebuilt, static_cast<EcmSectorType>(candidate));
            const size_t from = candidate == 1 ? 0 : 0x10, size = candidate == 1 ? sectorBytes : 2336;
            if (std::memcmp(rebuilt.data() + from, sector.data() + from, size) == 0) {
                type = candidate;
                break;
            }
        }
        ++typeCounts[type];
        if (type == 0)
            putRaw(sector);
        else if (type == 1) {
            putEcmCount(out, 1, 0);
            out.insert(out.end(), sector.begin() + 0x0C, sector.begin() + 0x0F);
            out.insert(out.end(), sector.begin() + 0x10, sector.begin() + 0x810);
        } else {
            putRaw(sector.first(0x10));
            putEcmCount(out, type, 0);
            out.insert(out.end(), sector.begin() + 0x14, sector.begin() + (type == 2 ? 0x818 : 0x92C));
        }
    }
    if (at < image.size())
        putRaw(image.subspan(at));
    putEcmCount(out, 0, 0xFFFFFFFF);
    const u32 edc = updateEdc(0, image);
    for (u32 i = 0; i < 4; ++i)
        out.push_back(static_cast<u8>(edc >> 8 * i));
    return out;
}

std::vector<u8> readDisc(const std::filesystem::path &path) {
    std::vector<u8> bytes;
    ReadProgress progress;
    const std::string problem = readDiscImage(path, bytes, &progress);
    INFO(path.string());
    CHECK(problem == "");
    CHECK(progress.percent == -1);
    return bytes;
}
}

TEST_CASE("the synthetic disc opens") {
    DiscImage image;
    REQUIRE(image.open(makeDisc()) == "");
    const std::vector<u8> config = image.readFile("SYSTEM.CNF");
    CHECK(std::string(config.begin(), config.end()) == configText);
    REQUIRE(image.files.contains("MOVIE.STR"));
    CHECK(image.files["MOVIE.STR"].formTwo);
    // The fixtures are made from this file.
    writeFile(makeFolder("smt-disc-file-source") / "disc.bin", makeDisc());
}

TEST_CASE("a cue sheet names its bin") {
    CHECK(getCueImageName("REM x\r\nFILE \"Game (Japan).bin\" BINARY\r\n  TRACK 01 MODE2/2352\n") == "Game (Japan).bin");
    CHECK(getCueImageName("FILE game.bin BINARY\n") == "game.bin");
    CHECK(getCueImageName("TRACK 01 MODE2/2352\n") == "");
}

TEST_CASE("compressed and archived images read as the plain bin") {
    const std::filesystem::path folder = makeFolder("smt-disc-file");
    const std::vector<u8> disc = makeDisc();
    writeFile(folder / "disc.bin", disc);
    std::ofstream(folder / "disc.cue") << "FILE \"disc.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n";
    CHECK(readDisc(folder / "disc.bin") == disc);
    CHECK(readDisc(folder / "disc.cue") == disc);
    const std::pair<const char *, std::span<const u8>> fixtures[] = {
        {"disc.zip", discZip}, {"disc.7z", disc7z}, {"disc.chd", discChd}, {"disc-chd.zip", discChdZip}};
    for (const auto &[name, bytes] : fixtures) {
        writeFile(folder / name, bytes);
        CHECK(readDisc(folder / name) == disc);
        CHECK(getSetupFileKind(folder / name) == SetupFileKind::disc);
    }

    std::array<u32, 4> typeCounts{};
    writeFile(folder / "disc.bin.ecm", encodeEcm(disc, typeCounts));
    CHECK(typeCounts == std::array<u32, 4>{0, 0, sectorCount - movieSectors, movieSectors});
    CHECK(readDisc(folder / "disc.bin.ecm") == disc);
    // A cue naming a bin that is only there as .bin.ecm.
    std::filesystem::remove(folder / "disc.bin");
    CHECK(readDisc(folder / "disc.cue") == disc);
}

TEST_CASE("the patch reads from an xdelta, zip or 7z") {
    const std::filesystem::path folder = makeFolder("smt-disc-file-patch");
    const std::vector<u8> expected(patchText.begin(), patchText.end());
    writeFile(folder / "patch.xdelta", expected);
    writeFile(folder / "patch.zip", patchZip);
    writeFile(folder / "patch.7z", patch7z);
    writeFile(folder / "disc.zip", discZip);
    for (const char *name : {"patch.xdelta", "patch.zip", "patch.7z"}) {
        INFO(name);
        std::vector<u8> bytes;
        CHECK(readPatchFile(folder / name, bytes) == "");
        CHECK(bytes == expected);
        CHECK(getSetupFileKind(folder / name) == SetupFileKind::patch);
    }
    std::vector<u8> bytes;
    CHECK(readPatchFile(folder / "disc.zip", bytes) == "The archive has no English patch (.xdelta).");
    CHECK(readDiscImage(folder / "patch.zip", bytes, nullptr) == "The archive has no disc image (.cue and .bin, .iso or .chd).");
}

TEST_CASE("broken and unsupported files are refused with a short reason") {
    const std::filesystem::path folder = makeFolder("smt-disc-file-bad");
    std::vector<u8> bytes;
    const std::vector<u8> rar{'R', 'a', 'r', '!', 0x1A, 0x07, 0x01, 0x00};
    writeFile(folder / "disc.rar", rar);
    CHECK(readDiscImage(folder / "disc.rar", bytes, nullptr) == "RAR archives are not supported. Unpack it first.");
    std::vector<u8> zip(discZip, discZip + sizeof discZip);
    zip.resize(zip.size() / 2);
    writeFile(folder / "cut.zip", zip);
    CHECK(readDiscImage(folder / "cut.zip", bytes, nullptr) == "The archive is damaged.");
    std::vector<u8> chd(discChd, discChd + sizeof discChd);
    chd[chd.size() / 2] ^= 0xFF;
    writeFile(folder / "bad.chd", chd);
    CHECK(readDiscImage(folder / "bad.chd", bytes, nullptr) == "The .chd file is damaged.");
    writeFile(folder / "other.chd", std::vector<u8>(otherConsoleChd, otherConsoleChd + sizeof otherConsoleChd));
    CHECK(readDiscImage(folder / "other.chd", bytes, nullptr) == notPs1DiscText);
    std::array<u32, 4> typeCounts{};
    std::vector<u8> ecm = encodeEcm(makeDisc(), typeCounts);
    ecm[ecm.size() / 2] ^= 0xFF;
    writeFile(folder / "bad.ecm", ecm);
    CHECK(readDiscImage(folder / "bad.ecm", bytes, nullptr) == "The .ecm file is damaged.");
    CHECK(getSetupFileKind(folder / "disc.rar") == SetupFileKind::disc);
}

#if defined(SMT_DISC_IMAGE)
TEST_CASE("the Japanese image goes through ECM unchanged") {
    std::vector<u8> disc;
    REQUIRE(readDiscImage(SMT_DISC_IMAGE, disc, nullptr) == "");
    std::array<u32, 4> typeCounts{};
    const std::filesystem::path path = makeFolder("smt-disc-file-ecm") / "disc.bin.ecm";
    writeFile(path, encodeEcm(disc, typeCounts));
    INFO(typeCounts[0], " raw, ", typeCounts[2], " form 1, ", typeCounts[3], " form 2");
    CHECK(typeCounts[0] < disc.size() / sectorBytes / 100);
    CHECK(readDisc(path) == disc);
    std::filesystem::remove(path);
}
#endif
