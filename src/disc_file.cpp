#include "disc_file.h"
#include "log.h"
#include <7z.h>
#include <7zAlloc.h>
#include <7zCrc.h>
#include <libchdr/chd.h>
#include <miniz.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
extern "C" {
#include <libchdr/cdrom.h>
}

namespace smt {
namespace {
constexpr u32 rawSectorBytes = 2352;
constexpr u32 modeTwoBytes = 2336;
constexpr u32 chdFrameBytes = CD_FRAME_SIZE;  // a sector and its 96 subcode bytes
constexpr u64 maxImageBytes = u64(1) << 30;    // more than a CD holds
constexpr size_t readChunkBytes = 8 << 20;
constexpr size_t lookAheadBytes = 1 << 20;
constexpr u32 ecmEndCount = 0xFFFFFFFF;

constexpr const char *damagedArchiveText = "The archive is damaged.";
constexpr const char *unsupportedArchiveText = "This archive uses a compression the game can't read. Unpack it first.";
constexpr const char *rarText = "RAR archives are not supported. Unpack it first.";
constexpr const char *memoryText = "Not enough memory to read the disc.";

enum class FileFormat : u8 { plain, zip, sevenZip, chd, ecm, rar };

std::string getLowerExtension(std::string_view name) {
    const size_t slash = name.find_last_of("/\\"), dot = name.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash))
        return {};
    std::string extension(name.substr(dot));
    std::ranges::transform(extension, extension.begin(), [](u8 c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

std::string_view getBaseName(std::string_view name) {
    const size_t slash = name.find_last_of("/\\");
    return slash == std::string_view::npos ? name : name.substr(slash + 1);
}

bool equalsIgnoringCase(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](u8 x, u8 y) { return std::tolower(x) == std::tolower(y); });
}

// A file, or bytes in memory, read at offsets. Reports the furthest byte read to `progress`.
class Source {
public:
    bool open(const std::filesystem::path &path, ReadProgress *readProgress) {
        file.open(path, std::ios::binary);
        std::error_code error;
        bytes = std::filesystem::file_size(path, error);
        progress = readProgress;
        return file && !error;
    }
    void open(std::span<const u8> data) {
        memory = data;
        bytes = data.size();
    }
    u64 size() const { return bytes; }
    size_t read(u64 at, void *data, size_t count) {
        if (at >= bytes)
            return 0;
        count = static_cast<size_t>(std::min<u64>(count, bytes - at));
        if (!file.is_open())
            std::memcpy(data, memory.data() + at, count);
        else {
            file.clear();
            file.seekg(static_cast<std::streamoff>(at));
            file.read(static_cast<char *>(data), static_cast<std::streamsize>(count));
            count = static_cast<size_t>(file.gcount());
        }
        furthest = std::max(furthest, at + count);
        if (progress && bytes)
            progress->percent = static_cast<s32>(furthest * 100 / bytes);
        return count;
    }

private:
    std::ifstream file;
    std::span<const u8> memory;
    u64 bytes = 0;
    u64 furthest = 0;
    ReadProgress *progress = nullptr;
};

// Reads a Source front to back through a buffer.
class SequentialReader {
public:
    explicit SequentialReader(Source &source) : source(source), buffer(lookAheadBytes) {}
    bool read(void *data, size_t count) {
        auto *out = static_cast<u8 *>(data);
        while (count) {
            if (position == end && !fill())
                return false;
            const size_t taken = std::min(count, end - position);
            std::memcpy(out, buffer.data() + position, taken);
            position += taken;
            out += taken;
            count -= taken;
        }
        return true;
    }
    bool readByte(u8 &value) { return read(&value, 1); }

private:
    bool fill() {
        end = source.read(at, buffer.data(), buffer.size());
        at += end;
        position = 0;
        return end != 0;
    }
    Source &source;
    std::vector<u8> buffer;
    u64 at = 0;
    size_t position = 0, end = 0;
};

FileFormat getFileFormat(Source &source) {
    std::array<u8, 8> magic{};
    const size_t count = source.read(0, magic.data(), magic.size());
    const auto startsWith = [&](std::string_view text) {
        return count >= text.size() && std::memcmp(magic.data(), text.data(), text.size()) == 0;
    };
    if (startsWith("PK\3\4") || startsWith("PK\5\6"))
        return FileFormat::zip;
    if (startsWith("7z\xBC\xAF\x27\x1C"))
        return FileFormat::sevenZip;
    if (startsWith("MComprHD"))
        return FileFormat::chd;
    if (startsWith(std::string_view("ECM\0", 4)))
        return FileFormat::ecm;
    if (startsWith("Rar!\x1A\x07"))
        return FileFormat::rar;
    return FileFormat::plain;
}

std::string readWhole(Source &source, std::vector<u8> &bytes) {
    if (source.size() > maxImageBytes)
        return notPs1DiscText;
    bytes.resize(static_cast<size_t>(source.size()));
    for (size_t at = 0; at < bytes.size();) {
        const size_t count = source.read(at, bytes.data() + at, std::min(readChunkBytes, bytes.size() - at));
        if (count == 0)
            return "The disc file is incomplete.";
        at += count;
    }
    return {};
}

std::string toUtf8(std::span<const u16> text) {
    std::string out;
    for (size_t i = 0; i < text.size() && text[i]; ++i) {
        u32 code = text[i];
        if (code >= 0xD800 && code < 0xDC00 && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000)
            code = 0x10000 + ((code - 0xD800) << 10) + (text[++i] - 0xDC00);
        if (code < 0x80)
            out += static_cast<char>(code);
        else if (code < 0x800)
            out += {static_cast<char>(0xC0 | code >> 6), static_cast<char>(0x80 | (code & 0x3F))};
        else if (code < 0x10000)
            out += {static_cast<char>(0xE0 | code >> 12), static_cast<char>(0x80 | (code >> 6 & 0x3F)),
                static_cast<char>(0x80 | (code & 0x3F))};
        else
            out += {static_cast<char>(0xF0 | code >> 18), static_cast<char>(0x80 | (code >> 12 & 0x3F)),
                static_cast<char>(0x80 | (code >> 6 & 0x3F)), static_cast<char>(0x80 | (code & 0x3F))};
    }
    return out;
}

struct ArchiveEntry {
    std::string name;
    u64 size = 0;
    u32 index = 0;  // in the archive
};

// The 7z decoder's view of a Source. `vt` is first, so the decoder's pointer to it is a pointer to this.
struct SevenZipStream {
    ISeekInStream vt;
    Source *source;
    u64 position;
};

const ISzAlloc sevenZipAlloc{SzAlloc, SzFree};

// A .zip or .7z on a Source: lists its files and extracts one into memory.
class Archive {
public:
    explicit Archive(Source &source) : source(source) {}
    Archive(const Archive &) = delete;
    Archive &operator=(const Archive &) = delete;
    ~Archive() {
        if (zipOpen)
            mz_zip_reader_end(&zip);
        if (sevenZipOpen)
            SzArEx_Free(&sevenZip, &sevenZipAlloc);
    }

