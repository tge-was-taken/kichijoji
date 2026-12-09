#include "disc_image.h"
#include "disc_file.h"
#include "card_file.h"
#include "log.h"
#include "sha256.h"
#include "vcdiff.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

namespace smt {
namespace {
constexpr u32 sectorBytes = 2048;
constexpr u32 rawSectorBytes = 2352;
constexpr u32 rawDataOffset = 24;  // sync 12, header 4, subheader 8
constexpr u32 rawHeaderBytes = 16;
constexpr u32 modeTwoBytes = rawSectorBytes - rawHeaderBytes;
constexpr u32 volumeDescriptorLba = 16;
constexpr u32 exeHeaderBytes = 0x800;
constexpr u32 exeTextAddress = 0x80010000;
constexpr u32 dataBinOffsetsAddress = 0x8009E940;  // u32 byte offsets of the DATA.BIN entries
constexpr u32 overlayIds[] = {4, 6, 7, 8, 5, 9, 10, 11};  // the u32 each overlay starts with
constexpr u32 englishPatchEntry = 10;
constexpr const char *bootName = "SLPS_031.70";

constexpr const char *japaneseExeSha256 = "3b9906c23a578e24dd68bddbd6815ebcc9048232b830bf5b6788a89924d2efa6";
constexpr const char *japaneseDataBinSha256 = "66ab1f77b98e2c8c1b24cf8c983a0ce1480c4ae1a6a8468d3650d73b4ba99560";
constexpr const char *englishExeSha256 = "7f8ff1a2b8bad2f6a9e9734207d6df093be0e2c152e098339b7a33bdaaf27794";
constexpr const char *englishDataBinSha256 = "e6572b36ef079d22a135f425203e4f7fe95a01d433dbb43bd7501a946e828c69";
// The data track of the redump Japanese disc, the source the English patch applies to, and of it patched.
constexpr const char *japaneseImageSha256 = "60ad1f46f85e98b68acfa4f20db18785b8936ba41d9be141b95cec96061bceca";
constexpr const char *englishImageSha256 = "4870db090d80817bf9fef2900b416588cb290f62b435dc4b98179de34bcabe2e";
constexpr InstalledFile installedFiles[] = {
    {"SYSTEM.CNF", 68,
        "6b46eaefcea8847fa35c09aaeadf609f4c23205a1e749cd606b4906666b99ae3",
        "6b46eaefcea8847fa35c09aaeadf609f4c23205a1e749cd606b4906666b99ae3"},
    {"SLPS_031.70", 688128,
        "3b9906c23a578e24dd68bddbd6815ebcc9048232b830bf5b6788a89924d2efa6",
        "7f8ff1a2b8bad2f6a9e9734207d6df093be0e2c152e098339b7a33bdaaf27794"},
    {"DATA.BIN", 33153024,
        "66ab1f77b98e2c8c1b24cf8c983a0ce1480c4ae1a6a8468d3650d73b4ba99560",
        "e6572b36ef079d22a135f425203e4f7fe95a01d433dbb43bd7501a946e828c69"},
    {"ATLUS.STR", 5344768,
        "65b6cebc9c01196d9b94e900c1f3883cdcc7bc28a2b4b82d9c1beb697db40f90",
        "65b6cebc9c01196d9b94e900c1f3883cdcc7bc28a2b4b82d9c1beb697db40f90"},
    {"END00.STR", 8220384,
        "182f0b8c1d81fceea5aa1282fec72af582d2e9fdb618df119f05756f2e3daae2",
        "182f0b8c1d81fceea5aa1282fec72af582d2e9fdb618df119f05756f2e3daae2"},
    {"G_OVER00.STR", 8876800,
        "86b3c42f56fae131f78a58db4be5a130df5d4e404f9bdec4031efbca39346939",
        "86b3c42f56fae131f78a58db4be5a130df5d4e404f9bdec4031efbca39346939"},
    {"KONGO.STR", 6484736,
        "d544e65b85b01ddc9b0666f312c4f94b3f9d2bfe79e14919e087d1c1c88b1d41",
        "d544e65b85b01ddc9b0666f312c4f94b3f9d2bfe79e14919e087d1c1c88b1d41"},
    {"OP01.STR", 6751040,
        "b94b8e21ceba89a918fb5ef1e507a9eb90a1f36168258b3e77c1ee90c63a3a57",
        "b94b8e21ceba89a918fb5ef1e507a9eb90a1f36168258b3e77c1ee90c63a3a57"},
    {"OP02_A.STR", 19458880,
        "f4ea424f8b9ef5430024539d1f7aed3d64747ef2ab53b58179a25649e654e8ec",
        "f4ea424f8b9ef5430024539d1f7aed3d64747ef2ab53b58179a25649e654e8ec"},
    {"TERMINAL.STR", 1518400,
        "d3ef13f5ba2867664c0994471ab0263d78def99cc3c87d087eb91197bbd4fc61",
        "d3ef13f5ba2867664c0994471ab0263d78def99cc3c87d087eb91197bbd4fc61"},
    {"data0000.bin", 57344,
        "a1c8f1e4003abe2897980d3cc13ae0c0a2c4512ba4957f7e78f23c80deda0ad6",
        "070a60a03b60ece62166ef404fe06ea44dfb6dcb42ba61cabae368f1e08dfbf2"},
    {"data0001.bin", 40960,
        "178d4dc4b2ee6ce858a419fbc5baf16f6839aa84cfffcd1fb1a3bc1073af2bb7",
        "a78eee410f9533c5cfb0728baa5d00625006755dd7b1880d7c7a37a219d47fd0"},
    {"data0002.bin", 34816,
        "31715c8cc6ae65ec189fd1c302e401bc6221e7339e1a51b9e60decece32e2165",
        "4847b03f690e1856d45d9031f185dc91df94f1e887b07d0900b6528605c3ab6c"},
    {"data0003.bin", 6144,
        "1e5da207bb63ab4444ec18c0334e230ea376de76772890c948a6f91b4c53d945",
        "1e5da207bb63ab4444ec18c0334e230ea376de76772890c948a6f91b4c53d945"},
    {"data0004.bin", 55296,
        "6d21ac0e7e3163c6410981b104ae94e56c94bf125f9a395e0b3bc827c29a5c35",
        "13122385bb67cd9d98c15db8a87b957334d113679d44bb0c266070950040944c"},
    {"data0005.bin", 16384,
        "2f20c6043ba7b935c33c8014dfb369efbb79d43e3b94bb4f90ee381d8d624a06",
        "d76442bb6fbdd95ca8cde5f2be4f4f382c16755e2c8eaff5856ff9f2abd6487d"},
    {"data0006.bin", 10240,
        "2d20165498f0a040da7b2a76243a018ffe2ffa64bcc9a28f4504a6620d6aa2cb",
        "92a35fb9fc85ce227c19462fdcfea4b70d1a6e2f65d40a0ec6031bee2e44ae76"},
    {"data0007.bin", 22528,
        "105b50da60d8ae243d245d9ad2fe19959d797dd7dfddee918aacbdcc6ea81046",
        "e3b526e071a942070b820a96b6391054844bc83e2a711adff994554c371985bd"},
    {"enpatch.bin", 31304,
        "",
        "156369a9ffcb3cf337488d8672b507f75c52eff4b800aaf884c138e3ad617b31"},
};
constexpr u32 hashChunkBytes = 1 << 20;
constexpr const char *notGameText = "This is not the SMT1 (PlayStation 1) disc.";
constexpr const char *isoText = "The movies are missing. Use the .cue or .bin, not an .iso.";

std::string_view getExpectedHash(std::string_view name, DiscVersion version) {
    for (const InstalledFile &file : installedFiles)
        if (file.name == name)
            return version == DiscVersion::english ? file.english : file.japanese;
    return {};
}

u32 readU32(std::span<const u8> bytes, std::size_t at) {
    return bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16 | static_cast<u32>(bytes[at + 3]) << 24;
}

// The DATA.BIN entry `index` by the EXE's offset table.
std::span<const u8> getDataBinEntry(std::span<const u8> exe, std::span<const u8> dataBin, u32 index) {
    const std::size_t table = exeHeaderBytes + dataBinOffsetsAddress - exeTextAddress;
    if (exe.size() < table + 4 * index + 8)
        return {};
    const u32 start = readU32(exe, table + 4 * index), end = readU32(exe, table + 4 * index + 4);
    if (start > end || end > dataBin.size())
        return {};
    return dataBin.subspan(start, end - start);
}
}

std::string DiscImage::open(std::vector<u8> image) {
    bytes = std::move(image);
    files.clear();
    static constexpr u8 sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    raw = bytes.size() >= sizeof sync && std::memcmp(bytes.data(), sync, sizeof sync) == 0;
    const std::vector<u8> descriptor = [&] {
        const u32 stride = raw ? rawSectorBytes : sectorBytes;
        const std::size_t at = static_cast<std::size_t>(volumeDescriptorLba) * stride + (raw ? rawDataOffset : 0);
        return at + sectorBytes <= bytes.size() ? std::vector<u8>(bytes.begin() + at, bytes.begin() + at + sectorBytes) : std::vector<u8>();
    }();
    constexpr u32 headerModeOffset = 15;
    const bool modeOne = raw && bytes.size() > volumeDescriptorLba * rawSectorBytes + headerModeOffset &&
        bytes[volumeDescriptorLba * rawSectorBytes + headerModeOffset] == 1;
    if (modeOne || descriptor.empty() || descriptor[0] != 1 || std::memcmp(&descriptor[1], "CD001", 5) != 0)
        return notPs1DiscText;
    const u32 rootLba = readU32(descriptor, 156 + 2), rootSize = readU32(descriptor, 156 + 10);
    std::vector<u8> directory;
    for (u32 sector = 0; sector < (rootSize + sectorBytes - 1) / sectorBytes; ++sector) {
        const u32 stride = raw ? rawSectorBytes : sectorBytes;
        const std::size_t at = static_cast<std::size_t>(rootLba + sector) * stride + (raw ? rawDataOffset : 0);
        if (at + sectorBytes > bytes.size())
            return "The disc file is incomplete.";
        directory.insert(directory.end(), bytes.begin() + at, bytes.begin() + at + sectorBytes);
    }
    for (std::size_t offset = 0; offset < directory.size();) {
        const u32 length = directory[offset];
        if (length == 0) {
            offset = (offset / sectorBytes + 1) * sectorBytes;  // records do not cross sectors
            continue;
        }
        if (offset + length > directory.size() || length < 34)
            return "The disc is damaged.";
        const u32 nameLength = directory[offset + 32];
        std::string name(reinterpret_cast<const char *>(&directory[offset + 33]), std::min<u32>(nameLength, length - 33));
        name = name.substr(0, name.find(';'));
        // The XA system use field after the name: attribute bit 0x1000 (big endian) marks form 2 sectors.
        const std::size_t xa = offset + 33 + nameLength + (nameLength % 2 == 0 ? 1 : 0);
        const bool formTwo = xa + 8 <= offset + length && directory[xa + 6] == 'X' && directory[xa + 7] == 'A' && (directory[xa + 4] & 0x10);
        if (nameLength > 1)
            files[name] = {readU32(directory, offset + 2), readU32(directory, offset + 10), formTwo};
        offset += length;
    }
    return {};
}

std::vector<u8> DiscImage::readFile(const std::string &name) const {
    const auto it = files.find(name);
    if (it == files.end() || it->second.formTwo)
        return {};
    std::vector<u8> data;
    data.reserve(it->second.size);
    const u32 stride = raw ? rawSectorBytes : sectorBytes;
    for (u32 sector = 0; data.size() < it->second.size; ++sector) {
        const std::size_t at = static_cast<std::size_t>(it->second.lba + sector) * stride + (raw ? rawDataOffset : 0);
        if (at + sectorBytes > bytes.size())
            return {};
        const u32 count = std::min<u32>(sectorBytes, it->second.size - static_cast<u32>(data.size()));
        data.insert(data.end(), bytes.begin() + at, bytes.begin() + at + count);
    }
    return data;
}

std::vector<u8> DiscImage::readModeTwoSectors(u32 lba, u32 count) const {
    std::vector<u8> data;
    if (!raw || (static_cast<std::size_t>(lba) + count) * rawSectorBytes > bytes.size())
        return data;
    data.reserve(static_cast<std::size_t>(count) * modeTwoBytes);
    for (u32 sector = 0; sector < count; ++sector) {
        const auto at = bytes.begin() + static_cast<std::ptrdiff_t>((static_cast<std::size_t>(lba) + sector) * rawSectorBytes + rawHeaderBytes);
        data.insert(data.end(), at, at + modeTwoBytes);
    }
    return data;
}

std::filesystem::path getImageOfCue(const std::filesystem::path &path) {
    std::ifstream cue(path, std::ios::binary);
    std::string text(64 << 10, '\0');
    cue.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(cue.gcount()));
    const std::string name = getCueImageName(text);
    return name.empty() ? path : path.parent_path() / std::filesystem::path(std::u8string(name.begin(), name.end()));
}

