#include "vcdiff.h"
#include "xz.h"
#include <array>
#include <cstring>
#include <format>
#include <memory>

namespace smt {
namespace {
enum class Instruction : u8 { none, add, run, copy };

struct Code {
    Instruction type1 = Instruction::none, type2 = Instruction::none;
    u8 size1 = 0, size2 = 0, mode1 = 0, mode2 = 0;
};

constexpr u32 nearSize = 4;
constexpr u32 sameSize = 3;
constexpr u32 modeSelf = 0;
constexpr u32 modeHere = 1;
constexpr u32 modeCount = 2 + nearSize + sameSize;

// RFC 3284 section 5.6.
constexpr std::array<Code, 256> makeCodeTable() {
    std::array<Code, 256> table{};
    u32 i = 0;
    table[i++] = {Instruction::run, Instruction::none, 0, 0, 0, 0};
    for (u8 size = 0; size <= 17; ++size)
        table[i++] = {Instruction::add, Instruction::none, size, 0, 0, 0};
    for (u8 mode = 0; mode < modeCount; ++mode) {
        table[i++] = {Instruction::copy, Instruction::none, 0, 0, mode, 0};
        for (u8 size = 4; size <= 18; ++size)
            table[i++] = {Instruction::copy, Instruction::none, size, 0, mode, 0};
    }
    for (u8 mode = 0; mode <= 5; ++mode)
        for (u8 add = 1; add <= 4; ++add)
            for (u8 copy = 4; copy <= 6; ++copy)
                table[i++] = {Instruction::add, Instruction::copy, add, copy, 0, mode};
    for (u8 mode = 6; mode < modeCount; ++mode)
        for (u8 add = 1; add <= 4; ++add)
            table[i++] = {Instruction::add, Instruction::copy, add, 4, 0, mode};
    for (u8 mode = 0; mode < modeCount; ++mode)
        table[i++] = {Instruction::copy, Instruction::add, 4, 1, mode, 0};
    return table;
}
constexpr std::array<Code, 256> codeTable = makeCodeTable();

enum : u8 { headerSecondary = 1, headerCodeTable = 2, headerApp = 4 };
enum : u8 { windowSource = 1, windowTarget = 2, windowAdler32 = 4 };
constexpr u8 secondaryLzma = 2;
constexpr u32 maxDictionary = 64u << 20;

struct Reader {
    std::span<const u8> data;
    std::size_t at = 0;

    bool readByte(u8 &value) {
        if (at >= data.size())
            return false;
        value = data[at++];
        return true;
    }
    bool readNumber(u64 &value) {
        value = 0;
        for (u32 i = 0; i < 10; ++i) {
            u8 byte;
            if (!readByte(byte))
                return false;
            value = value << 7 | (byte & 0x7F);
            if (!(byte & 0x80))
                return true;
        }
        return false;
    }
    bool readSpan(u64 size, std::span<const u8> &out) {
        if (size > data.size() - at)
            return false;
        out = data.subspan(at, size);
        at += size;
        return true;
    }
};

struct XzStream {
    XzStream() {
        static const bool tables = (xz_crc32_init(), xz_crc64_init(), true);
        (void)tables;
        decoder = xz_dec_init(XZ_DYNALLOC, maxDictionary);
    }
    ~XzStream() { xz_dec_end(decoder); }
    XzStream(const XzStream &) = delete;
    XzStream &operator=(const XzStream &) = delete;
    xz_dec *decoder = nullptr;
};

// A section compressed by xdelta3: its decoded size, then the next part of that section kind's xz stream.
std::string decompressSection(std::unique_ptr<XzStream> &stream, std::span<const u8> section, std::vector<u8> &out) {
    Reader reader{section};
    u64 size;
    if (!reader.readNumber(size) || size > 1u << 30)
        return std::format("{}: bad decoded size", __func__);
    if (!stream)
        stream = std::make_unique<XzStream>();
    out.resize(size);
    xz_buf buffer{section.data(), reader.at, section.size(), out.data(), 0, out.size()};
    while (buffer.in_pos < buffer.in_size || buffer.out_pos < buffer.out_size) {
        const std::size_t in = buffer.in_pos, produced = buffer.out_pos;
        const xz_ret result = xz_dec_run(stream->decoder, &buffer);
        if (result == XZ_UNSUPPORTED_CHECK || result == XZ_OK || result == XZ_STREAM_END) {
            if (result == XZ_STREAM_END && buffer.in_pos < buffer.in_size)
                return std::format("{}: {} bytes after the stream end", __func__, buffer.in_size - buffer.in_pos);
            if (result != XZ_UNSUPPORTED_CHECK && buffer.in_pos == in && buffer.out_pos == produced)
                break;
            continue;
        }
        return std::format("{}: xz error {}", __func__, static_cast<int>(result));
    }
    if (buffer.out_pos != buffer.out_size)
        return std::format("{}: {} of {} bytes decoded", __func__, buffer.out_pos, buffer.out_size);
    return {};
}

struct AddressCache {
    std::array<u64, nearSize> near{};
    std::array<u64, sameSize * 256> same{};
    u32 nextSlot = 0;

