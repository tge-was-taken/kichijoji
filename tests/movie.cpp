#include "cd.h"
#include "disc_image.h"
#include "movie.h"
#include <doctest.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string_view>
#include <vector>

using namespace smt;

// Expected values come from PCSX-Redux's decoders (core/mdec-decoder.cc with the standard tables,
// supportpsx/dct.cc, core/decode_xa.cc) run on the same input.
namespace {
u64 hashBytes(std::span<const u8> bytes) {
    u64 hash = 0xCBF29CE484222325ull;
    for (const u8 byte : bytes)
        hash = (hash ^ byte) * 0x100000001B3ull;
    return hash;
}

template <typename T> u64 hashWords(const std::vector<T> &words) {
    return hashBytes({reinterpret_cast<const u8 *>(words.data()), words.size() * sizeof(T)});
}

std::vector<u8> readDiscFile(std::string_view name) {
    std::ifstream file(std::filesystem::path(SMT_DISC_DIR) / name, std::ios::binary);
    REQUIRE(file);
    return {std::istreambuf_iterator<char>(file), {}};
}

// The first boot movie, named by the installed file with its SHA-256.
std::vector<u8> readFirstBootMovie() {
    constexpr std::string_view sha256 = "65b6cebc9c01196d9b94e900c1f3883cdcc7bc28a2b4b82d9c1beb697db40f90";
    const std::span<const InstalledFile> files = getInstalledFiles();
    const auto file = std::ranges::find(files, sha256, &InstalledFile::japanese);
    REQUIRE(file != files.end());
    return readDiscFile(file->name);
}

}

TEST_CASE("a macroblock decodes to Redux's pixels") {
    // The first boot movie's frame 60, macroblock 1 (x 0, y 16): DC and AC codes in all six blocks.
    const MovieStream stream = splitMovie(readFirstBootMovie());
    const auto frame = std::ranges::find(stream.frames, 60u, &MovieFrame::number);
    REQUIRE(frame != stream.frames.end());
    const std::vector<u16> rl = decodeBitstream(frame->bitstream);
    std::array<u8, 16 * 16 * 3> pixels{};
    const u32 first = decodeMacroblock(rl, pixels);
    REQUIRE(first < rl.size());
    CHECK(decodeMacroblock(std::span(rl).subspan(first), pixels) == 40);
    CHECK(hashBytes(pixels) == 0xB6C43B1440CEF6C7ull);
}

TEST_CASE("a whole frame decodes to Redux's run lengths and pixels") {
    const std::vector<u8> sectors = readFirstBootMovie();
    const MovieStream stream = splitMovie(sectors);
    CHECK(stream.frames.size() == 223);
    CHECK(stream.audioSectors.size() == 143);
    // An audio sector every 16 sectors, 2016 stereo frames at 18900 Hz: 150 sectors per second.
    CHECK(stream.rateNumerator == 18900 * 16);
    CHECK(stream.rateDenominator == 2016);
    CHECK(stream.getStreamPosition(44100, 44100) == 150);
    const auto frame = std::ranges::find(stream.frames, 60u, &MovieFrame::number);
    REQUIRE(frame != stream.frames.end());
    CHECK(frame->width == 320);
    CHECK(frame->height == 240);
    const std::vector<u16> rl = decodeBitstream(frame->bitstream);
    CHECK(rl.size() == 19136);
    CHECK(hashWords(rl) == 0x56608419A5FB62DDull);
    std::vector<u16> pixels;
    decodeFrame(rl, frame->width, frame->height, true, pixels);
    CHECK(pixels.size() == 320 * 240 * 3 / 2);
    CHECK(hashWords(pixels) == 0x415B84AB87FD19C7ull);
}

TEST_CASE("an XA sound group decodes to Redux's samples") {
    // The first boot movie's first audio sector: the subheader (stereo, 18900 Hz, 4-bit) and its first sound group.
    constexpr std::size_t groupBytes = 8 + 128;
    const std::vector<u8> sectors = readFirstBootMovie();
    const MovieStream stream = splitMovie(sectors);
    REQUIRE(!stream.audioSectors.empty());
    std::array<u8, modeTwoSectorSize> sector{};
    std::ranges::copy(std::span(sectors).subspan(std::size_t{stream.audioSectors[0]} * modeTwoSectorSize, groupBytes), sector.begin());
    XaDecoder decoder;
    std::vector<s16> pcm;
    decoder.decodeSector(sector, pcm);
    CHECK(decoder.getRate() == 18900);
    REQUIRE(pcm.size() == 18 * 224);
    pcm.resize(224);
    CHECK(hashWords(pcm) == 0x12E9758BAFC2FFF4ull);
}

TEST_CASE("an XA sector from the disc decodes to Redux's samples") {
    const std::vector<u8> sectors = readFirstBootMovie();
    const MovieStream stream = splitMovie(sectors);
    REQUIRE(!stream.audioSectors.empty());
    XaDecoder decoder;
    std::vector<s16> pcm;
    decoder.decodeSector(std::span(sectors).subspan(std::size_t{stream.audioSectors[0]} * modeTwoSectorSize, modeTwoSectorSize), pcm);
    CHECK(pcm.size() == 4032);
    CHECK(hashWords(pcm) == 0x57CDDCFDF21AD91Aull);
}

TEST_CASE("the XA resampler gives 7 frames per 6 at 37800 Hz and doubles 18900 Hz") {
    const std::vector<s16> pcm(6 * 2, 1000);
    std::vector<s16> out;
    XaResampler full;
    full.resample(pcm, 37800, out);
    CHECK(out.size() == 7 * 2);
    out.clear();
    XaResampler half;
    half.resample(pcm, 18900, out);
    CHECK(out.size() == 14 * 2);
}
