#include "update.h"
#include "sha256.h"
#include <doctest.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <chrono>
#include <map>
#include <thread>
extern "C" {
#include "monocypher-ed25519.h"
}

using namespace smt;
namespace fs = std::filesystem;

namespace {
// A test key pair from a fixed seed.
struct TestKey {
    std::array<u8, 64> secret{};
    Ed25519Key publicKey{};
    TestKey() {
        std::array<u8, 32> seed{};
        seed.fill(7);
        crypto_ed25519_key_pair(secret.data(), publicKey.data(), seed.data());
    }
    std::string sign(std::string_view message) const {
        std::array<u8, 64> signature{};
        crypto_ed25519_sign(signature.data(), secret.data(), reinterpret_cast<const u8 *>(message.data()), message.size());
        return encodeBase64(signature);
    }
    static std::string encodeBase64(std::span<const u8> bytes) {
        constexpr const char *digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        for (size_t i = 0; i < bytes.size(); i += 3) {
            const u32 n = bytes[i] << 16 | (i + 1 < bytes.size() ? bytes[i + 1] << 8 : 0) |
                (i + 2 < bytes.size() ? bytes[i + 2] : 0);
            out += digits[n >> 18 & 63];
            out += digits[n >> 12 & 63];
            out += i + 1 < bytes.size() ? digits[n >> 6 & 63] : '=';
            out += i + 2 < bytes.size() ? digits[n & 63] : '=';
        }
        return out;
    }
};

std::span<const u8> getBytes(std::string_view text) { return {reinterpret_cast<const u8 *>(text.data()), text.size()}; }

u32 getCrc32(std::span<const u8> data) {
    u32 crc = ~0u;
    for (const u8 byte : data) {
        crc ^= byte;
        for (u32 bit = 0; bit < 8; ++bit)
            crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

void putLe32(std::vector<u8> &out, u32 value) {
    for (u32 i = 0; i < 4; ++i)
        out.push_back(static_cast<u8>(value >> 8 * i));
}

void putVarint(std::vector<u8> &out, u64 value) {
    while (value >= 0x80) {
        out.push_back(static_cast<u8>(value | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<u8>(value));
}

// An .xz stream of uncompressed LZMA2 chunks, CRC32 check.
std::vector<u8> encodeXz(std::span<const u8> data) {
    std::vector<u8> out = {0xFD, '7', 'z', 'X', 'Z', 0, 0, 1};
    putLe32(out, getCrc32(std::span(out).subspan(6, 2)));
    const size_t blockStart = out.size();
    std::vector<u8> header = {2, 0, 0x21, 1, 16, 0, 0, 0};
    putLe32(header, getCrc32(header));
    out.insert(out.end(), header.begin(), header.end());
    for (size_t at = 0; at < data.size();) {
        const size_t size = std::min<size_t>(data.size() - at, 0x10000);
        out.push_back(at == 0 ? 1 : 2);
        out.push_back(static_cast<u8>((size - 1) >> 8));
        out.push_back(static_cast<u8>(size - 1));
        out.insert(out.end(), data.begin() + at, data.begin() + at + size);
        at += size;
    }
    out.push_back(0);
    const u64 unpadded = out.size() - blockStart + 4;
    while ((out.size() - blockStart) % 4)
        out.push_back(0);
    putLe32(out, getCrc32(data));
    std::vector<u8> index = {0, 1};
    putVarint(index, unpadded);
    putVarint(index, data.size());
    while (index.size() % 4)
        index.push_back(0);
    putLe32(index, getCrc32(index));
    out.insert(out.end(), index.begin(), index.end());
    std::vector<u8> footer;
    putLe32(footer, static_cast<u32>(index.size() / 4 - 1));
    footer.push_back(0);
    footer.push_back(1);
    putLe32(out, getCrc32(footer));
    out.insert(out.end(), footer.begin(), footer.end());
    out.push_back('Y');
    out.push_back('Z');
    return out;
}

struct TarItem {
    std::string name;
    std::string data;
    char type = '0';
    u32 mode = 0644;
};

std::vector<u8> makeTar(const std::vector<TarItem> &items) {
    std::vector<u8> out;
    for (const TarItem &item : items) {
        std::array<char, 512> header{};
        std::copy_n(item.name.begin(), std::min<size_t>(item.name.size(), 100), header.begin());
        std::format_to(header.begin() + 100, "{:07o}", item.mode);
        std::format_to(header.begin() + 108, "{:07o}", 0);
        std::format_to(header.begin() + 116, "{:07o}", 0);
        std::format_to(header.begin() + 124, "{:011o}", item.data.size());
        std::format_to(header.begin() + 136, "{:011o}", 0);
        std::fill_n(header.begin() + 148, 8, ' ');
        header[156] = item.type;
        std::copy_n("ustar\0" "00", 8, header.begin() + 257);
        u32 sum = 0;
        for (const char c : header)
            sum += static_cast<u8>(c);
        std::format_to(header.begin() + 148, "{:06o}", sum);
        header[154] = '\0';
        out.insert(out.end(), header.begin(), header.end());
        out.insert(out.end(), item.data.begin(), item.data.end());
        out.resize((out.size() + 511) / 512 * 512);
    }
    out.resize(out.size() + 1024);
    return out;
}

std::string readFile(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}

void writeFile(const fs::path &path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

fs::path makeFolder(const char *name) {
    const fs::path folder = fs::temp_directory_path() / name;
    fs::remove_all(folder);
    fs::create_directories(folder);
    return folder;
}

// A release 9.9.9 archive: the executable, a README, a file in a subfolder and release-files.txt.
std::vector<u8> makeReleaseArchive() {
    return encodeXz(makeTar({
        {"kichijoji-9.9.9-linux-x86_64/", "", '5', 0755},
        {"kichijoji-9.9.9-linux-x86_64/kichijoji", "new exe", '0', 0755},
        {"kichijoji-9.9.9-linux-x86_64/README.txt", "new readme"},
        {"kichijoji-9.9.9-linux-x86_64/LICENSES/A.txt", "license a"},
        {"kichijoji-9.9.9-linux-x86_64/release-files.txt", "kichijoji\nREADME.txt\nLICENSES/A.txt\nrelease-files.txt\n"},
    }));
}

std::string makeReleaseJson(std::string_view version, const std::vector<u8> &archive, std::string_view name) {
    return std::format(R"({{"format": 1, "game": "smt1", "version": "{}", "notes": "Fixes.\nMore fixes.",
  "files": [{{"os": "{}", "arch": "{}", "name": "{}", "size": {}, "sha256": "{}"}}]}})",
        version, updateOs, updateArch, name, archive.size(), getSha256(archive));
}

// A fake GitHub: each URL to its bytes.
struct FakeServer {
    std::map<std::string, std::vector<u8>> files;
    std::vector<std::string> requests;
    FetchFunction getFetch() {
        return [this](const std::string &url, std::vector<u8> &out, std::stop_token) -> std::string {
            requests.push_back(url);
            const auto it = files.find(url);
            if (it == files.end())
                return "HTTP 404 for " + url;
            out = it->second;
            return {};
        };
    }
    void put(const std::string &url, std::string_view text) { files[url].assign(text.begin(), text.end()); }
};

const UpdateSource testSource{"https://example.invalid/latest/release.json", "https://example.invalid/download/"};
}

TEST_CASE("an Ed25519 signature is checked against the exact bytes") {
    const TestKey key;
    const std::string message = "{\"version\": \"1.2.3\"}";
    const std::string signature = key.sign(message);
    CHECK(verifySignature(getBytes(message), signature, key.publicKey));
    CHECK_FALSE(verifySignature(getBytes("{\"version\": \"1.2.4\"}"), signature, key.publicKey));
    CHECK_FALSE(verifySignature(getBytes(message), signature, releasePublicKey));
    CHECK_FALSE(verifySignature(getBytes(message), "not base64!", key.publicKey));
    CHECK_FALSE(verifySignature(getBytes(message), signature.substr(0, 40), key.publicKey));
}

TEST_CASE("the compiled-in key is the release signing key") {
    // Signed with the RELEASE_SIGNING_KEY secret: openssl pkeyutl -sign -rawin.
    const std::string signature =
        "+151c+x/ejkpdtYcaWe1QQj0VVJ86xvSgAHNYcGC1N/PMNFIMLd7uhvgg5qEFZuRtGN5AlQ5NHPzHcljez0jBw==";
    CHECK(verifySignature(getBytes("smt1 release key check\n"), signature, releasePublicKey));
}

TEST_CASE("release versions compare by number; dev builds are not releases") {
    CHECK(isReleaseVersion("0.1.0"));
    CHECK(isReleaseVersion("10.20.30"));
    CHECK_FALSE(isReleaseVersion("0.1.0-dev+abc"));
    CHECK_FALSE(isReleaseVersion("0.1.0-3-gabcdef"));
    CHECK_FALSE(isReleaseVersion("0.1"));
    CHECK_FALSE(isReleaseVersion("0.1.0-dirty"));
    CHECK(compareVersions("0.2.0", "0.1.9") > 0);
    CHECK(compareVersions("0.10.0", "0.9.0") > 0);
    CHECK(compareVersions("1.0.0", "1.0.0") == 0);
    CHECK(compareVersions("1.0.0", "1.0.1") < 0);
}

TEST_CASE("release.json is read and checked") {
    std::string error;
    const auto release = parseRelease(R"({"format": 1, "game": "smt1", "version": "0.2.0", "notes": "A \"fix\"é",
        "published": "2026-12-05", "files": [{"os": "linux", "arch": "x86_64", "name": "a.tar.xz", "size": 12,
        "sha256": "0000000000000000000000000000000000000000000000000000000000000000"}]})", error);
    REQUIRE(release);
    CHECK(release->version == "0.2.0");
    CHECK(release->notes == "A \"fix\"\xc3\xa9");
    REQUIRE(release->files.size() == 1);
    CHECK(release->files[0].size == 12);
    CHECK(findReleaseFile(*release, "linux", "x86_64") == &release->files[0]);
    CHECK(findReleaseFile(*release, "windows", "x86_64") == nullptr);
    CHECK_FALSE(parseRelease(R"({"format": 1, "game": "other", "version": "0.2.0", "files": []})", error));
    CHECK_FALSE(parseRelease(R"({"format": 2, "game": "smt1", "version": "0.2.0", "files": []})", error));
    CHECK_FALSE(parseRelease(R"({"format": 1, "game": "smt1", "version": "0.2.0-dev", "files": []})", error));
    CHECK_FALSE(parseRelease(R"({"format": 1, "game": "smt1", "version": "0.2.0", "files": [{"os": "linux"}]})", error));
    CHECK_FALSE(parseRelease(R"({"format": 1, "game": "smt1", "version": "0.2.0", "files": [{"os": "linux",
        "arch": "x86_64", "name": "../a", "size": 1, "sha256": "0000000000000000000000000000000000000000000000000000000000000000"}]})", error));
    CHECK_FALSE(parseRelease(R"({"format": 1, "game": "smt1", "version": "0.2.0", "files": []} x)", error));
    CHECK_FALSE(parseRelease(R"({"format": 1,)", error));
}