    std::string open(FileFormat archiveFormat) {
        format = archiveFormat;
        return format == FileFormat::zip ? openZip() : openSevenZip();
    }

    std::string extract(const ArchiveEntry &entry, std::vector<u8> &bytes) {
        if (entry.size > maxImageBytes)
            return notPs1DiscText;
        return format == FileFormat::zip ? extractZip(entry, bytes) : extractSevenZip(entry, bytes);
    }

    std::vector<ArchiveEntry> entries;

private:
    std::string openZip() {
        zip.m_pRead = [](void *opaque, mz_uint64 at, void *data, size_t count) -> size_t {
            return static_cast<Source *>(opaque)->read(at, data, count);
        };
        zip.m_pIO_opaque = &source;
        if (!mz_zip_reader_init(&zip, source.size(), 0)) {
            logError("%s: %s", __func__, mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
            return damagedArchiveText;
        }
        zipOpen = true;
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(&zip, i, &stat) && !stat.m_is_directory)
                entries.push_back({stat.m_filename, stat.m_uncomp_size, i});
        }
        return {};
    }

    std::string extractZip(const ArchiveEntry &entry, std::vector<u8> &bytes) {
        bytes.resize(static_cast<size_t>(entry.size));
        if (mz_zip_reader_extract_to_mem(&zip, entry.index, bytes.data(), bytes.size(), 0))
            return {};
        const mz_zip_error error = mz_zip_get_last_error(&zip);
        logError("%s: %s: %s", __func__, entry.name.c_str(), mz_zip_get_error_string(error));
        if (error == MZ_ZIP_UNSUPPORTED_METHOD || error == MZ_ZIP_UNSUPPORTED_ENCRYPTION)
            return unsupportedArchiveText;
        return damagedArchiveText;
    }

