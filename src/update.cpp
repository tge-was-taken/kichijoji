// Self update: release.json signed with Ed25519, the archive checked by size and SHA-256, staged beside the
// executable and moved into place when the game quits or restarts.
#include "update.h"
#include "config.h"
#include "log.h"
#include "sha256.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <utility>
#include <variant>
#include <xz.h>
extern "C" {
#include "monocypher-ed25519.h"
}
#ifdef _WIN32
#include <windows.h>
#else
#include <spawn.h>
#include <unistd.h>
extern char **environ;
#endif

namespace smt {
const Ed25519Key releasePublicKey = {0x7a, 0x3b, 0xc0, 0x20, 0x9b, 0x3e, 0x2e, 0x46, 0x51, 0x39, 0x0d, 0x5b, 0x19, 0xc5,
    0x8a, 0xa4, 0x3c, 0xbd, 0x84, 0x84, 0x21, 0x3d, 0xf1, 0x81, 0x57, 0xa2, 0x42, 0x43, 0xc0, 0x6e, 0x5a, 0x53};
#ifdef _WIN32
const char *const updateOs = "windows";
#else
const char *const updateOs = "linux";
#endif
const char *const updateArch = "x86_64";

namespace {
constexpr const char *releaseRepo = "tge-was-taken/kichijoji";
// release.json's game id, which the released versions check.
constexpr const char *gameName = "smt1";
constexpr const char *fileListName = "release-files.txt";
constexpr u64 maxArchiveSize = 512ull << 20;
constexpr u64 maxUnpackedSize = 1ull << 30;
constexpr u32 xzDictionaryMax = 64u << 20;
constexpr u32 moveTries = 20;
constexpr std::chrono::milliseconds moveRetryDelay{100};
/// Top-level names the player or setup writes beside the executable; an install never moves them.
constexpr std::string_view keptNames[] = {"saves", "logs", settingsFileName, "smt1.toml", ".update", SMT_DISC_DIR};

// Enough JSON for release.json: objects, arrays, strings, numbers, true, false, null.
struct Json {
    std::variant<std::nullptr_t, bool, double, std::string, std::vector<Json>, std::map<std::string, Json>> value;

    const Json *get(const std::string &key) const {
        const auto *object = std::get_if<std::map<std::string, Json>>(&value);
        if (!object)
            return nullptr;
        const auto it = object->find(key);
        return it == object->end() ? nullptr : &it->second;
    }
    const std::string *getString(const std::string &key) const {
        const Json *item = get(key);
        return item ? std::get_if<std::string>(&item->value) : nullptr;
    }
    const double *getNumber(const std::string &key) const {
        const Json *item = get(key);
        return item ? std::get_if<double>(&item->value) : nullptr;
    }
};

struct JsonReader {
    std::string_view text;
    size_t at = 0;
    u32 depth = 0;
    static constexpr u32 maxDepth = 16;

