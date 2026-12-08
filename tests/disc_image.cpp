#include "disc_image.h"
#include <doctest.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace smt;

namespace {
std::filesystem::path makeFolder(const char *name) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    return folder;
}

std::vector<u8> readFile(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// Every file `expected` has is in `actual` with the same bytes; manifest.tsv too when both have it.
void checkSameFiles(const std::filesystem::path &expected, const std::filesystem::path &actual) {
    u32 compared = 0;
    for (const auto &entry : std::filesystem::directory_iterator(expected)) {
        const std::string name = entry.path().filename().string();
        if (name != "manifest.tsv" && name.find('.') == std::string::npos)
            continue;
        INFO(name);
        if (name == "manifest.tsv" && !std::filesystem::exists(expected / "DATA.BIN"))
            continue;
        CHECK(readFile(entry.path()) == readFile(actual / name));
        ++compared;
    }
    CHECK(compared > 8);
}
}

TEST_CASE("a cue sheet names its bin") {
    const std::filesystem::path folder = makeFolder("smt-disc-image-cue");
    std::ofstream(folder / "game.cue") << "FILE \"Game (Japan).bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n";
    CHECK(getImageOfCue(folder / "game.cue") == folder / "Game (Japan).bin");
    CHECK(getImageOfCue(folder / "game.bin") == folder / "game.bin");
}

TEST_CASE("a file that is not a disc image is refused") {
    const std::filesystem::path folder = makeFolder("smt-disc-image-bad");
    std::ofstream(folder / "bad.bin", std::ios::binary) << std::string(64 * 1024, 'x');
    DiscVersion version;
    CHECK(extractDisc({folder / "bad.bin", {}}, folder / "out", version) == "This is not a PlayStation 1 disc.");
    CHECK(extractDisc({folder / "missing.bin", {}}, folder / "out", version).starts_with("Can't read"));
    CHECK(extractDisc({folder / "bad.bin", folder / "bad.bin"}, folder / "out", version).starts_with("The English patch needs"));
}

#if defined(SMT_DISC_IMAGE) && defined(SMT_DISC)
TEST_CASE("the Japanese image extracts to the build's disc files") {
    const std::filesystem::path out = makeFolder("smt-disc-image-ja");
    DiscVersion version = DiscVersion::unknown;
    REQUIRE(extractDisc({SMT_DISC_IMAGE, {}}, out, version) == "");
    CHECK(version == DiscVersion::japanese);
    checkSameFiles(SMT_DISC, out);
    std::filesystem::remove_all(out);
}
#endif

#if defined(SMT_DISC_IMAGE) && defined(SMT_ENGLISH_PATCH) && defined(SMT_DISC_EN)
TEST_CASE("the Japanese image and the patch extract to the English disc files") {
    const std::filesystem::path out = makeFolder("smt-disc-image-en");
    DiscVersion version = DiscVersion::unknown;
    REQUIRE(extractDisc({SMT_DISC_IMAGE, SMT_ENGLISH_PATCH}, out, version) == "");
    CHECK(version == DiscVersion::english);
    checkSameFiles(SMT_DISC_EN, out);
    std::filesystem::remove_all(out);
}
#endif

namespace {
// A disc of 18 sectors whose volume descriptor names an empty root directory at sector 17.
std::vector<u8> makeEmptyDisc(bool raw) {
    const u32 stride = raw ? 2352 : 2048, data = raw ? 24 : 0;
    std::vector<u8> bytes(18 * stride);
    if (raw)
        std::fill(bytes.begin() + 1, bytes.begin() + 11, 0xFF);
    u8 *descriptor = &bytes[16 * stride + data];
    descriptor[0] = 1;
    std::memcpy(descriptor + 1, "CD001", 5);
    descriptor[156 + 2] = 17;
    descriptor[156 + 11] = 2048 >> 8;
    return bytes;
}

void writeBytes(const std::filesystem::path &path, std::span<const u8> bytes) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
}

TEST_CASE("a disc that matches no known copy is refused unless allowed") {
    const std::filesystem::path folder = makeFolder("kichijoji-disc-unknown");
    writeBytes(folder / "raw.bin", makeEmptyDisc(true));
    writeBytes(folder / "plain.iso", makeEmptyDisc(false));
    writeBytes(folder / "patch.xdelta", std::vector<u8>(16));
    CHECK(getImageVersion(makeEmptyDisc(true)) == DiscVersion::unknown);
    DiscVersion version = DiscVersion::unknown;
    CHECK(extractDisc({folder / "raw.bin", {}}, folder / "out", version) == unknownDiscText);
    CHECK(extractDisc({folder / "raw.bin", {}, true}, folder / "out", version) == "This is not the SMT1 (PlayStation 1) disc.");
    CHECK(extractDisc({folder / "plain.iso", {}}, folder / "out", version).starts_with("The movies are missing."));
    CHECK(extractDisc({folder / "raw.bin", folder / "patch.xdelta", true}, folder / "out", version)
              .starts_with("The English patch needs an unchanged copy"));
    CHECK(!std::filesystem::exists(folder / "out" / "manifest.tsv"));
    std::filesystem::remove_all(folder);
}

TEST_CASE("installed files are checked against their hashes") {
    const std::filesystem::path folder = makeFolder("kichijoji-disc-installed");
    const std::string abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const InstalledFile files[] = {{"A.BIN", 3, abc, abc}, {"EN.BIN", 3, "", abc}};
    std::ofstream(folder / "A.BIN", std::ios::binary) << "abc";
    CHECK(findChangedFile(folder, files, DiscVersion::japanese).empty());
    SUBCASE("a missing file") {
        CHECK(findChangedFile(folder, files, DiscVersion::english) == "EN.BIN");
    }
    SUBCASE("a wrong hash") {
        std::ofstream(folder / "A.BIN", std::ios::binary) << "abd";
        CHECK(findChangedFile(folder, files, DiscVersion::japanese) == "A.BIN");
    }
    SUBCASE("a short file") {
        std::ofstream(folder / "A.BIN", std::ios::binary) << "ab";
        CHECK(findChangedFile(folder, files, DiscVersion::japanese) == "A.BIN");
    }
    std::filesystem::remove_all(folder);
}

TEST_CASE("the install size covers every file") {
    u64 bytes = 0;
    for (const InstalledFile &file : getInstalledFiles())
        bytes += file.bytes;
    CHECK(getInstallBytes() == bytes);
    CHECK(getInstallBytes() > 90'000'000);
}