    std::string openSevenZip() {
        static const bool crcTableReady = (CrcGenerateTable(), true);
        (void)crcTableReady;
        stream.vt.Read = [](ISeekInStreamPtr p, void *data, size_t *size) -> SRes {
            auto *self = reinterpret_cast<SevenZipStream *>(const_cast<ISeekInStream *>(p));
            *size = self->source->read(self->position, data, *size);
            self->position += *size;
            return SZ_OK;
        };
        stream.vt.Seek = [](ISeekInStreamPtr p, Int64 *position, ESzSeek origin) -> SRes {
            auto *self = reinterpret_cast<SevenZipStream *>(const_cast<ISeekInStream *>(p));
            const s64 base = origin == SZ_SEEK_SET ? 0 : origin == SZ_SEEK_CUR ? static_cast<s64>(self->position)
                                                                               : static_cast<s64>(self->source->size());
            if (base + *position < 0)
                return SZ_ERROR_PARAM;
            self->position = static_cast<u64>(base + *position);
            *position = static_cast<Int64>(self->position);
            return SZ_OK;
        };
        stream.source = &source;
        stream.position = 0;
        lookBuffer.resize(lookAheadBytes);
        LookToRead2_CreateVTable(&look, False);
        look.buf = lookBuffer.data();
        look.bufSize = lookBuffer.size();
        look.realStream = &stream.vt;
        LookToRead2_INIT(&look);
        SzArEx_Init(&sevenZip);
        sevenZipOpen = true;
        if (const SRes result = SzArEx_Open(&sevenZip, &look.vt, &sevenZipAlloc, &sevenZipAlloc); result != SZ_OK)
            return getSevenZipText(__func__, result);
        std::vector<u16> name;
        for (u32 i = 0; i < sevenZip.NumFiles; ++i) {
            if (SzArEx_IsDir(&sevenZip, i))
                continue;
            name.resize(SzArEx_GetFileNameUtf16(&sevenZip, i, nullptr));
            SzArEx_GetFileNameUtf16(&sevenZip, i, name.data());
            entries.push_back({toUtf8(name), SzArEx_GetFileSize(&sevenZip, i), i});
        }
        return {};
    }

    // Decodes the entry's whole folder (solid block) into `bytes`, then moves the entry to the front.
    std::string extractSevenZip(const ArchiveEntry &entry, std::vector<u8> &bytes) {
        const u32 folder = sevenZip.FileToFolder[entry.index];
        bytes.clear();
        if (folder == static_cast<u32>(-1))
            return {};
        const u64 folderSize = SzAr_GetFolderUnpackSize(&sevenZip.db, folder);
        if (folderSize > 2 * maxImageBytes)
            return notPs1DiscText;
        bytes.resize(static_cast<size_t>(folderSize));
        const SRes result = SzAr_DecodeFolder(&sevenZip.db, folder, &look.vt, sevenZip.dataPos, bytes.data(), bytes.size(),
            &sevenZipAlloc);
        if (result != SZ_OK)
            return getSevenZipText(__func__, result);
        const u64 offset = sevenZip.UnpackPositions[entry.index] - sevenZip.UnpackPositions[sevenZip.FolderToFile[folder]];
        if (offset + entry.size > bytes.size())
            return damagedArchiveText;
        std::memmove(bytes.data(), bytes.data() + offset, static_cast<size_t>(entry.size));
        bytes.resize(static_cast<size_t>(entry.size));
        if (SzBitWithVals_Check(&sevenZip.CRCs, entry.index) && CrcCalc(bytes.data(), bytes.size()) != sevenZip.CRCs.Vals[entry.index])
            return getSevenZipText(__func__, SZ_ERROR_CRC);
        return {};
    }