    void skipSpace() {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' || text[at] == '\r'))
            ++at;
    }
    bool take(char c) {
        skipSpace();
        if (at < text.size() && text[at] == c) {
            ++at;
            return true;
        }
        return false;
    }
    bool takeWord(std::string_view word) {
        if (text.substr(at, word.size()) != word)
            return false;
        at += word.size();
        return true;
    }
    static void appendUtf8(std::string &out, u32 code) {
        if (code < 0x80)
            out += static_cast<char>(code);
        else if (code < 0x800) {
            out += static_cast<char>(0xC0 | code >> 6);
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | code >> 12);
            out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | code >> 18);
            out += static_cast<char>(0x80 | (code >> 12 & 0x3F));
            out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }
    bool readHex4(u32 &code) {
        if (at + 4 > text.size())
            return false;
        const auto [end, error] = std::from_chars(text.data() + at, text.data() + at + 4, code, 16);
        if (error != std::errc() || end != text.data() + at + 4)
            return false;
        at += 4;
        return true;
    }
    bool readString(std::string &out) {
        if (!take('"'))
            return false;
        while (at < text.size()) {
            const char c = text[at++];
            if (c == '"')
                return true;
            if (static_cast<u8>(c) < 0x20)
                return false;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at >= text.size())
                return false;
            const char escape = text[at++];
            switch (escape) {
            case '"': case '\\': case '/': out += escape; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                u32 code;
                if (!readHex4(code))
                    return false;
                if (code >= 0xD800 && code < 0xDC00) {
                    u32 low;
                    if (!takeWord("\\u") || !readHex4(low) || low < 0xDC00 || low >= 0xE000)
                        return false;
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                }
                appendUtf8(out, code);
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool readValue(Json &out) {
        skipSpace();
        if (at >= text.size() || ++depth > maxDepth)
            return false;
        bool ok = false;
        const char c = text[at];
        if (c == '{') {
            ++at;
            std::map<std::string, Json> object;
            ok = take('}');
            while (!ok) {
                std::string key;
                Json item;
                if (!readString(key) || !take(':') || !readValue(item))
                    break;
                object[key] = std::move(item);
                if (take('}'))
                    ok = true;
                else if (!take(','))
                    break;
            }
            out.value = std::move(object);
        } else if (c == '[') {
            ++at;
            std::vector<Json> array;
            ok = take(']');
            while (!ok) {
                Json item;
                if (!readValue(item))
                    break;
                array.push_back(std::move(item));
                if (take(']'))
                    ok = true;
                else if (!take(','))
                    break;
            }
            out.value = std::move(array);
        } else if (c == '"') {
            std::string text;
            ok = readString(text);
            out.value = std::move(text);
        } else if (takeWord("true")) {
            out.value = true;
            ok = true;
        } else if (takeWord("false")) {
            out.value = false;
            ok = true;
        } else if (takeWord("null")) {
            out.value = nullptr;
            ok = true;
        } else {
            double number = 0;
            const auto [end, error] = std::from_chars(text.data() + at, text.data() + text.size(), number);
            ok = error == std::errc();
            at = end - text.data();
            out.value = number;
        }
        --depth;
        return ok;
    }
};

std::optional<std::vector<u8>> decodeBase64(std::string_view text) {
    std::vector<u8> out;
    u32 bits = 0, count = 0;
    for (const char c : text) {
        u32 value;
        if (c >= 'A' && c <= 'Z')
            value = c - 'A';
        else if (c >= 'a' && c <= 'z')
            value = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            value = c - '0' + 52;
        else if (c == '+')
            value = 62;
        else if (c == '/')
            value = 63;
        else if (c == '=' || c == '\n' || c == '\r')
            continue;
        else
            return std::nullopt;
        bits = bits << 6 | value;
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(static_cast<u8>(bits >> count));
        }
    }
    return out;
}

// A relative path inside the game folder: no "..", ".", empty parts, absolute paths, backslashes or colons.
bool isSafeName(std::string_view name) {
    if (name.empty() || name.front() == '/' || name.find_first_of("\\:") != std::string_view::npos)
        return false;
    for (size_t start = 0; start <= name.size();) {
        const size_t end = std::min(name.find('/', start), name.size());
        const std::string_view part = name.substr(start, end - start);
        if (part.empty() || part == "." || part == "..")
            return false;
        start = end + 1;
    }
    return true;
}

std::string_view getTopName(std::string_view name) { return name.substr(0, name.find('/')); }

bool isKept(std::string_view name) {
    const std::string_view top = getTopName(name);
    return std::ranges::any_of(keptNames, [&](std::string_view kept) { return top == kept; });
}

std::string decodeXz(std::span<const u8> data, std::vector<u8> &out) {
    static const bool tables = (xz_crc32_init(), xz_crc64_init(), true);
    (void)tables;
    xz_dec *decoder = xz_dec_init(XZ_DYNALLOC, xzDictionaryMax);
    if (!decoder)
        return std::format("{}: no memory", __func__);
    constexpr size_t chunk = 1u << 20;
    out.clear();
    xz_buf buffer{data.data(), 0, data.size(), nullptr, 0, 0};
    xz_ret result = XZ_OK;
    while (result == XZ_OK || result == XZ_UNSUPPORTED_CHECK) {
        if (out.size() >= maxUnpackedSize) {
            result = XZ_MEMLIMIT_ERROR;
            break;
        }
        const size_t used = out.size();
        out.resize(used + chunk);
        buffer.out = out.data() + used;
        buffer.out_pos = 0;
        buffer.out_size = chunk;
        const size_t before = buffer.in_pos;
        result = xz_dec_run(decoder, &buffer);
        out.resize(used + buffer.out_pos);
        if (result == XZ_OK && buffer.in_pos == before && buffer.out_pos == 0) {
            result = XZ_DATA_ERROR;
            break;
        }
    }
    xz_dec_end(decoder);
    if (result != XZ_STREAM_END)
        return std::format("{}: xz error {}", __func__, static_cast<s32>(result));
    return {};
}

u64 readOctal(std::span<const u8> field) {
    u64 value = 0;
    for (const u8 c : field) {
        if (c == 0 || c == ' ')
            break;
        if (c < '0' || c > '7')
            return ~0ull;
        value = value << 3 | (c - '0');
    }
    return value;
}

std::string readField(std::span<const u8> field) {
    const auto end = std::ranges::find(field, u8{0});
    return std::string(field.begin(), end);
}

// The "path" record of a pax header, empty when none.
std::string readPaxPath(std::span<const u8> data) {
    std::string_view text(reinterpret_cast<const char *>(data.data()), data.size());
    while (!text.empty()) {
        u64 length = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), length);
        if (error != std::errc() || length == 0 || length > text.size())
            break;
        const std::string_view record = text.substr(0, length);
        const size_t space = record.find(' ');
        if (space != std::string_view::npos && record.substr(space + 1).starts_with("path=")) {
            std::string_view path = record.substr(space + 6);
            if (path.ends_with('\n'))
                path.remove_suffix(1);
            return std::string(path);
        }
        text.remove_prefix(length);
    }
    return {};
}