DiscVersion getDiscVersion(std::span<const u8> exe, std::span<const u8> dataBin) {
    const std::string exeHash = getSha256(exe), dataHash = getSha256(dataBin);
    if (exeHash == japaneseExeSha256 && dataHash == japaneseDataBinSha256)
        return DiscVersion::japanese;
    if (exeHash == englishExeSha256 && dataHash == englishDataBinSha256)
        return DiscVersion::english;
    return DiscVersion::unknown;
}

DiscVersion getImageVersion(std::span<const u8> bytes) {
    const std::string hash = getSha256(bytes);
    if (hash == japaneseImageSha256)
        return DiscVersion::japanese;
    if (hash == englishImageSha256)
        return DiscVersion::english;
    return DiscVersion::unknown;
}

std::span<const InstalledFile> getInstalledFiles() { return installedFiles; }

u64 getInstallBytes() {
    u64 bytes = 0;
    for (const InstalledFile &file : installedFiles)
        bytes += file.bytes;
    return bytes;
}

std::string findChangedFile(const std::filesystem::path &folder, std::span<const InstalledFile> files, DiscVersion version) {
    std::vector<char> chunk(hashChunkBytes);
    for (const InstalledFile &file : files) {
        const std::string_view expected = version == DiscVersion::english ? file.english : file.japanese;
        if (expected.empty())
            continue;
        std::ifstream stream(folder / file.name, std::ios::binary);
        Sha256 hash;
        while (stream) {
            stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
            hash.update({reinterpret_cast<const u8 *>(chunk.data()), static_cast<std::size_t>(stream.gcount())});
        }
        const std::string actual = getHex(hash.finish());
        if (!stream.eof() || actual != expected) {
            logError("%s: %.*s sha256 %s, expected %.*s", __func__, static_cast<int>(file.name.size()), file.name.data(),
                actual.c_str(), static_cast<int>(expected.size()), expected.data());
            return std::string(file.name);
        }
    }
    return {};
}