    static std::string getSevenZipText(const char *function, SRes result) {
        logError("%s: 7z error %d", function, result);
        if (result == SZ_ERROR_UNSUPPORTED)
            return unsupportedArchiveText;
        if (result == SZ_ERROR_MEM)
            return memoryText;
        return damagedArchiveText;
    }

    Source &source;
    FileFormat format = FileFormat::zip;
    mz_zip_archive zip{};
    bool zipOpen = false;
    SevenZipStream stream{};
    CLookToRead2 look{};
    std::vector<u8> lookBuffer;
    CSzArEx sevenZip{};
    bool sevenZipOpen = false;
};

bool isDiscName(std::string_view name) {
    const std::string extension = getLowerExtension(name);
    return extension == ".chd" || extension == ".bin" || extension == ".iso" || extension == ".img" || extension == ".ecm";
}

// The disc image in an archive: the file its .cue names, else the largest .chd, .bin, .iso, .img or .ecm, in that order.
std::string pickDiscEntry(Archive &archive, const ArchiveEntry *&picked) {
    picked = nullptr;
    for (const ArchiveEntry &cue : archive.entries) {
        if (getLowerExtension(cue.name) != ".cue" || cue.size > 1 << 16)
            continue;
        std::vector<u8> text;
        if (std::string problem = archive.extract(cue, text); !problem.empty())
            return problem;
        const std::string image = getCueImageName({reinterpret_cast<const char *>(text.data()), text.size()});
        for (const ArchiveEntry &entry : archive.entries) {
            const std::string_view base = getBaseName(entry.name);
            if (!image.empty() && (equalsIgnoringCase(base, getBaseName(image)) || equalsIgnoringCase(base, std::string(getBaseName(image)) + ".ecm"))) {
                picked = &entry;
                return {};
            }
        }
    }
    for (const char *extension : {".chd", ".bin", ".iso", ".img", ".ecm"}) {
        for (const ArchiveEntry &entry : archive.entries)
            if (getLowerExtension(entry.name) == extension && (!picked || entry.size > picked->size))
                picked = &entry;
        if (picked)
            return {};
    }
    return "The archive has no disc image (.cue and .bin, .iso or .chd).";
}

std::string_view getMetadataValue(std::string_view text, std::string_view key) {
    const size_t at = text.find(key);
    if (at == std::string_view::npos)
        return {};
    const std::string_view value = text.substr(at + key.size());
    return value.substr(0, value.find_first_of(" \0", 0, 2));
}

