// GPU dumps in PCSX-Redux's format: the writer records the game's GPU traffic, the player runs a dump through the
// renderer.
#include "gpudump.h"
#include "config.h"
#include "log.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace smt {
namespace {
constexpr std::array<u32, 4> magic = {0x47585350, 0x55445550, 0x3176504D, 0x00003172};  // "PSXGPUDUMPv1r1\0\0"
constexpr u32 lengthMask = 0xFFFFFF;
constexpr u32 gpuVersion = 2;  // GPU v2, 1 MiB of VRAM
constexpr const char *gameId = "SLPS03170";

// GP1 commands.
constexpr u32 gp1Reset = 0x00, gp1ClearFifo = 0x01, gp1Enable = 0x03, gp1Start = 0x05, gp1HorizontalRange = 0x06,
              gp1VerticalRange = 0x07, gp1Mode = 0x08;
// The display ranges PsyQ sets for NTSC: from GPU clock 0x258 and line 16, as Redux records SMT1's.
constexpr u32 rangeLeft = 0x258, rangeTop = 0x10;
// GP0 transfer commands.
constexpr u32 gp0Fill = 0x02, gp0Copy = 0x80, gp0Upload = 0xA0, gp0Store = 0xC0;

struct Width {
    u32 pixels, mode, clocks;  // display width, GP1(08) bits, GPU clocks per pixel
};
constexpr std::array<Width, 5> widths = {{{256, 0, 10}, {320, 1, 8}, {512, 2, 5}, {640, 3, 4}, {368, 0x40, 7}}};
constexpr u32 modeRgb24 = 1 << 4, mode480 = 1 << 2 | 1 << 5;

u32 getXy(s32 x, s32 y) { return (static_cast<u32>(x) & 0xFFFF) | static_cast<u32>(y) << 16; }

u32 getCode(u32 word) { return word >> 24; }

// Pixels of a 0xA0 or 0xC0 transfer as the GPU reads its size word.
VramRect getTransferRect(u32 xy, u32 size) {
    return {static_cast<s32>(xy & 0x3FF), static_cast<s32>(xy >> 16 & 0x1FF),
        static_cast<s32>(((size & 0xFFFF) - 1) & 0x3FF) + 1, static_cast<s32>(((size >> 16) - 1) & 0x1FF) + 1};
}

u32 getPolylineLength(std::span<const u32> words, bool gouraud) {
    u32 index = 2;
    for (u32 point = 1;; ++point) {
        if (index >= words.size())
            return 0;
        if (point >= 2 && (words[index] & 0xF000F000) == 0x50005000)
            return index + 1;
        index += gouraud ? 2 : 1;
    }
}
}

std::array<u32, 5> getDisplayWords(const DisplayState &display) {
    Width width = widths[1];
    for (const Width &entry : widths)
        if (entry.pixels == static_cast<u32>(display.rect.w))
            width = entry;
    const u32 mode = width.mode | (display.rgb24 ? modeRgb24 : 0) | (display.rect.h > 256 ? mode480 : 0);
    const u32 lines = static_cast<u32>(display.rect.h > 256 ? display.rect.h / 2 : display.rect.h);
    return {gp1Mode << 24 | mode, gp1HorizontalRange << 24 | rangeLeft | (rangeLeft + width.pixels * width.clocks) << 12,
        gp1VerticalRange << 24 | rangeTop | (rangeTop + lines) << 10,
        gp1Start << 24 | (static_cast<u32>(display.rect.x) & 0x3FF) | (static_cast<u32>(display.rect.y) & 0x1FF) << 10,
        gp1Enable << 24 | (display.enabled ? 0 : 1)};
}

std::array<u32, 6> getStateWords(const DrawState &state) {
    return {0xE1000000 | state.mode, 0xE2000000 | state.window,
        0xE3000000 | static_cast<u32>(state.left) | static_cast<u32>(state.top) << 10,
        0xE4000000 | static_cast<u32>(state.right) | static_cast<u32>(state.bottom) << 10,
        0xE5000000 | (static_cast<u32>(state.offsetX) & 0x7FF) | (static_cast<u32>(state.offsetY) & 0x7FF) << 11,
        0xE6000000 | (state.setMask ? 1u : 0u) | (state.checkMask ? 2u : 0u)};
}