struct TarEntry {
    std::string name;
    bool folder = false;
    u32 mode = 0;
    std::span<const u8> data;
};

std::string readTar(std::span<const u8> tar, std::vector<TarEntry> &entries) {
    constexpr size_t block = 512;
    std::string longName;
    for (size_t at = 0; at + block <= tar.size();) {
        const std::span<const u8> header = tar.subspan(at, block);
        if (std::ranges::all_of(header, [](u8 c) { return c == 0; }))
            return {};
        if (std::string(header.begin() + 257, header.begin() + 262) != "ustar")
            return std::format("{}: not a ustar header at {}", __func__, at);
        const u64 size = readOctal(header.subspan(124, 12));
        if (size == ~0ull || size > tar.size() - at - block)
            return std::format("{}: bad size at {}", __func__, at);
        const char type = static_cast<char>(header[156]);
        const std::span<const u8> data = tar.subspan(at + block, size);
        at += block + (size + block - 1) / block * block;
        if (type == 'x' || type == 'L') {
            longName = type == 'x' ? readPaxPath(data) : readField(data);
            continue;
        }
        if (type == 'g')
            continue;
        TarEntry entry;
        if (!longName.empty())
            entry.name = std::exchange(longName, {});
        else {
            const std::string prefix = readField(header.subspan(345, 155));
            entry.name = (prefix.empty() ? "" : prefix + "/") + readField(header.subspan(0, 100));
        }
        while (entry.name.ends_with('/'))
            entry.name.pop_back();
        if (entry.name.starts_with("./"))
            entry.name.erase(0, 2);
        if (entry.name.empty() || entry.name == ".")
            continue;
        entry.mode = static_cast<u32>(readOctal(header.subspan(100, 8)));
        if (type == '5')
            entry.folder = true;
        else if (type == '0' || type == '\0')
            entry.data = data;
        else
            return std::format("{}: {} has entry type {}, only files and folders are allowed", __func__, entry.name, type);
        if (!isSafeName(entry.name))
            return std::format("{}: unsafe name {}", __func__, entry.name);
        entries.push_back(std::move(entry));
    }
    return std::format("{}: no end marker", __func__);
}