TEST_CASE("a tar.xz unpacks without its top folder") {
    const fs::path folder = makeFolder("kichijoji-update-unpack");
    REQUIRE(unpackTarXz(makeReleaseArchive(), folder).empty());
    CHECK(readFile(folder / "kichijoji") == "new exe");
    CHECK(readFile(folder / "LICENSES" / "A.txt") == "license a");
#ifndef _WIN32
    CHECK((fs::status(folder / "kichijoji").permissions() & fs::perms::owner_exec) != fs::perms::none);
    CHECK((fs::status(folder / "README.txt").permissions() & fs::perms::owner_exec) == fs::perms::none);
#endif
    // Files at the top stay where they are.
    const fs::path flat = makeFolder("kichijoji-update-flat");
    REQUIRE(unpackTarXz(encodeXz(makeTar({{"a.txt", "a"}, {"b/c.txt", "c"}})), flat).empty());
    CHECK(readFile(flat / "a.txt") == "a");
    CHECK(readFile(flat / "b" / "c.txt") == "c");
    // Large files span several LZMA2 chunks.
    const std::string big(200000, 'x');
    REQUIRE(unpackTarXz(encodeXz(makeTar({{"big.bin", big}})), flat).empty());
    CHECK(readFile(flat / "big.bin") == big);
    fs::remove_all(folder);
    fs::remove_all(flat);
}

