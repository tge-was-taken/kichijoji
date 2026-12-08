#pragma once
// GPU dumps in PCSX-Redux's format (ps1dev standards GPUDUMP.md v1r1): little-endian words, a 16-byte magic, then
// packets of a header word (type in the top byte, payload length in words below) and the payload.
#include "renderer.h"
#include "types.h"
#include <array>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace smt {
enum class DumpPacket : u8 {
    gp0 = 0x00,
    gp1 = 0x01,
    vsync = 0x02,
    throwAway = 0x03,  ///< words read from GP0 and dropped
    readback = 0x04,
    traceBegin = 0x05,  ///< the packets before it restore the GPU state
    gpuVersion = 0x06,
    interlaceField = 0x07,
    gameId = 0x10,
    videoFormat = 0x11,
    comment = 0x12,
};

/// The GP1 words that set `display`: mode, ranges, start and enable, as PsyQ's PutDispEnv and SetDispMask write them.
std::array<u32, 5> getDisplayWords(const DisplayState &display);
/// The GP0 words 0xE1-0xE6 that set `state`.
std::array<u32, 6> getStateWords(const DrawState &state);
/// The words of a GP0 command at the start of `words`, uploads with their pixels; 0 when `words` does not hold all of
/// it yet.
u32 getCommandLength(std::span<const u32> words);

/// Writes the game's GPU traffic as a dump: the GP0 words of its packets and VRAM transfers, GP1 words for its
/// display, a vsync per vblank. Game thread and the vblank handler, which runs beside it.
struct GpuDumpWriter {
    /// Opens `path`; aborts when it cannot.
    explicit GpuDumpWriter(const std::string &path);
    ~GpuDumpWriter();
    GpuDumpWriter(const GpuDumpWriter &) = delete;
    GpuDumpWriter &operator=(const GpuDumpWriter &) = delete;
    /// Writes the header and the state restore (GP1 reset, all of VRAM, the draw state, the display), then the trace
    /// begin marker, and starts recording the renderer's traffic.
    void begin(Renderer &renderer);
    void writeGp0(std::span<const u32> words);
    void writeGp1(u32 word);
    /// GP0 0x02 (ClearImage), 0xA0 with the pixels (LoadImage), 0x80 (MoveImage), 0xC0 and the words read back
    /// (StoreImage).
    void writeFill(const VramRect &rect, u32 color);
    void writeUpload(const VramRect &rect, std::span<const u16> pixels);
    void writeCopy(const VramRect &source, s32 x, s32 y);
    void writeStore(const VramRect &rect);
    void writeDisplay(const DisplayState &display);
    void writeVsync();

    FILE *file = nullptr;
    std::string path;
    std::recursive_mutex mutex;  ///< the game thread's writes and the vblank handler's vsync; held by each write
    bool recording = false;
    u64 vsyncs = 0;

private:
    void writePacket(DumpPacket type, std::span<const u32> words);
    void writeString(DumpPacket type, std::string_view text);
    void flushPending();
    DumpPacket pendingType = DumpPacket::gp0;
    std::vector<u32> pending;
};

/// Plays a dump into the renderer: GP0 words through the packet decoder and Command path, uploads, fills and copies
/// as transfers, GP1 words into the display state, and a present and submit per vsync.
struct GpuDumpPlayer {
    explicit GpuDumpPlayer(Renderer &renderer);
    /// Reads the dump at `path`. @return false with `error` set when it is not a dump
    bool open(const std::string &path, std::string &error);
    enum class Step : u8 { vsync, stopped, end };
    /// Plays up to the next vsync, or up to command stopAfter.
    Step play();
    /// The dump through the stop command, then a vsync: Redux's player ends it with VRAM as the stop left it.
    std::vector<u32> getCut() const;
    /// The words of the last command played.
    std::span<const u32> getLastCommand() const { return lastCommand; }

    Renderer &renderer;
    u64 stopAfter = 0;   ///< stop after this many GP0 commands; 0 plays to the end
    u64 commands = 0;    ///< GP0 commands played, the state restore included
    u64 vsyncs = 0;
    u64 skipped = 0;     ///< GP0 commands the renderer has no use for (NOP codes, VRAM reads) or does not decode
    u64 cutEnd = 0;      ///< after a stop: the file word after the stop command

private:
    void runCommand(std::span<const u32> words);
    void upload(std::span<const u32> words);
    void runGp1(u32 word);
    std::vector<u32> words;
    u64 position = 4;      ///< the next packet header
    u64 packetStart = 0;   ///< the header of the packet being played
    std::vector<u32> fifo;  ///< GP0 words not yet a whole command
    u64 fifoRead = 0;
    std::vector<u32> lastCommand;
};
}