std::string readChd(Source &source, std::vector<u8> &bytes) {
    struct ChdFile {
        Source *source;
        u64 position;
    };
    static const core_file_callbacks callbacks{
        [](void *file) -> uint64_t { return static_cast<ChdFile *>(file)->source->size(); },
        [](void *data, size_t size, size_t count, void *opaque) -> size_t {
            auto *file = static_cast<ChdFile *>(opaque);
            if (size == 0)
                return 0;
            const size_t read = file->source->read(file->position, data, size * count);
            file->position += read;
            return read / size;
        },
        [](void *) { return 0; },
        [](void *opaque, int64_t offset, int origin) {
            auto *file = static_cast<ChdFile *>(opaque);
            const s64 base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<s64>(file->position) : static_cast<s64>(file->source->size());
            if (base + offset < 0)
                return -1;
            file->position = static_cast<u64>(base + offset);
            return 0;
        },
    };
    ChdFile file{&source, 0};
    chd_file *opened = nullptr;
    if (const chd_error error = chd_open_core_file_callbacks(&callbacks, &file, CHD_OPEN_READ, nullptr, &opened); error != CHDERR_NONE) {
        logError("%s: %s", __func__, chd_error_string(error));
        return error == CHDERR_REQUIRES_PARENT ? "This .chd needs its parent .chd." : "The .chd file is damaged.";
    }
    const std::unique_ptr<chd_file, decltype(&chd_close)> chd(opened, chd_close);
    const chd_header *header = chd_get_header(chd.get());
    std::array<char, 256> metadata{};
    u32 length = 0;
    chd_error error = chd_get_metadata(chd.get(), CDROM_TRACK_METADATA2_TAG, 0, metadata.data(), metadata.size() - 1, &length, nullptr, nullptr);
    if (error != CHDERR_NONE)
        error = chd_get_metadata(chd.get(), CDROM_TRACK_METADATA_TAG, 0, metadata.data(), metadata.size() - 1, &length, nullptr, nullptr);
    if (error != CHDERR_NONE || header->hunkbytes % chdFrameBytes != 0 || header->hunkbytes == 0) {
        logError("%s: no CD track: %s", __func__, chd_error_string(error));
        return notPs1DiscText;
    }
    const std::string_view text(metadata.data(), std::min<size_t>(length, metadata.size() - 1));
    const std::string_view type = getMetadataValue(text, "TYPE:"), framesText = getMetadataValue(text, "FRAMES:");
    u32 frames = 0;
    std::from_chars(framesText.data(), framesText.data() + framesText.size(), frames);
    // Track 1 is the data track; the image is its sectors as a bin (raw) or an iso holds them. Raw mode 1 is another
    // console's disc: the PlayStation's data sectors are mode 2.
    if (type == "MODE1_RAW") {
        logError("%s: track 1: %.*s", __func__, static_cast<int>(text.size()), text.data());
        return notPs1DiscText;
    }
    const u32 sectorBytes = type == "MODE2_RAW" ? rawSectorBytes : type == "MODE1" ? 2048 : 0;
    if (sectorBytes == 0 || frames == 0 || static_cast<u64>(frames) * sectorBytes > maxImageBytes) {
        logError("%s: track 1: %.*s", __func__, static_cast<int>(text.size()), text.data());
        return notPs1DiscText;
    }
    const u32 framesPerHunk = header->hunkbytes / chdFrameBytes;
    std::vector<u8> hunk(header->hunkbytes);
    bytes.resize(static_cast<size_t>(frames) * sectorBytes);
    for (u32 frame = 0; frame < frames; frame += framesPerHunk) {
        if (const chd_error readError = chd_read(chd.get(), frame / framesPerHunk, hunk.data()); readError != CHDERR_NONE) {
            logError("%s: hunk %u: %s", __func__, frame / framesPerHunk, chd_error_string(readError));
            return "The .chd file is damaged.";
        }
        for (u32 i = 0; i < framesPerHunk && frame + i < frames; ++i)
            std::memcpy(bytes.data() + static_cast<size_t>(frame + i) * sectorBytes, hunk.data() + i * chdFrameBytes, sectorBytes);
    }
    return {};
}