std::string readTextFile(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}

bool writeTextFile(const std::filesystem::path &path, std::string_view text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(file);
}

std::vector<std::string> readFileList(const std::filesystem::path &path) {
    std::vector<std::string> names;
    std::string text = readTextFile(path);
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(start, end - start);
        if (line.ends_with('\r'))
            line.pop_back();
        if (!line.empty())
            names.push_back(std::move(line));
        start = end + 1;
    }
    return names;
}

// Renames with retries: a virus scanner or the exiting old process can hold a file for a moment on Windows.
std::error_code moveFile(const std::filesystem::path &from, const std::filesystem::path &to) {
    std::error_code error;
    std::filesystem::create_directories(to.parent_path(), error);
    for (u32 attempt = 0; attempt < moveTries; ++attempt) {
        error.clear();
        std::filesystem::rename(from, to, error);
        if (!error)
            break;
        std::this_thread::sleep_for(moveRetryDelay);
    }
    return error;
}
}

std::optional<Release> parseRelease(std::string_view json, std::string &error) {
    JsonReader reader{json};
    Json root;
    if (!reader.readValue(root) || (reader.skipSpace(), reader.at != json.size())) {
        error = std::format("{}: malformed JSON near byte {}", __func__, reader.at);
        return std::nullopt;
    }
    const double *format = root.getNumber("format");
    const std::string *game = root.getString("game");
    const std::string *version = root.getString("version");
    const Json *files = root.get("files");
    const auto *list = files ? std::get_if<std::vector<Json>>(&files->value) : nullptr;
    if (!format || *format != 1 || !game || *game != gameName || !version || !isReleaseVersion(*version) || !list) {
        error = std::format("{}: not a format 1 release of {}", __func__, gameName);
        return std::nullopt;
    }
    Release release{*version, {}, {}};
    if (const std::string *notes = root.getString("notes"))
        release.notes = *notes;
    for (const Json &item : *list) {
        const std::string *os = item.getString("os"), *arch = item.getString("arch"), *name = item.getString("name"),
            *sha256 = item.getString("sha256");
        const double *size = item.getNumber("size");
        if (!os || !arch || !name || !sha256 || !size || *size < 0 || sha256->size() != 64 || !isSafeName(*name) ||
            name->find('/') != std::string::npos) {
            error = std::format("{}: malformed files entry", __func__);
            return std::nullopt;
        }
        release.files.push_back({*os, *arch, *name, static_cast<u64>(*size), *sha256});
    }
    return release;
}

bool verifySignature(std::span<const u8> message, std::string_view signature, const Ed25519Key &key) {
    const auto bytes = decodeBase64(signature);
    if (!bytes || bytes->size() != 64)
        return false;
    return crypto_ed25519_check(bytes->data(), key.data(), message.data(), message.size()) == 0;
}

namespace {
std::optional<std::array<u32, 3>> parseVersion(std::string_view version) {
    std::array<u32, 3> parts{};
    const char *at = version.data(), *end = version.data() + version.size();
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0 && (at == end || *at++ != '.'))
            return std::nullopt;
        const auto [next, error] = std::from_chars(at, end, parts[i]);
        if (error != std::errc() || next == at)
            return std::nullopt;
        at = next;
    }
    if (at != end)
        return std::nullopt;
    return parts;
}
}

bool isReleaseVersion(std::string_view version) { return parseVersion(version).has_value(); }