u32 getCommandLength(std::span<const u32> words) {
    if (words.empty())
        return 0;
    const u32 code = getCode(words[0]);
    u32 length = 1;
    if (code >= 0x20 && code < 0x40) {
        const u32 points = code & 0x08 ? 4 : 3;
        length = 1 + points + (code & 0x04 ? points : 0) + (code & 0x10 ? points - 1 : 0);
    } else if (code >= 0x40 && code < 0x60) {
        if (code & 0x08)
            return getPolylineLength(words, code & 0x10);
        length = code & 0x10 ? 4 : 3;
    } else if (code >= 0x60 && code < 0x80) {
        length = 2 + (code & 0x04 ? 1 : 0) + ((code >> 3 & 3) == 0 ? 1 : 0);
    } else if (code == gp0Fill) {
        length = 3;
    } else if ((code & 0xE0) == gp0Copy) {
        length = 4;
    } else if ((code & 0xE0) == gp0Upload) {
        if (words.size() < 3)
            return 0;
        const VramRect rect = getTransferRect(words[1], words[2]);
        length = 3 + static_cast<u32>(rect.w * rect.h + 1) / 2;
    } else if ((code & 0xE0) == gp0Store) {
        length = 3;
    }
    return words.size() < length ? 0 : length;
}

GpuDumpWriter::GpuDumpWriter(const std::string &path) : file(std::fopen(path.c_str(), "wb")), path(path) {
    if (!file) {
        logError("%s: can't write %s", __func__, path.c_str());
        std::abort();
    }
}

GpuDumpWriter::~GpuDumpWriter() {
    flushPending();
    std::fclose(file);
    if (recording)
        logInfo("gpu dump: %llu vsyncs in %s", static_cast<unsigned long long>(vsyncs), path.c_str());
}

void GpuDumpWriter::begin(Renderer &renderer) {
    std::lock_guard hold(mutex);
    if (std::fwrite(magic.data(), sizeof(u32), magic.size(), file) != magic.size()) {
        logError("%s: can't write %s", __func__, path.c_str());
        std::abort();
    }
    const u32 version = gpuVersion;
    writePacket(DumpPacket::gpuVersion, {&version, 1});
    writeString(DumpPacket::gameId, gameId);
    writeString(DumpPacket::videoFormat, "NTSC");
    writeString(DumpPacket::comment, appId);
    const u32 reset = gp1Reset << 24;
    writePacket(DumpPacket::gp1, {&reset, 1});
    const std::vector<u16> vram = renderer.readVram({0, 0, vramWidth, vramHeight});
    std::vector<u32> upload = {gp0Upload << 24, 0, vramHeight << 16 | vramWidth};
    for (u32 i = 0; i < vramPixels; i += 2)
        upload.push_back(vram[i] | static_cast<u32>(vram[i + 1]) << 16);
    writePacket(DumpPacket::gp0, upload);
    writePacket(DumpPacket::gp0, getStateWords(renderer.state));
    writePacket(DumpPacket::gp1, getDisplayWords(renderer.displayState));
    writePacket(DumpPacket::traceBegin, {});
    std::fflush(file);
    recording = true;
    renderer.dumpWriter = this;
}

void GpuDumpWriter::writeGp0(std::span<const u32> words) {
    std::lock_guard hold(mutex);
    if (!pending.empty() && pendingType != DumpPacket::gp0)
        flushPending();
    pendingType = DumpPacket::gp0;
    pending.insert(pending.end(), words.begin(), words.end());
}

void GpuDumpWriter::writeGp1(u32 word) {
    std::lock_guard hold(mutex);
    if (!pending.empty() && pendingType != DumpPacket::gp1)
        flushPending();
    pendingType = DumpPacket::gp1;
    pending.push_back(word);
}

void GpuDumpWriter::writeFill(const VramRect &rect, u32 color) {
    std::lock_guard hold(mutex);
    const std::array<u32, 3> words = {gp0Fill << 24 | (color & 0xFFFFFF), getXy(rect.x, rect.y), getXy(rect.w, rect.h)};
    writeGp0(words);
}