// ECM (by Neill Corlett) keeps sectors whose sync, header, EDC and ECC can be rebuilt as their data alone.
std::string readEcm(Source &source, std::vector<u8> &bytes) {
    constexpr const char *damagedText = "The .ecm file is damaged.";
    SequentialReader reader(source);
    std::array<u8, 4> magic{};
    reader.read(magic.data(), magic.size());
    bytes.clear();
    bytes.reserve(static_cast<size_t>(std::min<u64>(source.size() + source.size() / 4, maxImageBytes)));
    std::array<u8, rawSectorBytes> sector{};
    u32 edc = 0;
    for (;;) {
        u8 byte = 0;
        if (!reader.readByte(byte))
            return damagedText;
        const u8 type = byte & 3;
        u64 count = byte >> 2 & 0x1F;
        for (u32 shift = 5; byte & 0x80; shift += 7) {
            if (shift > 32 || !reader.readByte(byte))
                return damagedText;
            count |= static_cast<u64>(byte & 0x7F) << shift;
        }
        if (count == ecmEndCount)
            break;
        if (++count > 0x80000000)
            return damagedText;
        const size_t start = bytes.size();
        if (type == 0) {
            if (start + count > maxImageBytes)
                return notPs1DiscText;
            bytes.resize(start + static_cast<size_t>(count));
            if (!reader.read(bytes.data() + start, static_cast<size_t>(count)))
                return damagedText;
        } else {
            const auto sectorType = static_cast<EcmSectorType>(type);
            const u32 outBytes = sectorType == EcmSectorType::modeOne ? rawSectorBytes : modeTwoBytes;
            if (start + count * outBytes > maxImageBytes)
                return notPs1DiscText;
            for (u64 i = 0; i < count; ++i) {
                const bool read = sectorType == EcmSectorType::modeOne ? reader.read(&sector[0x0C], 3) && reader.read(&sector[0x10], 0x800)
                    : reader.read(&sector[0x14], sectorType == EcmSectorType::modeTwoFormOne ? 0x804 : 0x918);
                if (!read)
                    return damagedText;
                rebuildEcmSector(sector, sectorType);
                const u8 *out = sectorType == EcmSectorType::modeOne ? sector.data() : &sector[0x10];
                bytes.insert(bytes.end(), out, out + outBytes);
            }
        }
        edc = updateEdc(edc, std::span(bytes).subspan(start));
    }
    std::array<u8, 4> stored{};
    if (!reader.read(stored.data(), stored.size()))
        return damagedText;
    if ((stored[0] | stored[1] << 8 | stored[2] << 16 | static_cast<u32>(stored[3]) << 24) != edc) {
        logError("%s: EDC mismatch", __func__);
        return damagedText;
    }
    return {};
}

std::string readDisc(Source &source, std::vector<u8> &bytes) {
    switch (getFileFormat(source)) {
    case FileFormat::rar:
        return rarText;
    case FileFormat::chd:
        return readChd(source, bytes);
    case FileFormat::ecm:
        return readEcm(source, bytes);
    case FileFormat::plain:
        return readWhole(source, bytes);
    case FileFormat::zip:
    case FileFormat::sevenZip:
        break;
    }
    Archive archive(source);
    const ArchiveEntry *entry = nullptr;
    if (std::string problem = archive.open(getFileFormat(source)); !problem.empty())
        return problem;
    if (std::string problem = pickDiscEntry(archive, entry); !problem.empty())
        return problem;
    logInfo("%s: %s from the archive", __func__, entry->name.c_str());
    std::vector<u8> unpacked;
    if (std::string problem = archive.extract(*entry, unpacked); !problem.empty())
        return problem;
    Source inner;
    inner.open(unpacked);
    const FileFormat format = getFileFormat(inner);
    if (format == FileFormat::chd)
        return readChd(inner, bytes);
    if (format == FileFormat::ecm)
        return readEcm(inner, bytes);
    bytes = std::move(unpacked);
    return {};
}

constexpr std::array<u32, 256> edcTable = [] {
    std::array<u32, 256> table{};
    for (u32 i = 0; i < 256; ++i) {
        u32 edc = i;
        for (u32 bit = 0; bit < 8; ++bit)
            edc = edc >> 1 ^ (edc & 1 ? 0xD8018001 : 0);
        table[i] = edc;
    }
    return table;
}();

void writeU32(u8 *at, u32 value) {
    for (u32 i = 0; i < 4; ++i)
        at[i] = static_cast<u8>(value >> 8 * i);
}
}

std::string getCueImageName(std::string_view cue) {
    for (size_t start = 0, lines = 0; start < cue.size() && lines < 64; ++lines) {
        const size_t end = std::min(cue.find('\n', start), cue.size());
        std::string_view line = cue.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const size_t keyword = line.find_first_not_of(" \t");
        if (keyword == std::string_view::npos || line.substr(keyword, 5) != "FILE ")
            continue;
        const size_t open = line.find('"'), close = line.rfind('"');
        if (open != std::string_view::npos && close > open)
            return std::string(line.substr(open + 1, close - open - 1));
        const std::string_view rest = line.substr(keyword + 5);
        return std::string(rest.substr(0, rest.find(' ')));
    }
    return {};
}