s32 compareVersions(std::string_view a, std::string_view b) {
    const auto left = parseVersion(a), right = parseVersion(b);
    if (!left || !right)
        return left ? 1 : right ? -1 : 0;
    return *left < *right ? -1 : *left > *right ? 1 : 0;
}

const ReleaseFile *findReleaseFile(const Release &release, std::string_view os, std::string_view arch) {
    for (const ReleaseFile &file : release.files)
        if (file.os == os && file.arch == arch)
            return &file;
    return nullptr;
}

std::string unpackTarXz(std::span<const u8> archive, const std::filesystem::path &folder) {
    std::vector<u8> tar;
    if (std::string error = decodeXz(archive, tar); !error.empty())
        return error;
    std::vector<TarEntry> entries;
    if (std::string error = readTar(tar, entries); !error.empty())
        return error;
    if (entries.empty())
        return std::format("{}: empty archive", __func__);
    // Drop the top folder when every entry is inside the same one.
    const std::string_view top = getTopName(entries.front().name);
    const bool strip = std::ranges::all_of(entries, [&](const TarEntry &entry) {
        return getTopName(entry.name) == top && (entry.name.size() > top.size() || entry.folder);
    });
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error)
        return std::format("{}: {}: {}", __func__, folder.string(), error.message());
    for (const TarEntry &entry : entries) {
        if (strip && entry.name.size() == top.size())
            continue;
        const std::filesystem::path path = folder / (strip ? entry.name.substr(top.size() + 1) : entry.name);
        if (entry.folder) {
            std::filesystem::create_directories(path, error);
            if (error)
                return std::format("{}: {}: {}", __func__, path.string(), error.message());
            continue;
        }
        std::filesystem::create_directories(path.parent_path(), error);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char *>(entry.data.data()), static_cast<std::streamsize>(entry.data.size()));
        if (!file)
            return std::format("{}: can't write {}", __func__, path.string());
        file.close();
#ifndef _WIN32
        if (entry.mode & 0111)
            std::filesystem::permissions(path, std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec |
                std::filesystem::perms::others_exec, std::filesystem::perm_options::add, error);
#endif
    }
    return {};
}

std::string getStagedVersion(const UpdateFolder &folder) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(folder.getReady(), error))
        return {};
    std::string version = readTextFile(folder.getReady());
    while (!version.empty() && (version.back() == '\n' || version.back() == '\r'))
        version.pop_back();
    return isReleaseVersion(version) ? version : std::string();
}

std::string installStagedUpdate(const UpdateFolder &folder) {
    const std::filesystem::path staged = folder.getStaged();
    const std::vector<std::string> names = readFileList(staged / fileListName);
    if (names.empty())
        return std::format("{}: {} lists no files", __func__, (staged / fileListName).string());
    for (const std::string &name : names) {
        std::error_code error;
        if (!isSafeName(name) || isKept(name))
            return std::format("{}: refused file name {}", __func__, name);
        if (!std::filesystem::is_regular_file(staged / name, error))
            return std::format("{}: {} is listed but not staged", __func__, name);
    }
    const std::set<std::string> newNames(names.begin(), names.end());
    const std::vector<std::string> oldNames = readFileList(folder.exeDir / fileListName);
    std::filesystem::path old;
    for (u32 n = 1;; ++n) {
        old = folder.getOld() / std::to_string(n);
        std::error_code error;
        if (!std::filesystem::exists(old, error))
            break;
    }
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> moved;
    std::string problem;
    auto move = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
        if (const std::error_code error = moveFile(from, to)) {
            problem = std::format("{}: can't move {} to {}: {}", __func__, from.string(), to.string(), error.message());
            return false;
        }
        moved.emplace_back(from, to);
        return true;
    };
    for (const std::string &name : names) {
        const std::filesystem::path target = folder.exeDir / name;
        std::error_code error;
        if (std::filesystem::exists(target, error) && !move(target, old / name))
            break;
        if (!move(staged / name, target))
            break;
    }
    if (problem.empty())
        for (const std::string &name : oldNames) {
            std::error_code error;
            const std::filesystem::path path = folder.exeDir / name;
            if (newNames.contains(name) || !isSafeName(name) || isKept(name) ||
                !std::filesystem::is_regular_file(path, error))
                continue;
            if (!move(path, old / name))
                break;
        }
    if (!problem.empty()) {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it)
            if (const std::error_code error = moveFile(it->second, it->first))
                logError("%s: can't move %s back: %s", __func__, it->second.string().c_str(), error.message().c_str());
        return problem;
    }
    discardStagedUpdate(folder);
    return {};
}