void GpuDumpWriter::writeUpload(const VramRect &rect, std::span<const u16> pixels) {
    std::lock_guard hold(mutex);
    const std::array<u32, 3> header = {gp0Upload << 24, getXy(rect.x, rect.y), getXy(rect.w, rect.h)};
    writeGp0(header);
    for (std::size_t i = 0; i < pixels.size(); i += 2)
        pending.push_back(pixels[i] | (i + 1 < pixels.size() ? static_cast<u32>(pixels[i + 1]) << 16 : 0));
}

void GpuDumpWriter::writeCopy(const VramRect &source, s32 x, s32 y) {
    std::lock_guard hold(mutex);
    const std::array<u32, 4> words = {gp0Copy << 24, getXy(source.x, source.y), getXy(x, y), getXy(source.w, source.h)};
    writeGp0(words);
}

void GpuDumpWriter::writeStore(const VramRect &rect) {
    std::lock_guard hold(mutex);
    const std::array<u32, 3> words = {gp0Store << 24, getXy(rect.x, rect.y), getXy(rect.w, rect.h)};
    writeGp0(words);
    flushPending();
    const u32 count = static_cast<u32>(rect.w * rect.h + 1) / 2;
    writePacket(DumpPacket::throwAway, {&count, 1});
}

void GpuDumpWriter::writeDisplay(const DisplayState &display) {
    std::lock_guard hold(mutex);
    for (const u32 word : getDisplayWords(display))
        writeGp1(word);
}

void GpuDumpWriter::writeVsync() {
    std::lock_guard hold(mutex);
    if (!recording)
        return;
    flushPending();
    writePacket(DumpPacket::vsync, {});
    std::fflush(file);
    ++vsyncs;
}

void GpuDumpWriter::writePacket(DumpPacket type, std::span<const u32> words) {
    do {
        const u32 length = static_cast<u32>(std::min<std::size_t>(words.size(), lengthMask));
        const u32 header = static_cast<u32>(type) << 24 | length;
        if (std::fwrite(&header, sizeof header, 1, file) != 1 ||
            std::fwrite(words.data(), sizeof(u32), length, file) != length) {
            logError("%s: can't write %s", __func__, path.c_str());
            std::abort();
        }
        words = words.subspan(length);
    } while (!words.empty());
}

void GpuDumpWriter::writeString(DumpPacket type, std::string_view text) {
    std::vector<u32> words((text.size() + 4) / 4, 0);
    std::memcpy(words.data(), text.data(), text.size());
    writePacket(type, words);
}

void GpuDumpWriter::flushPending() {
    if (pending.empty())
        return;
    writePacket(pendingType, pending);
    pending.clear();
}

GpuDumpPlayer::GpuDumpPlayer(Renderer &renderer) : renderer(renderer) {}

bool GpuDumpPlayer::open(const std::string &path, std::string &error) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        error = "can't read " + path;
        return false;
    }
    const auto size = static_cast<std::size_t>(in.tellg());
    words.resize(size / 4);
    in.seekg(0);
    in.read(reinterpret_cast<char *>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    if (words.size() < magic.size() || !std::equal(magic.begin(), magic.end(), words.begin())) {
        error = path + " is not a GPU dump (PSXGPUDUMPv1r1)";
        return false;
    }
    position = magic.size();
    return true;
}

GpuDumpPlayer::Step GpuDumpPlayer::play() {
    while (position < words.size()) {
        const u32 header = words[position];
        const auto type = static_cast<DumpPacket>(header >> 24);
        const u64 length = header & lengthMask;
        if (position + 1 + length > words.size()) {
            logWarning("%s: a packet at word %llu runs past the end", __func__, static_cast<unsigned long long>(position));
            break;
        }
        packetStart = position;
        position += 1 + length;
        const std::span<const u32> payload(words.data() + packetStart + 1, length);
        switch (type) {
        case DumpPacket::gp0: {
            fifo.insert(fifo.end(), payload.begin(), payload.end());
            for (;;) {
                const std::span<const u32> pending = std::span<const u32>(fifo).subspan(fifoRead);
                const u32 used = getCommandLength(pending);
                if (!used)
                    break;
                runCommand(pending.first(used));
                fifoRead += used;
                ++commands;
                if (commands == stopAfter) {
                    // The stop command ends in this packet: the words after it are the fifo's rest.
                    cutEnd = position - (fifo.size() - fifoRead);
                    return Step::stopped;
                }
            }
            fifo.erase(fifo.begin(), fifo.begin() + static_cast<std::ptrdiff_t>(fifoRead));
            fifoRead = 0;
            break;
        }
        case DumpPacket::gp1:
            for (const u32 word : payload)
                runGp1(word);
            break;
        case DumpPacket::vsync:
            ++vsyncs;
            renderer.setDisplay(renderer.displayState);
            renderer.drawSync();
            return Step::vsync;
        default: break;  // reads, the trace begin, field, and text packets change no VRAM
        }
    }
    return Step::end;
}