TEST_CASE("a tar.xz with unsafe names or links is refused") {
    const fs::path folder = makeFolder("kichijoji-update-unsafe");
    CHECK_FALSE(unpackTarXz(encodeXz(makeTar({{"top/../../evil.txt", "x"}})), folder).empty());
    CHECK_FALSE(unpackTarXz(encodeXz(makeTar({{"/etc/evil", "x"}})), folder).empty());
    CHECK_FALSE(unpackTarXz(encodeXz(makeTar({{"top/a\\b", "x"}})), folder).empty());
    CHECK_FALSE(unpackTarXz(encodeXz(makeTar({{"top/C:x", "x"}})), folder).empty());
    CHECK_FALSE(unpackTarXz(encodeXz(makeTar({{"top/link", "", '2'}})), folder).empty());
    std::vector<u8> broken = makeReleaseArchive();
    broken[broken.size() / 2] ^= 0xFF;
    CHECK_FALSE(unpackTarXz(broken, folder).empty());
    CHECK(fs::is_empty(folder));
    fs::remove_all(folder);
}

TEST_CASE("a newer signed release is downloaded, checked and staged") {
    const TestKey key;
    const fs::path exeDir = makeFolder("kichijoji-update-check");
    const UpdateFolder folder{exeDir};
    const std::vector<u8> archive = makeReleaseArchive();
    const std::string name = "kichijoji-9.9.9-test.tar.xz";
    const std::string json = makeReleaseJson("9.9.9", archive, name);
    FakeServer server;
    server.put(testSource.releaseUrl, json);
    server.put(testSource.releaseUrl + ".sig", key.sign(json));
    server.files[testSource.downloadUrl + "v9.9.9/" + name] = archive;

    SUBCASE("staged and ready") {
        const UpdateResult result = checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), key.publicKey, {});
        CHECK(result.error.empty());
        CHECK(result.readyVersion == "9.9.9");
        CHECK(result.notes == "Fixes.\nMore fixes.");
        CHECK(getStagedVersion(folder) == "9.9.9");
        CHECK(readFile(folder.getStaged() / "kichijoji") == "new exe");
        // A second check finds it staged and downloads only release.json and its signature.
        server.requests.clear();
        CHECK(checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), key.publicKey, {}).readyVersion == "9.9.9");
        CHECK(server.requests.size() == 2);
    }
    SUBCASE("the same or an older version is no update") {
        UpdateResult result = checkForUpdate(folder, "9.9.9", testSource, server.getFetch(), key.publicKey, {});
        CHECK(result.error.empty());
        CHECK(result.readyVersion.empty());
        result = checkForUpdate(folder, "10.0.0", testSource, server.getFetch(), key.publicKey, {});
        CHECK(result.readyVersion.empty());
        CHECK(server.requests.size() == 4);
    }
    SUBCASE("another key's signature is refused") {
        const UpdateResult result = checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), releasePublicKey, {});
        CHECK_FALSE(result.error.empty());
        CHECK(result.readyVersion.empty());
        CHECK(getStagedVersion(folder).empty());
    }
    SUBCASE("a changed release.json is refused") {
        server.put(testSource.releaseUrl, makeReleaseJson("9.9.8", archive, name));
        CHECK_FALSE(checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), key.publicKey, {}).error.empty());
        CHECK(getStagedVersion(folder).empty());
    }
    SUBCASE("an archive that does not match its hash is refused") {
        server.files[testSource.downloadUrl + "v9.9.9/" + name].back() ^= 1;
        CHECK_FALSE(checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), key.publicKey, {}).error.empty());
        CHECK(getStagedVersion(folder).empty());
        CHECK_FALSE(fs::exists(folder.getRoot() / "staging"));
    }
    SUBCASE("a missing release is an error") {
        server.files.clear();
        CHECK_FALSE(checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), key.publicKey, {}).error.empty());
    }
    fs::remove_all(exeDir);
}