void discardStagedUpdate(const UpdateFolder &folder) {
    std::error_code error;
    std::filesystem::remove(folder.getReady(), error);
    std::filesystem::remove_all(folder.getStaged(), error);
}

void cleanUpdateFolder(const UpdateFolder &folder) {
    std::error_code error;
    std::filesystem::remove_all(folder.getOld(), error);
    if (error)
        logInfo("%s: %s stays until the next start: %s", __func__, folder.getOld().string().c_str(), error.message().c_str());
    std::filesystem::remove_all(folder.getRoot() / "staging", error);
}

UpdateSource getGitHubSource() {
    const std::string base = std::string("https://github.com/") + releaseRepo + "/releases/";
    return {base + "latest/download/release.json", base + "download/"};
}

UpdateSource getFolderSource(const std::filesystem::path &folder) {
    return {(folder / "release.json").string(), (folder / "").string()};
}

std::string fetchFile(const std::string &path, std::vector<u8> &out, std::stop_token) {
    std::ifstream file(path, std::ios::binary);
    if (file)
        out.assign(std::istreambuf_iterator<char>(file), {});
    return !file.is_open() || file.bad() ? std::format("{}: can't read {}", __func__, path) : std::string();
}

UpdateResult checkForUpdate(const UpdateFolder &folder, std::string_view currentVersion, const UpdateSource &source,
    const FetchFunction &fetch, const Ed25519Key &key, std::stop_token stop) {
    UpdateResult result;
    std::vector<u8> json, signature;
    if ((result.error = fetch(source.releaseUrl, json, stop)).empty())
        result.error = fetch(source.releaseUrl + ".sig", signature, stop);
    if (!result.error.empty())
        return result;
    if (!verifySignature(json, std::string_view(reinterpret_cast<const char *>(signature.data()), signature.size()), key)) {
        result.error = std::format("{}: release.json has no valid signature", __func__);
        return result;
    }
    const auto release = parseRelease(std::string_view(reinterpret_cast<const char *>(json.data()), json.size()), result.error);
    if (!release || compareVersions(release->version, currentVersion) <= 0)
        return result;
    result.notes = release->notes;
    if (getStagedVersion(folder) == release->version) {
        result.readyVersion = release->version;
        return result;
    }
    const ReleaseFile *file = findReleaseFile(*release, updateOs, updateArch);
    if (!file) {
        result.error = std::format("{}: release {} has no {} {} archive", __func__, release->version, updateOs, updateArch);
        return result;
    }
    if (file->size > maxArchiveSize) {
        result.error = std::format("{}: {} is too large", __func__, file->name);
        return result;
    }
    std::vector<u8> archive;
    if ((result.error = fetch(source.downloadUrl + "v" + release->version + "/" + file->name, archive, stop)).empty() &&
        (archive.size() != file->size || getSha256(archive) != file->sha256))
        result.error = std::format("{}: {} does not match release.json", __func__, file->name);
    if (!result.error.empty())
        return result;
    const std::filesystem::path staging = folder.getRoot() / "staging";
    std::error_code error;
    std::filesystem::remove_all(staging, error);
    if ((result.error = unpackTarXz(archive, staging)).empty() &&
        !std::filesystem::is_regular_file(staging / fileListName, error))
        result.error = std::format("{}: {} has no {}", __func__, file->name, fileListName);
    if (result.error.empty()) {
        std::filesystem::remove(folder.getReady(), error);
        std::filesystem::remove_all(folder.getStaged(), error);
        std::filesystem::rename(staging, folder.getStaged(), error);
        if (error || !writeTextFile(folder.getReady(), release->version + "\n"))
            result.error = std::format("{}: can't stage {}: {}", __func__, release->version, error.message());
    }
    if (!result.error.empty()) {
        std::filesystem::remove_all(staging, error);
        return result;
    }
    result.readyVersion = release->version;
    return result;
}