u32 updateEdc(u32 edc, std::span<const u8> bytes) {
    for (const u8 byte : bytes)
        edc = edc >> 8 ^ edcTable[(edc ^ byte) & 0xFF];
    return edc;
}

void rebuildEcmSector(std::span<u8, 2352> sector, EcmSectorType type) {
    static constexpr u8 sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    std::memcpy(sector.data(), sync, sizeof sync);
    if (type == EcmSectorType::modeOne) {
        sector[0x0F] = 1;
        writeU32(&sector[0x810], updateEdc(0, sector.first(0x810)));
        std::memset(&sector[0x814], 0, 8);
        ecc_generate(sector.data());
        return;
    }
    sector[0x0F] = 2;
    std::memcpy(&sector[0x10], &sector[0x14], 4);  // the subheader is stored twice
    if (type == EcmSectorType::modeTwoFormOne) {
        writeU32(&sector[0x818], updateEdc(0, sector.subspan(0x10, 0x808)));
        ecc_generate(sector.data());
    } else
        writeU32(&sector[0x92C], updateEdc(0, sector.subspan(0x10, 0x91C)));
}

std::string readDiscImage(const std::filesystem::path &path, std::vector<u8> &bytes, ReadProgress *progress) {
    std::filesystem::path image = path;
    if (getLowerExtension(path.filename().string()) == ".cue") {
        std::ifstream cue(path, std::ios::binary);
        std::string text(64 << 10, '\0');
        cue.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<size_t>(cue.gcount()));
        const std::string name = getCueImageName(text);
        image = name.empty() ? path : path.parent_path() / std::filesystem::path(std::u8string(name.begin(), name.end()));
        if (std::error_code error; !std::filesystem::exists(image, error) && std::filesystem::exists(image.string() + ".ecm", error))
            image += ".ecm";
    }
    Source source;
    if (!source.open(image, progress))
        return "Can't read " + image.string() + ".";
    try {
        std::string problem = readDisc(source, bytes);
        if (progress)
            progress->percent = -1;
        return problem;
    } catch (const std::bad_alloc &) {
        bytes = {};
        if (progress)
            progress->percent = -1;
        logError("%s: out of memory", __func__);
        return memoryText;
    }
}

std::string readPatchFile(const std::filesystem::path &path, std::vector<u8> &bytes) {
    Source source;
    if (!source.open(path, nullptr))
        return "Can't read " + path.string() + ".";
    const FileFormat format = getFileFormat(source);
    if (format == FileFormat::rar)
        return rarText;
    if (format != FileFormat::zip && format != FileFormat::sevenZip)
        return readWhole(source, bytes);
    Archive archive(source);
    if (std::string problem = archive.open(format); !problem.empty())
        return problem;
    for (const ArchiveEntry &entry : archive.entries)
        if (getLowerExtension(entry.name) == ".xdelta")
            return archive.extract(entry, bytes);
    return "The archive has no English patch (.xdelta).";
}

SetupFileKind getSetupFileKind(const std::filesystem::path &path) {
    if (getLowerExtension(path.filename().string()) == ".xdelta")
        return SetupFileKind::patch;
    Source source;
    if (!source.open(path, nullptr))
        return SetupFileKind::disc;
    const FileFormat format = getFileFormat(source);
    if (format != FileFormat::zip && format != FileFormat::sevenZip)
        return SetupFileKind::disc;
    Archive archive(source);
    if (!archive.open(format).empty())
        return SetupFileKind::none;
    const auto has = [&](auto test) { return std::ranges::any_of(archive.entries, [&](const ArchiveEntry &entry) { return test(entry.name); }); };
    if (has(isDiscName))
        return SetupFileKind::disc;
    if (has([](std::string_view name) { return getLowerExtension(name) == ".xdelta"; }))
        return SetupFileKind::patch;
    return SetupFileKind::none;
}
}