// The pack holds u32 count, count + 1 u32 offsets; fileProcessRleTimPack copies its last file to 801281B8 and runs
// it, and that code XORs the words from 0x70 on (their byte count at 0x68) with DEADBEEF.
std::vector<u8> decryptEnglishPatch(std::span<const u8> exe, std::span<const u8> dataBin) {
    constexpr u32 key = 0xDEADBEEF;
    constexpr u32 encryptedStart = 0x70, countOffset = 0x68;
    const std::span<const u8> pack = getDataBinEntry(exe, dataBin, englishPatchEntry);
    if (pack.size() < 4)
        return {};
    const u32 count = readU32(pack, 0);
    if (pack.size() < 4 * count + 8)
        return {};
    const u32 start = readU32(pack, 4 * count), end = readU32(pack, 4 * count + 4);
    if (start > end || end > pack.size() || end - start < countOffset + 4)
        return {};
    std::vector<u8> blob(pack.begin() + start, pack.begin() + end);
    const u32 words = readU32(blob, countOffset) / 4;
    if (encryptedStart + 4 * static_cast<u64>(words) > blob.size())
        return {};
    for (u32 i = 0; i < words; ++i) {
        const u32 value = readU32(blob, encryptedStart + 4 * i) ^ key;
        std::memcpy(&blob[encryptedStart + 4 * i], &value, 4);
    }
    return blob;
}