void UpdateCheck::start(const UpdateFolder &folder, std::string currentVersion, UpdateSource source, FetchFunction fetch,
    const Ed25519Key &key) {
    running = true;
    thread = std::jthread([this, folder, currentVersion = std::move(currentVersion), source = std::move(source),
                              fetch = std::move(fetch), key](std::stop_token stop) {
        UpdateResult result = checkForUpdate(folder, currentVersion, source, fetch, key, stop);
        if (!result.error.empty())
            logWarning("update: %s", result.error.c_str());
        else if (result.readyVersion.empty())
            logInfo("update: %s is the newest release", currentVersion.c_str());
        else {
            logInfo("update: %s is ready to install", result.readyVersion.c_str());
            std::lock_guard hold(lock);
            ready = std::move(result);
        }
        running = false;
    });
}

void UpdateCheck::stop() {
    if (thread.joinable()) {
        thread.request_stop();
        thread.join();
    }
}

std::optional<UpdateResult> UpdateCheck::takeReady() {
    std::lock_guard hold(lock);
    return std::exchange(ready, std::nullopt);
}

std::filesystem::path getExePath() {
#ifdef _WIN32
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
#else
    std::error_code error;
    return std::filesystem::read_symlink("/proc/self/exe", error);
#endif
}

#ifdef _WIN32
std::wstring getCommandLine(const std::filesystem::path &exe, std::span<char *const> args) {
    // CommandLineToArgvW's quoting: backslashes double only before a quote.
    auto quote = [](const std::wstring &arg) {
        std::wstring out = L"\"";
        size_t slashes = 0;
        for (const wchar_t c : arg) {
            if (c == L'\\') {
                ++slashes;
                continue;
            }
            out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            out += c;
        }
        out.append(slashes * 2, L'\\');
        return out + L"\"";
    };
    std::wstring line = quote(exe.wstring());
    for (size_t i = 1; i < args.size(); ++i)
        line += L" " + quote(std::filesystem::path(args[i]).wstring());
    return line;
}
#endif

std::string startProcess(const std::filesystem::path &exe, std::span<char *const> args) {
#ifdef _WIN32
    std::wstring line = getCommandLine(exe, args);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.wstring().c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
        return std::format("{}: CreateProcessW {}: error {}", __func__, exe.string(), GetLastError());
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return {};
#else
    std::vector<std::string> copies{exe.string()};
    for (size_t i = 1; i < args.size(); ++i)
        copies.emplace_back(args[i]);
    std::vector<char *> argv;
    for (std::string &arg : copies)
        argv.push_back(arg.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (const s32 error = posix_spawn(&pid, copies[0].c_str(), nullptr, nullptr, argv.data(), environ))
        return std::format("{}: posix_spawn {}: {}", __func__, copies[0], std::strerror(error));
    return {};
#endif
}

void waitForParentExit(u32 parent, u32 milliseconds) {
#ifdef _WIN32
    if (const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, parent)) {
        WaitForSingleObject(process, milliseconds);
        CloseHandle(process);
    }
#else
    // An ended parent's children move to another; its files and their locks are released by then.
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (getppid() == static_cast<pid_t>(parent) && std::chrono::steady_clock::now() < end)
        usleep(20000);
#endif
}
}