TEST_CASE("an install swaps the files, keeps the player's and moves the replaced ones aside") {
    const TestKey key;
    const fs::path exeDir = makeFolder("kichijoji-update-install");
    const UpdateFolder folder{exeDir};
    writeFile(exeDir / "kichijoji", "old exe");
    writeFile(exeDir / "README.txt", "old readme");
    writeFile(exeDir / "dropped.txt", "only in the old release");
    writeFile(exeDir / "release-files.txt", "kichijoji\nREADME.txt\ndropped.txt\nrelease-files.txt\nsaves/memory-card.mcd\n");
    writeFile(exeDir / "saves" / "memory-card.mcd", "card");
    writeFile(exeDir / "settings.toml", "settings");
    const std::vector<u8> archive = makeReleaseArchive();
    const std::string json = makeReleaseJson("9.9.9", archive, "a.tar.xz");
    FakeServer server;
    server.put(testSource.releaseUrl, json);
    server.put(testSource.releaseUrl + ".sig", key.sign(json));
    server.files[testSource.downloadUrl + "v9.9.9/a.tar.xz"] = archive;
    REQUIRE(checkForUpdate(folder, "0.1.0", testSource, server.getFetch(), key.publicKey, {}).readyVersion == "9.9.9");

    SUBCASE("installed") {
        REQUIRE(installStagedUpdate(folder).empty());
        CHECK(readFile(exeDir / "kichijoji") == "new exe");
        CHECK(readFile(exeDir / "README.txt") == "new readme");
        CHECK(readFile(exeDir / "LICENSES" / "A.txt") == "license a");
        CHECK_FALSE(fs::exists(exeDir / "dropped.txt"));
        CHECK(readFile(exeDir / "saves" / "memory-card.mcd") == "card");
        CHECK(readFile(exeDir / "settings.toml") == "settings");
        CHECK(readFile(folder.getOld() / "1" / "kichijoji") == "old exe");
        CHECK(readFile(folder.getOld() / "1" / "dropped.txt") == "only in the old release");
        CHECK(getStagedVersion(folder).empty());
        CHECK_FALSE(fs::exists(folder.getStaged()));
        cleanUpdateFolder(folder);
        CHECK_FALSE(fs::exists(folder.getOld()));
    }
    SUBCASE("a failed move puts every file back") {
        // old/ is a file, so moving the installed exe aside fails after LICENSES/A.txt was moved in.
        writeFile(folder.getOld(), "in the way");
        writeFile(folder.getStaged() / "release-files.txt", "LICENSES/A.txt\nkichijoji\nrelease-files.txt\n");
        CHECK_FALSE(installStagedUpdate(folder).empty());
        CHECK(readFile(exeDir / "kichijoji") == "old exe");
        CHECK_FALSE(fs::exists(exeDir / "LICENSES"/ "A.txt"));
        CHECK(readFile(folder.getStaged() / "LICENSES" / "A.txt") == "license a");
        CHECK(readFile(exeDir / "release-files.txt").starts_with("kichijoji\nREADME.txt"));
    }
    SUBCASE("a release listing the player's files is refused") {
        writeFile(folder.getStaged() / "release-files.txt", "kichijoji\nsaves/memory-card.mcd\n");
        writeFile(folder.getStaged() / "saves" / "memory-card.mcd", "blank");
        CHECK_FALSE(installStagedUpdate(folder).empty());
        CHECK(readFile(exeDir / "kichijoji") == "old exe");
        CHECK(readFile(exeDir / "saves" / "memory-card.mcd") == "card");
    }
    SUBCASE("a listed file missing from the stage is refused") {
        writeFile(folder.getStaged() / "release-files.txt", "kichijoji\nmissing.txt\n");
        CHECK_FALSE(installStagedUpdate(folder).empty());
        CHECK(readFile(exeDir / "kichijoji") == "old exe");
    }
    fs::remove_all(exeDir);
}