    bool decode(u64 here, u32 mode, Reader &addresses, u64 &address) {
        u64 value;
        if (mode < 2 + nearSize) {
            if (!addresses.readNumber(value))
                return false;
            address = mode == modeSelf ? value : mode == modeHere ? here - value : near[mode - 2] + value;
        } else {
            u8 byte;
            if (!addresses.readByte(byte))
                return false;
            address = same[(mode - 2 - nearSize) * 256 + byte];
        }
        near[nextSlot] = address;
        nextSlot = (nextSlot + 1) % nearSize;
        same[address % same.size()] = address;
        return address < here;
    }
};
}

u32 getAdler32(std::span<const u8> data) {
    constexpr u32 modulus = 65521;
    u32 a = 1, b = 0;
    for (const u8 byte : data) {
        a = (a + byte) % modulus;
        b = (b + a) % modulus;
    }
    return b << 16 | a;
}

std::string applyVcdiff(std::span<const u8> delta, std::span<const u8> source, std::vector<u8> &target) {
    target.clear();
    Reader file{delta};
    std::span<const u8> magic;
    if (!file.readSpan(4, magic) || magic[0] != 0xD6 || magic[1] != 0xC3 || magic[2] != 0xC4 || magic[3] != 0)
        return std::format("{}: not a VCDIFF file", __func__);
    u8 header;
    if (!file.readByte(header))
        return std::format("{}: no header", __func__);
    if (header & headerCodeTable)
        return std::format("{}: custom code tables are not supported", __func__);
    if (header & headerSecondary) {
        u8 id;
        if (!file.readByte(id) || id != secondaryLzma)
            return std::format("{}: secondary compressor {} is not supported", __func__, id);
    }
    if (header & headerApp) {
        u64 size;
        std::span<const u8> app;
        if (!file.readNumber(size) || !file.readSpan(size, app))
            return std::format("{}: bad application header", __func__);
    }
    std::array<std::unique_ptr<XzStream>, 3> streams;
    std::array<std::vector<u8>, 3> decoded;
    for (u32 window = 0; file.at < delta.size(); ++window) {
        u8 indicator, deltaIndicator;
        u64 segmentSize = 0, segmentPosition = 0, encodingSize, windowSize;
        if (!file.readByte(indicator))
            return std::format("{}: window {} truncated", __func__, window);
        if (indicator & (windowSource | windowTarget)) {
            if (!file.readNumber(segmentSize) || !file.readNumber(segmentPosition))
                return std::format("{}: window {} truncated", __func__, window);
        }
        if (!file.readNumber(encodingSize))
            return std::format("{}: window {} truncated", __func__, window);
        const std::size_t encodingEnd = file.at + encodingSize;
        std::array<u64, 3> sizes;
        if (!file.readNumber(windowSize) || !file.readByte(deltaIndicator) || !file.readNumber(sizes[0])
            || !file.readNumber(sizes[1]) || !file.readNumber(sizes[2]) || windowSize > 1u << 30)
            return std::format("{}: window {} truncated", __func__, window);
        std::span<const u8> checksum;
        if ((indicator & windowAdler32) && !file.readSpan(4, checksum))
            return std::format("{}: window {} truncated", __func__, window);
        std::span<const u8> segment;
        if (indicator & windowSource) {
            if (segmentPosition > source.size() || segmentSize > source.size() - segmentPosition)
                return std::format("{}: window {} reads past the source's {} bytes", __func__, window, source.size());
            segment = source.subspan(segmentPosition, segmentSize);
        } else if (indicator & windowTarget) {
            if (segmentPosition > target.size() || segmentSize > target.size() - segmentPosition)
                return std::format("{}: window {} reads past the target", __func__, window);
        }
        std::array<std::span<const u8>, 3> sections;
        for (u32 i = 0; i < 3; ++i) {
            if (!file.readSpan(sizes[i], sections[i]))
                return std::format("{}: window {} truncated", __func__, window);
            if ((deltaIndicator & 1 << i) && !sections[i].empty()) {
                if (!(header & headerSecondary))
                    return std::format("{}: window {} is compressed but the file names no compressor", __func__, window);
                if (std::string error = decompressSection(streams[i], sections[i], decoded[i]); !error.empty())
                    return std::format("{}: window {}: {}", __func__, window, error);
                sections[i] = decoded[i];
            }
        }
        if (file.at != encodingEnd)
            return std::format("{}: window {} encoding size mismatch", __func__, window);

        const std::size_t start = target.size();
        target.resize(start + windowSize);
        // The target segment is copied first: target.resize may move it.
        std::vector<u8> targetSegment;
        if (indicator & windowTarget) {
            targetSegment.assign(target.begin() + segmentPosition, target.begin() + segmentPosition + segmentSize);
            segment = targetSegment;
        }
        u8 *out = target.data() + start;
        Reader data{sections[0]}, instructions{sections[1]}, addresses{sections[2]};
        AddressCache cache;
        u64 position = 0;
        auto run = [&](Instruction type, u64 size, u32 mode) -> bool {
            if (type == Instruction::none)
                return true;
            if (size == 0 && !instructions.readNumber(size))
                return false;
            if (size > windowSize - position)
                return false;
            if (type == Instruction::add) {
                std::span<const u8> bytes;
                if (!data.readSpan(size, bytes))
                    return false;
                std::memcpy(out + position, bytes.data(), size);
            } else if (type == Instruction::run) {
                u8 byte;
                if (!data.readByte(byte))
                    return false;
                std::memset(out + position, byte, size);
            } else {
                u64 address;
                if (!cache.decode(segment.size() + position, mode, addresses, address))
                    return false;
                for (u64 i = 0; i < size; ++i, ++address)
                    out[position + i] = address < segment.size() ? segment[address] : out[address - segment.size()];
            }
            position += size;
            return true;
        };
        while (instructions.at < instructions.data.size()) {
            u8 index;
            instructions.readByte(index);
            const Code &code = codeTable[index];
            if (!run(code.type1, code.size1, code.mode1) || !run(code.type2, code.size2, code.mode2))
                return std::format("{}: window {} has a bad instruction at {}", __func__, window, instructions.at);
        }
        if (position != windowSize)
            return std::format("{}: window {} decodes {} of {} bytes", __func__, window, position, windowSize);
        if (!checksum.empty()) {
            const u32 expected = static_cast<u32>(checksum[0]) << 24 | checksum[1] << 16 | checksum[2] << 8 | checksum[3];
            if (getAdler32({out, windowSize}) != expected)
                return std::format("{}: window {} fails its adler32 (wrong source file?)", __func__, window);
        }
    }
    return {};
}
}