std::string extractDisc(const SetupInput &input, const std::filesystem::path &output, DiscVersion &version,
    ReadProgress *progress) {
    std::vector<u8> bytes;
    if (std::string problem = readDiscImage(input.image, bytes, progress); !problem.empty())
        return problem;
    const DiscVersion imageVersion = getImageVersion(bytes);
    if (!input.patch.empty()) {
        std::vector<u8> patch, patched;
        if (std::string problem = readPatchFile(input.patch, patch); !problem.empty())
            return problem;
        if (imageVersion == DiscVersion::english)
            return "This disc already has the English patch. Clear the English patch and start again.";
        if (imageVersion != DiscVersion::japanese) {
            logError("%s: disc sha256 %s", __func__, getSha256(bytes).c_str());
            return "The English patch needs an unchanged copy of the Japanese disc (SLPS-03170). This disc isn't a "
                   "known copy.";
        }
        if (const std::string error = applyVcdiff(patch, bytes, patched); !error.empty()) {
            logError("%s: %s", __func__, error.c_str());
            return "This is not the English patch.";
        }
        bytes = std::move(patched);
    }
    DiscImage image;
    if (const std::string error = image.open(std::move(bytes)); !error.empty())
        return error;
    const std::vector<u8> config = image.readFile("SYSTEM.CNF");
    const std::string configText(config.begin(), config.end());
    if (configText.find("BOOT") == std::string::npos)
        return notPs1DiscText;
    if (configText.find(bootName) == std::string::npos)
        return notGameText;
    if (input.patch.empty() && imageVersion == DiscVersion::unknown) {
        if (!image.raw)
            return isoText;
        logWarning("%s: disc sha256 %s matches no known copy", __func__, getSha256(image.bytes).c_str());
        if (!input.allowUnknownDisc)
            return unknownDiscText;
    }
    const std::vector<u8> exe = image.readFile(bootName), dataBin = image.readFile("DATA.BIN");
    if (exe.empty() || dataBin.empty())
        return notGameText;
    version = getDiscVersion(exe, dataBin);
    if (version == DiscVersion::unknown) {
        logError("%s: %s sha256 %s, DATA.BIN sha256 %s", __func__, bootName, getSha256(exe).c_str(), getSha256(dataBin).c_str());
        return "This disc version is not supported. Use the Japanese disc or English patch 1.1.";
    }

    // manifest.tsv goes last, so files left by an interrupted setup fail Cd::check.
    std::error_code error;
    std::filesystem::create_directories(output, error);
    std::filesystem::remove(output / "manifest.tsv", error);
    if (error)
        return "Can't write the game files to " + output.string() + ".";
    std::ostringstream manifest;
    manifest << "file\tlba\tsize\tsha256\tsector\n";
    std::map<std::string, std::string> hashes;  // of each file as read from the disc
    auto write = [&](const std::string &name, std::span<const u8> data, u32 size, u32 sector) {
        std::string problem;
        const bool done = writeFile(output / name, data, problem) && syncFile(output / name, problem);
        if (!done)
            logError("%s: %s: %s", __func__, name.c_str(), problem.c_str());
        const auto it = image.files.find(name);
        hashes[name] = getSha256(data);
        manifest << name << '\t' << (it != image.files.end() ? std::to_string(it->second.lba) : "-") << '\t' << size << '\t'
                 << hashes[name] << '\t' << sector << '\n';
        return done;
    };
    bool written = write("SYSTEM.CNF", config, static_cast<u32>(config.size()), sectorBytes)
        && write(bootName, exe, static_cast<u32>(exe.size()), sectorBytes)
        && write("DATA.BIN", dataBin, static_cast<u32>(dataBin.size()), sectorBytes);
    // Movies interleave form 1 video and form 2 XA sectors: kept whole after the sync and header.
    for (const auto &[name, file] : image.files) {
        if (!file.formTwo || !written)
            continue;
        const std::vector<u8> sectors = image.readModeTwoSectors(file.lba, (file.size + sectorBytes - 1) / sectorBytes);
        if (sectors.empty())
            return isoText;
        written = write(name, sectors, file.size, modeTwoBytes);
    }
    for (u32 i = 0; i < std::size(overlayIds) && written; ++i) {
        const std::span<const u8> overlay = getDataBinEntry(exe, dataBin, i);
        if (overlay.size() < 4 || readU32(overlay, 0) != overlayIds[i])
            return notGameText;
        char name[16];
        std::snprintf(name, sizeof name, "data%04u.bin", i);
        written = write(name, overlay, static_cast<u32>(overlay.size()), sectorBytes);
    }
    if (version == DiscVersion::english && written) {
        const std::vector<u8> patch = decryptEnglishPatch(exe, dataBin);
        written = !patch.empty() && write("enpatch.bin", patch, static_cast<u32>(patch.size()), sectorBytes);
    }
    if (written) {
        if (const std::string changed = findChangedFile(output, installedFiles, version); !changed.empty()) {
            if (hashes[changed] != getExpectedHash(changed, version)) {
                logError("%s: %s differs on this disc", __func__, changed.c_str());
                return unknownDiscText;
            }
            return "The game file " + changed + " wasn't saved correctly in " + output.string()
                + ". Check the drive and start setup again.";
        }
        const std::string text = manifest.str();
        const std::filesystem::path temporary = output / "manifest.tsv.tmp";
        std::string problem;
        written = writeFile(temporary, {reinterpret_cast<const u8 *>(text.data()), text.size()}, problem)
            && syncFile(temporary, problem) && replaceFile(temporary, output / "manifest.tsv", problem);
        if (!written)
            logError("%s: manifest.tsv: %s", __func__, problem.c_str());
    }
    if (!written)
        return "Can't write the game files to " + output.string() + ".";
    return {};
}
}