TEST_CASE("an install moves a running executable aside") {
    // A system program copied in as the game's executable and kept running for about two seconds.
#ifdef _WIN32
    const fs::path program = "C:\\Windows\\System32\\PING.EXE";
    const fs::path exeName = "kichijoji.exe";
    char wait[] = "-n", count[] = "3", host[] = "127.0.0.1";
    char *args[] = {nullptr, wait, count, host};
#else
    const fs::path program = "/bin/sleep";
    const fs::path exeName = "kichijoji";
    char seconds[] = "2";
    char *args[] = {nullptr, seconds};
#endif
    const fs::path exeDir = makeFolder("kichijoji-update-running");
    const UpdateFolder folder{exeDir};
    fs::copy_file(program, exeDir / exeName);
    writeFile(folder.getStaged() / exeName, "new exe");
    writeFile(folder.getStaged() / "release-files.txt", exeName.string() + "\nrelease-files.txt\n");
    writeFile(folder.getReady(), "9.9.9\n");
    REQUIRE(startProcess(exeDir / exeName, args).empty());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    REQUIRE(installStagedUpdate(folder).empty());
    CHECK(readFile(exeDir / exeName) == "new exe");
    CHECK(fs::file_size(folder.getOld() / "1" / exeName) == fs::file_size(program));
    // Still running: cleaning is quiet, and done at a later start.
    cleanUpdateFolder(folder);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    cleanUpdateFolder(folder);
    CHECK_FALSE(fs::exists(folder.getOld()));
    fs::remove_all(exeDir);
}