std::vector<u32> GpuDumpPlayer::getCut() const {
    std::vector<u32> cut(words.begin(), words.begin() + static_cast<std::ptrdiff_t>(cutEnd));
    cut[packetStart] = (cut[packetStart] & ~lengthMask) | static_cast<u32>(cutEnd - packetStart - 1);
    cut.push_back(static_cast<u32>(DumpPacket::vsync) << 24);
    return cut;
}

void GpuDumpPlayer::runCommand(std::span<const u32> command) {
    lastCommand.assign(command.begin(), command.end());
    const u32 code = getCode(command[0]);
    if ((code & 0xE0) == gp0Upload) {
        upload(command);
        return;
    }
    if ((code & 0xE0) == gp0Store || (code >= 0x03 && code < 0x20) || code == 0xE0 || code > 0xE6) {
        ++skipped;
        return;
    }
    // 0x81-0x9F are copies too.
    if ((code & 0xE0) == gp0Copy)
        lastCommand[0] = gp0Copy << 24 | (command[0] & 0xFFFFFF);
    Command decoded;
    std::string error;
    if (!decodeCommand(renderer.state, lastCommand, decoded, error)) {
        logWarning("gpu dump: command %llu: %s", static_cast<unsigned long long>(commands + 1), error.c_str());
        ++skipped;
        return;
    }
    renderer.recordCommand(decoded);
}

// The GPU wraps an upload around VRAM's edges; the renderer clips, so each row is cut where it wraps.
void GpuDumpPlayer::upload(std::span<const u32> command) {
    const VramRect rect = getTransferRect(command[1], command[2]);
    std::vector<u16> pixels(static_cast<std::size_t>(rect.w) * rect.h);
    for (std::size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<u16>(command[3 + i / 2] >> (i % 2 * 16));
    if (rect.x + rect.w <= static_cast<s32>(vramWidth) && rect.y + rect.h <= static_cast<s32>(vramHeight)) {
        renderer.loadImage(rect, pixels);
        return;
    }
    for (s32 row = 0; row < rect.h; ++row) {
        const s32 y = (rect.y + row) % static_cast<s32>(vramHeight);
        const s32 first = std::min(rect.w, static_cast<s32>(vramWidth) - rect.x);
        const std::span<const u16> line(&pixels[static_cast<std::size_t>(row) * rect.w], rect.w);
        renderer.loadImage({rect.x, y, first, 1}, line.first(first));
        if (first < rect.w)
            renderer.loadImage({0, y, rect.w - first, 1}, line.subspan(first));
    }
}

void GpuDumpPlayer::runGp1(u32 word) {
    DisplayState &display = renderer.displayState;
    switch (getCode(word) & 0x3F) {
    case gp1Reset:
        renderer.state = {};
        renderer.state.right = renderer.state.bottom = 0;
        display.enabled = false;
        [[fallthrough]];
    case gp1ClearFifo:
        fifo.clear();
        fifoRead = 0;
        return;
    case gp1Enable: display.enabled = !(word & 1); return;
    case gp1Start:
        display.rect.x = static_cast<s32>(word & 0x3FF);
        display.rect.y = static_cast<s32>(word >> 10 & 0x1FF);
        return;
    case gp1Mode: {
        display.rect.w = static_cast<s32>(word & 0x40 ? 368 : widths[word & 3].pixels);
        display.rect.h = (word & mode480) == mode480 ? 480 : 240;
        display.rgb24 = word & modeRgb24;
        return;
    }
    default: return;
    }
}
}
