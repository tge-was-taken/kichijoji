#pragma once
#include "config.h"
#include "display.h"
#include "gpu.h"
#include "memory.h"
#include "types.h"
#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

struct SDL_GPUBuffer;
struct SDL_GPUGraphicsPipeline;
struct SDL_GPUSampler;
struct SDL_GPUTexture;
struct SDL_GPUTransferBuffer;

namespace smt {
/// VRAM: 1024x512 16-bit pixels (red in bits 0-4, green 5-9, blue 10-14, the mask bit 15).
inline constexpr u32 vramWidth = 1024;
inline constexpr u32 vramHeight = 512;
inline constexpr u32 vramPixels = vramWidth * vramHeight;
/// VRAM in 64x64 tiles, the unit of the stale masks.
inline constexpr u32 tileSize = 64;
inline constexpr u32 tileColumns = vramWidth / tileSize;
inline constexpr u32 tileCount = tileColumns * (vramHeight / tileSize);
using TileMask = std::bitset<tileCount>;

/// A rectangle in VRAM pixels.
struct VramRect {
    s32 x = 0, y = 0, w = 0, h = 0;
    bool operator==(const VramRect &) const = default;
};

/// The draw state the 0xE1-0xE6 commands set.
struct DrawState {
    u32 mode = 0;    ///< 0xE1 bits 0-13: page x and y, semi transparency, depth, dither, draw to display, flips
    u32 window = 0;  ///< 0xE2 bits 0-19: mask x and y, offset x and y, in 8 pixel steps
    s32 left = 0, top = 0, right = vramWidth - 1, bottom = vramHeight - 1;  ///< 0xE3 and 0xE4, inclusive
    s32 offsetX = 0, offsetY = 0;  ///< 0xE5
    bool setMask = false, checkMask = false;  ///< 0xE6
};

/// How a draw combines with VRAM: no blend or one of the four semi transparency modes.
enum class Blend : u8 { opaque, average, add, subtract, addQuarter };
/// Bits of DrawVertex::flags.
namespace vertexFlags {
/// polygon: the shader walks the triangle's edges (DrawVertex::edge*), gouraud: with the color interpolated;
/// subpixel: a polygon at sub-pixel positions (DrawVertex::subX, subY), interpolated instead of walked; filtered: a
/// textured 3D polygon whose texels the shader filters bilinear inside DrawVertex::uvLimits.
inline constexpr u8 textured = 1 << 0, raw = 1 << 1, dither = 1 << 2, polygon = 1 << 3, gouraud = 1 << 4, line = 1 << 5,
                    subpixel = 1 << 6, filtered = 1 << 7;
}

/// The parts of the draw fragment shader a batch's pixels use: the walk of a polygon at whole pixel positions and
/// bilinear filtering. Each combination has its own shader, so a batch without them skips their cost.
using DrawParts = u8;
namespace drawParts {
inline constexpr DrawParts walk = 1 << 0, filter = 1 << 1, count = 4;
}
/// The draw pipelines of one DrawParts: one per Blend, then the mixed one, where only STP texels blend.
namespace drawPipeline {
inline constexpr u32 mixed = static_cast<u32>(Blend::addQuarter) + 1, count = mixed + 1;
}
using DrawPipelines = std::array<SDL_GPUGraphicsPipeline *, drawPipeline::count>;

/// A vertex of the draw shaders: VRAM position, texel position in the page, 8-bit color, the page and CLUT words of
/// its primitive, its blend, mask bit and draw area, and the texture window. Polygon vertices also carry their whole
/// triangle as the PS1 walks it: vertices sorted by y, which side the long edge is on, and the per pixel steps of color
/// and UV along a row.
struct DrawVertex {
    s16 x = 0, y = 0;
    s16 u = 0, v = 0;
    u8 r = 0, g = 0, b = 0, flags = 0;
    u16 clut = 0, page = 0;  ///< page: 0xE1 bits 0-8, the Blend in bits 9-11, the mask bit to set in bit 12
    u32 window = 0;
    std::array<s16, 4> edgeX{};          ///< sorted x, then 1 when the long edge is on the left
    std::array<s16, 4> edgeY{};          ///< sorted y
    std::array<u32, 3> edgeColor{};      ///< sorted r | g << 8 | b << 16 | u << 24
    std::array<u8, 4> edgeV{};           ///< sorted v
    std::array<s32, 5> rowStep{};        ///< r, g, b, u, v per pixel in 16.16
    s16 subX = 0, subY = 0;              ///< subpixel: the position past x and y in 1/256 pixels
    std::array<u8, 4> uvLimits{};        ///< textured polygons: the lowest u and v of the polygon, then the highest
    s16 subU = 0, subV = 0;              ///< subpixel: the UV's fraction past u and v in 1/256 texels
    std::array<s16, 4> area{};           ///< the pixels it may draw: left, top, right, bottom (exclusive), VRAM pixels
};
static_assert(sizeof(DrawVertex) == 92);

/// What a batch draws with besides its vertices.
struct DrawVertex;
/// The shader parts the vertices' pixels use.
DrawParts getDrawParts(std::span<const DrawVertex> vertices);

struct DrawKey {
    Blend blend = Blend::opaque;
    bool texelBlend = false;  ///< only texels with the STP bit blend (a semi transparent textured primitive)
    bool setMask = false;
    bool wideCopy = false;  ///< samples the wide copy of a screen copy (Redraw::copies), not the sample copy
    VramRect area;  ///< the draw area
    bool operator==(const DrawKey &) const = default;
};
/// The blend the pipeline does for `blend`: B + F / 4 blends as B + F, with F quartered by the shader.
Blend getPipelineBlend(Blend blend);
/// Whether the key's draw takes two passes: its texels without the STP bit unblended, then the STP ones blended. The
/// mixed pipeline draws the others in one pass; it cannot subtract, nor set the mask bit of texels without STP.
bool isTwoPass(const DrawKey &key);
/// Whether draws with these keys can be one GPU draw: the same pipeline and passes. Blend, mask bit and draw area are
/// in their vertices (setDrawState).
bool canShareDraw(const DrawKey &a, const DrawKey &b);
/// Puts `rect` in the vertices as their draw area.
void setDrawArea(std::span<DrawVertex> vertices, const VramRect &rect);
/// Puts the key's blend, mask bit and area (moved by `x`, `y`) in the vertices.
void setDrawState(std::span<DrawVertex> vertices, const DrawKey &key, s32 x = 0, s32 y = 0);
/// Whether the rectangles share a pixel.
bool intersects(const VramRect &a, const VramRect &b);
/// Whether the vertices reach past `area`, where the scissor cuts them. A draw's scissor is the union of its
/// primitives' areas, so one that reaches past its own shares a draw only with others of that area.
bool isClipped(std::span<const DrawVertex> vertices, const VramRect &area);
/// The smallest rectangle holding both; an empty one adds nothing.
VramRect getUnion(const VramRect &a, const VramRect &b);

/// A decoded GP0 command: a draw (a triangle list), a fill, a copy or nothing to do (state and NOP).
struct Command {
    enum class Kind : u8 { none, draw, fill, copy };
    Kind kind = Kind::none;
    std::vector<DrawVertex> vertices;
    DrawKey key;
    VramRect bounds;          ///< draw: the pixels it may write
    VramRect page, clut;      ///< draw: the VRAM it samples (w 0: none)
    VramRect rect, source;    ///< fill and copy: the destination; copy: the source
    u16 color = 0;            ///< fill: the 15-bit pixel
    u32 culled = 0;           ///< triangles dropped by the size limit (1023x511)
    u32 points = 0;           ///< polygon vertices
    u32 gtePoints = 0;        ///< polygon vertices found in the screen table
};

struct ScreenTable;
struct ScreenPoint;

/// The GTE's screen table and what decodeCommand does with it. A polygon with a vertex word in the table
/// is 3D: its vertices take their sub-pixel points with `subpixel`, its texels are filtered with `filter`.
struct ScreenLookup {
    const ScreenTable *table = nullptr;
    bool subpixel = false;
    bool filter = false;
    /// Decoding a kept draw again: its polygon vertices' points by vertex, instead of the table's (null: none).
    const std::array<const ScreenPoint *, 4> *points = nullptr;
};

/// Decodes the GP0 command at the start of `words`. State commands update `state`, and so does a textured polygon's
/// page word. @return the words it used, or 0 with a message in `error` when it is unknown or runs past `words`
u32 decodeCommand(DrawState &state, std::span<const u32> words, Command &out, std::string &error,
    const ScreenLookup &screen = {});
/// The tiles a rectangle touches, clipped to VRAM.
TileMask getTiles(const VramRect &rect);
/// Sets out.page and out.clut to the VRAM a textured primitive with this page word (0xE1 bits 0-8) and CLUT word
/// samples.
void setSampledArea(Command &out, u32 page, u32 clut);

/// VRAM in cells 16 pixels wide and 1 high (a 4-bit CLUT), one bit each.
struct CellMask {
    std::array<u64, vramHeight> rows{};
    void set(const VramRect &rect);
    bool any(const VramRect &rect) const;
    bool any() const;
    /// Whether a cell is set in both.
    bool any(const CellMask &other) const;
    /// Whether every cell of `rect` is set.
    bool all(const VramRect &rect) const;
    /// Sets the cells `rect` covers whole.
    void setInside(const VramRect &rect);
    CellMask &operator|=(const CellMask &other);
    /// Clears the cells of `rect` (or of `tiles`) and returns those that were set.
    CellMask take(const VramRect &rect);
    CellMask takeTiles(const TileMask &tiles);
    void reset() { rows = {}; }
};
/// The rectangle clipped to VRAM; w or h 0 when nothing is left.
VramRect clipRect(const VramRect &rect);

/// A VRAM write recorded for the GPU: an upload of pixels or a copy (fills are draws).
struct Transfer {
    enum class Kind : u8 { upload, copy };
    Kind kind = Kind::upload;
    VramRect rect, source;   ///< rect: the destination, clipped to VRAM
    std::vector<u16> pixels; ///< upload: rect.w x rect.h
    /// A copy of a wide frame's pixels: `wideRect` of its wide target, `wideSerial` its kept frame, goes to the wide
    /// copy at the same place. Empty for others.
    VramRect wideRect;
    u64 wideSerial = 0;
};

/// A submit's GPU work as a hash, and the cells of VRAM and of the sample copy it reads and writes.
struct SubmitRecord {
    u64 hash = 0;
    CellMask vramReads, vramWrites, sampleReads, sampleWrites;
    /// Running it again on what it leaves gives the same pixels: it blends only over pixels it filled first, samples
    /// nothing it changes later, and reads no VRAM it writes later.
    bool repeatable = true;
    u64 serial = 0;   ///< set by SubmitHistory::add
    u64 repeats = 0;  ///< the serial of the earlier submit it repeats, 0 none
};

/// The last submits with VRAM work. A submit that repeats an earlier one, with nothing since writing what it reads or
/// writes, would leave VRAM as it is. A game double buffers, so a still picture repeats the submit two before.
struct SubmitHistory {
    static constexpr std::size_t size = 8;
    std::deque<SubmitRecord> records;
    u64 serial = 0;
    /// The serial of the newest submit `submit` repeats, 0 none.
    u64 findRepeat(const SubmitRecord &submit) const;
    /// Adds `submit` as the newest; a skipped one wrote nothing.
    void add(const SubmitRecord &submit, bool skipped);
};

/// The display as PutDispEnv and SetDispMask leave it.
struct DisplayState {
    VramRect rect{0, 0, screenWidth, screenHeight};
    bool rgb24 = false;
    bool enabled = false;
};

struct GpuDumpWriter;
struct Redraw;
struct RedrawJob;
struct HeldImage;

/// The view a frame's 3D was drawn with: the world to camera rotation and translation and the projection distance H.
struct FrameView {
    std::array<float, 9> rotation{};
    std::array<float, 3> translation{};
    float distance = 0;
    float centreX = 0, centreY = 0;  ///< the GTE's screen offset
    bool valid = false;
};

/// The PS1 GPU on SDL GPU. Game thread only, but for requestSettings: the libgpu natives record into the frame's command
/// list, DrawSync hands it to the submit thread, StoreImage and readVram submit it and wait. Every entry point waits
/// for the submit thread first, so it never runs beside recording. At an internal scale N the VRAM target is N x 1024 by N x 512;
/// commands, the CPU copy and every read keep 1x VRAM coordinates and values.
struct Renderer {
    Renderer(Memory &memory, Gpu &gpu, Display &display, const RenderSettings &settings = {});
    ~Renderer();
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    /// Walks the packets from `packet` until the link 0xFFFFFF and records their commands. Aborts on a link outside
    /// game memory or a command it does not decode.
    void drawOTag(GameAddr packet);
    /// Records the commands of one packet without following its link (DrawPrim).
    void drawPacket(GameAddr packet);
    /// Fills a VRAM rectangle with a 24-bit color (red in the low byte), unblended and unclipped (ClearImage).
    void clearImage(const VramRect &rect, u32 color);
    /// Writes 16-bit pixels, rect.w x rect.h, into VRAM (LoadImage).
    void loadImage(const VramRect &rect, std::span<const u16> pixels);
    /// Copies a VRAM rectangle to x, y (MoveImage).
    void moveImage(const VramRect &source, s32 x, s32 y);
    /// Reads a VRAM rectangle into pixels (StoreImage): from the CPU copy when no draw since the last readback
    /// touched it, else from the GPU.
    void storeImage(const VramRect &rect, std::span<u16> pixels);
    /// Sets the display and records a present of it at this point of the frame (PutDispEnv, SetDispMask).
    void setDisplay(const DisplayState &state);
    /// Hands the recorded commands to the submit thread (DrawSync).
    void drawSync();
    /// Waits until the submit thread has run the commands handed to it.
    void waitForSubmitThread();
    /// Draws the image between frames in `screen` if a submit held it (heldImages). Window thread.
    void drawHeldImage(const Screen &screen);
    /// Draws the held image in `only`, or all held images and forgets them when null. The caller holds
    /// gpu.commandMutex.
    void drawHeldImages(SDL_GPUTexture *only);
    /// Copies VRAM on the GPU into the snapshot texture, in order with the recorded commands, and sets `cpuCopy` and
    /// `staleCells` to the CPU copy and the cells where the GPU differs from it. No readback. False without a GPU.
    bool takeVramSnapshot(std::vector<u16> &cpuCopy, CellMask &staleCells);
    /// Puts back what takeVramSnapshot took, on the GPU. False, with VRAM unchanged, when the snapshot texture is gone
    /// (device lost or settings changed since).
    bool restoreVramSnapshot(std::span<const u16> cpuCopy, const CellMask &staleCells);
    /// Reads a VRAM rectangle back from the GPU, submitting first.
    std::vector<u16> readVram(const VramRect &rect);
    /// Records a decoded GP0 command (the OT walk, and the dump player for GP0 words from a dump).
    /// A semi transparent textured draw blends its texels with the STP bit and draws the others opaque, in two passes.
    /// When the shadow holds its CLUT and no entry needs the other pass, it becomes a one pass draw with the same output.
    void setTexelPasses(Command &command) const;
    void recordCommand(const Command &command);
    /// Asks for other render settings, applied at the next DrawSync with VRAM kept at its 1x values. Thread safe.
    void requestSettings(const RenderSettings &next);
    /// PS1 pixels the wide picture adds on each side, 0 without widescreen.
    s32 getWideMargin() const;
    /// How far the frame art and HUD panels move out: the wide margin less what the overscan crop hides, so they stay
    /// in the picture shown.
    s32 getWideHudMargin() const;
    /// The 2D map's wide view for the next frame: draws from packets in [start, start + size) span the wide picture.
    void addWideRange(GameAddr start, u32 size);
    /// The 2D map's wide view for the next frame: GP0 `words` only the wide picture draws, after the packet `anchor`.
    void addWideDraws(GameAddr anchor, std::span<const u32> words);
    /// Frame art for the next frame: draws from packets in [start, start + size) move out to the wide picture's edges.
    /// `inset`: its width inside the 4:3 picture.
    void addWideFrameRange(GameAddr start, u32 size, s32 inset);
    /// Draws from packets in [start, start + size) in the next frame move out to the wide picture's edges.
    void addWideSpreadRange(GameAddr start, u32 size);
    /// A HUD panel's packets in the next frame (WidePanel).
    void addWidePanel(GameAddr start, u32 size);
    /// Reads the last screen presented, RGBA8 at the internal scale, and sets `screen` to it; empty before the first
    /// present.
    std::vector<u32> readScreen(Screen &screen);

    Memory &memory;
    Gpu &gpu;
    Display &display;
    RenderSettings settings;
    DrawState state;
    DisplayState displayState;
    /// The CPU copy of VRAM: transfers write it at once, StoreImage refreshes it from the GPU.
    std::vector<u16> vram;
    /// Tiles where the GPU VRAM differs from the sample copy the shaders read.
    TileMask sampleStale;
    /// The cells where the GPU VRAM differs from the CPU copy.
    CellMask shadowStaleCells;

    u64 drawnLists = 0;
    u64 primitives = 0;
    u64 culled = 0;
    u64 points = 0;           ///< polygon vertices drawn
    u64 gtePoints = 0;        ///< of those, found in the GTE's screen table (3D)
    u64 filteredPrimitives = 0;  ///< polygons drawn with filtered texels
    u64 refreshes = 0;   ///< sample copy refreshes
    u64 readbacks = 0;   ///< VRAM downloads
    u64 presents = 0;
    u64 skippedSubmits = 0;  ///< submits whose VRAM work was skipped as a repeat of an earlier one

    /// The frame's recorded work, run in order by the submit.
    struct Entry {
        enum class Kind : u8 { draw, transfer, refresh, present, snapshotTake, snapshotRestore };
        Kind kind = Kind::draw;
        u32 first = 0, count = 0;  ///< draw: vertices; transfer: index in transfers
        DrawKey key;               ///< draw
        VramRect bounds;           ///< draw: the pixels its primitives may write
        bool clipped = false;      ///< draw: a primitive reaches past its area (isClipped)
        DrawParts parts = 0;       ///< draw
        TileMask tiles;            ///< refresh: the tiles to copy into the sample texture
        DisplayState display;      ///< present
        u64 frame = 0;             ///< present: the kept frame it shows (redraw.h), 0 none
        bool wide = false;         ///< present: shows the kept frame's wide target
    };
    std::vector<Entry> entries;
    /// The sample copy's cells that a refresh or copy entry changes, by entry index in order.
    struct SampleChange {
        u32 entry = 0;
        CellMask cells;
    };
    std::vector<SampleChange> sampleChanges;
    /// VRAM pixels written since the sample copy last took them, in cells (sampleStale's tiles are coarser).
    CellMask sampleStaleCells;
    std::vector<DrawVertex> vertices;
    std::vector<Transfer> transfers;
    /// The first entry of the draws a new primitive may join: those after the last transfer, refresh or present. Kept
    /// draws (redraw.h) take it as their entry, so the redraws of a run share spans.
    u32 runStart = 0;
    /// The vertices in the order recorded, by draw entry. A primitive that joins an earlier entry splits its vertices;
    /// sortVertices puts each entry's together before the submit.
    struct VertexRun {
        u32 entry = 0, first = 0, count = 0;
    };
    std::vector<VertexRun> vertexRuns;
    bool verticesSplit = false;
    /// The submit being recorded; `submitFilled`: the cells it has filled or uploaded whole, `submitReadCells`: the
    /// VRAM it has read (copy sources, displays).
    SubmitRecord submitRecord;
    CellMask submitFilled, submitReadCells;
    SubmitHistory submitHistory;
    /// Each wide target's last whole frame job: its hash and the serial of the submit that drew or kept it.
    std::array<u64, 2> wideHashes{}, wideSerials{};
    /// A submit's work taken from the recording (takeWork), so the render thread can run it while the game records on.
    struct SubmitWork {
        std::vector<Entry> entries;
        std::vector<SampleChange> sampleChanges;
        std::vector<DrawVertex> vertices;
        std::vector<Transfer> transfers;
        std::vector<RedrawJob> jobs;
        u32 inBetweenTotal = 0;  ///< the images between frames, the last jobs
        bool skip = false;       ///< a repeat: only its presents and redraw jobs run
        bool hold = false;       ///< the images between frames are left for the window (HeldImage)
        CellMask sampled;        ///< hold: the sample copy's cells the images read
        Display::Clock::time_point now;
        u32 vblanks = 0;  ///< the display's vblanks when the game ended the recording
    };
    SubmitWork submitWork;

    /// The SDL GPU objects (render_gpu.cpp).
    SDL_GPUTexture *vramTexture = nullptr;    ///< the render target
    SDL_GPUTexture *sampleTexture = nullptr;  ///< the copy the shaders sample
    /// VRAM as takeVramSnapshot left it, the target's size and format; made by the first take, null after the
    /// objects are released.
    SDL_GPUTexture *snapshotTexture = nullptr;
    /// At a scale above 1, the sample copy's top left texture pixel of each VRAM pixel: the 4 and 8-bit texels and
    /// CLUT entries the draw shader reads, at 1x so neighbouring reads share cache lines. Null at 1x.
    SDL_GPUTexture *texelTexture = nullptr;
    /// 1x B5G5R5A1 textures for the scaled or true color target: uploads and fills go through staging, reads through
    /// readback. Null when the target is the 1x B5G5R5A1 VRAM itself.
    SDL_GPUTexture *stagingTexture = nullptr;
    SDL_GPUTexture *readbackTexture = nullptr;
    /// Two in turns by submit, so the images a submit holds keep their vertices through the next one.
    std::array<SDL_GPUBuffer *, 2> vertexBuffers{};
    std::array<u32, 2> vertexCapacities{};
    u32 vertexBufferIndex = 0;  ///< the current submit's
    u64 submitCount = 0;
    SDL_GPUTransferBuffer *uploadBuffer = nullptr;
    u32 uploadCapacity = 0;
    SDL_GPUTransferBuffer *downloadBuffer = nullptr;
    std::array<DrawPipelines, drawParts::count> drawPipelines{};  ///< by DrawParts
    SDL_GPUGraphicsPipeline *displayPipeline = nullptr;
    SDL_GPUGraphicsPipeline *uploadPipeline = nullptr;    ///< staging to the target
    SDL_GPUGraphicsPipeline *readbackPipeline = nullptr;  ///< the target to readback
    SDL_GPUSampler *sampler = nullptr;
    /// Screen textures: makeScreens makes as many as the images per vblank need, getScreen more when they fall short.
    /// Those of another size are released when unused for screenKeepSubmits screen submits.
    struct ScreenTexture {
        SDL_GPUTexture *texture = nullptr;
        u32 width = 0, height = 0;
        u64 submit = 0;  ///< the last screen submit that drew into it
        u64 image = 0;   ///< the last image drawn into it, by screenImages
        bool drawn = false;
    };
    static constexpr u64 screenKeepSubmits = 120;
    std::vector<ScreenTexture> screenTextures;
    /// Fences of the submits the GPU may still run; a slow GPU would otherwise queue them without limit.
    std::deque<SDL_GPUFence *> submitFences;
    static constexpr std::size_t maxQueuedSubmits = 3;
    void waitForSubmit();
    void releaseSubmitFences();
    u64 screenSubmits = 0;  ///< submits that drew screens so far; the current one draws under this number
    u64 screenImages = 0;   ///< screens drawn so far
    /// Frame interpolation and widescreen: the kept frames, the targets they are drawn into again in VRAM's format
    /// (the wide frames by kept frame serial, then the images between two frames), and their vertices.
    std::unique_ptr<Redraw> redraw;
    std::array<SDL_GPUTexture *, 2 + maxInBetweens> redrawTargets{};
    /// The wide frames' pixels the game's screen copies took, at their places in the wide target (Redraw::copies).
    SDL_GPUTexture *wideCopyTexture = nullptr;
    u32 redrawWidth = 0;
    /// Reads the view of the frame's 3D at an OT walk; set by the runtime, null: no 3D view.
    void (*readView)(FrameView &view) = nullptr;
    u64 inBetweensDrawn = 0;
    /// The images between frames the last submit drew, for the screen dumps.
    std::array<Screen, maxInBetweens> inBetweens{};
    std::array<InBetween, maxInBetweens> inBetweenTimes{};
    u32 inBetweenCount = 0;
    /// Images between frames a submit left for the window to draw just before it shows them (redraw.h), drawn by the
    /// submit after the next at the latest, while the sample copy where they sample and their vertices are as their
    /// submit left them. Under gpu.commandMutex.
    std::vector<HeldImage> heldImages;
    u64 inBetweenBatches = 0;  ///< batches of images between frames built so far (RedrawJob::batch)
    u64 heldBatch = 0;  ///< the batch of the held image in redrawTargets[2], 0 none
    Screen shown;  ///< the last screen presented
    bool cleared = false;
    /// The device was replaced: the next submit starts the kept frames again and uploads the CPU copy of VRAM.
    bool restoreVram = false;
    /// Receives the GPU traffic while a GPU dump is written (gpudump.h); null otherwise.
    GpuDumpWriter *dumpWriter = nullptr;
    /// Debug (--dump-primitives): a line per OT walk (`L start`) and per GP0 command (`P list slot packet gte words`),
    /// slot being the last OT entry passed; null otherwise.
    std::FILE *primitiveLog = nullptr;
    GameAddr primitiveSlot = 0;
    /// --gpu-log: a line per submit and window present (writeGpuLog); null otherwise. gpuLogged: the counts at the last.
    std::FILE *gpuLog = nullptr;
    GpuCountValues gpuLogged;

private:
    std::mutex requestMutex;
    /// The submit thread: takes the recording for drawSync (`submitQueued`) and runs taken work (`runQueued`, first),
    /// while the game goes on. The game records again once the recording is taken: the run reads only submitWork.
    std::mutex submitMutex;
    std::condition_variable submitChanged;
    std::atomic<bool> submitQueued = false, runQueued = false;
    bool submitStopping = false;
    /// The display's vblanks at drawSync: the take's frame time, as the game may reach its next VSync first.
    u32 queuedVblanks = 0;
    /// `primitives` at the screen table's last frame: a DrawSync after no draws (a LoadImage's) is not a frame.
    u64 tablePrimitives = 0;
    std::thread submitThread;
    void runSubmitThread();
    void stopSubmitThread();
    void queueSubmitJob(std::atomic<bool> &queued);
    /// Waits for a queued submit, which reads the recording; taken work may go on running.
    void waitForRecording();
    /// takeWork without a download, after locking the device; false when nothing was taken.
    bool takeRecording(u32 vblanks);
    /// The run job: runs submitWork unless the device was lost or replaced since it was taken.
    void runTakenWork();
    std::optional<RenderSettings> requested;

    void recordDraw(const Command &command);
    void copyImage(const VramRect &source, s32 x, s32 y);
    void recordTransfer(Transfer &&transfer);
    /// Adds a draw's vertices to the open batch when they can share it, else to a new draw entry.
    void addDraw(std::span<const DrawVertex> drawn, const DrawKey &key, const VramRect &bounds);
    /// Records a fill as a draw; the CPU copy takes its pixels at once.
    void recordFill(const VramRect &rect, u16 color);
    /// Puts each draw entry's vertices together, in the order they were recorded.
    void sortVertices();
    void writeShadow(const Transfer &transfer);
    /// Records that the entry recorded last changes the sample copy's `cells`.
    void recordSampleChange(const CellMask &cells);
    /// Records that the entry recorded last writes VRAM's `rect`.
    void recordWrite(const VramRect &rect);
    /// Starts the record of the next submit.
    void resetSubmitRecord();
    /// The hash of the recorded entries but presents, their vertices and transfers.
    u64 hashSubmit() const;
    /// The hash of a redraw job's spans and their vertices.
    u64 hashJob(const RedrawJob &job) const;
    /// Runs the command list on the GPU; with `download` also reads all of VRAM back into the CPU copy. Without a device
    /// or after a failed GPU call (a lost device) it drops the list.
    /// A download reads back only `area` (VRAM pixels, at 1x) into the CPU copy.
    void submit(bool download, const VramRect &area = {0, 0, vramWidth, vramHeight});
    VramRect downloadArea;
    /// With the window's slots, submits a present recorded last on its own before the next frame's commands, so the
    /// window's present of it does not wait on them on the GPU.
    void submitPresent();
    /// Locks the device shared; empty after dropping the recorded commands when there is no device or it is lost.
    std::shared_lock<std::shared_mutex> lockDevice();
    /// submit's work on the recording, with deviceMutex held shared: the redraw jobs, the repeat check, and the recorded
    /// commands moved into submitWork. `vblanks`: the display's vblank count when the game ended the recording.
    void takeWork(bool download, u32 vblanks);
    /// Runs submitWork on the GPU, with deviceMutex held shared; with `download` also reads downloadArea back.
    void runWork(bool download);
    /// Drops the recorded commands, counting their presents.
    void dropCommands();
    /// Drops submitWork, counting its presents.
    void dropWork();
    void createObjects();
    /// createObjects ahead of the first submit, unless the device is lost.
    void makeObjects();
    void releaseObjects();
    /// Releases every GPU object before a lost device is replaced (GpuUser::release).
    void releaseDevice();
    /// Starts the kept frames again, for new settings or a new device.
    void resetRedraw();
    /// Applies requestSettings' settings: reads VRAM back, makes the objects for them and uploads VRAM again.
    void applyRequestedSettings();
    /// The next screen texture of the ring at the internal scale and `width` PS1 pixels, made when first used.
    Screen getScreen(u32 width);
    /// Makes the screen textures and redraw targets the current size and display rate use, so a scene starting to
    /// move makes none (one of 2568x1440 took 11 ms on dzn).
    void makeScreens();
    /// Whether no entry after a draw of `images` writes the sample copy's tiles that draw samples, so they can be drawn
    /// after the submit.
    bool canHoldImages(std::span<const RedrawJob> images) const;
    /// The sample copy's cells the textured draws of `job` read; its vertices are this submit's.
    CellMask getSampledCells(const RedrawJob &job) const;
    /// Before a submit: forgets the held images the window no longer shows, and draws the others now unless they can
    /// wait past this submit (from the submit before, and sampling nothing its `sampleChanges` change).
    void drawBrokenHeldImages(bool download, std::span<const SampleChange> sampleChanges);
    /// Whether frames are kept for frame interpolation or widescreen.
    bool keepsFrames() const;
    /// The redraw target `index` at the internal scale and `width`, made when first used.
    SDL_GPUTexture *getRedrawTarget(u32 index, u32 width);
    /// Puts the vertices, then each fill and upload's pixels, in the upload buffer. @return each transfer's offset
    std::vector<u32> stageUploads(std::span<const DrawVertex> vertices, std::span<const Transfer> transfers);
    /// The redraw jobs of the kept frames' draws since the last submit; their vertices go after the frame's. The
    /// images between frames are placed for a frame set at `now` when `newFrame`, and left out when `still`.
    void addRedrawJobs(std::vector<RedrawJob> &jobs, u32 &inBetweenCount, bool newFrame, u32 vblanks,
        Display::Clock::time_point now, bool still);
};

/// Writes all of VRAM to `path` (1024x512 little-endian 16-bit pixels, as Redux's dumps); aborts when it cannot.
void writeVram(Renderer &renderer, const std::string &path);
/// Writes the last screen presented to `path` as a PNG at the internal scale; nothing before the first present.
void writeScreen(Renderer &renderer, const std::string &path);
/// Writes the images between frames the last submit drew to `prefix`-1.png, -2.png and on.
void writeInBetweens(Renderer &renderer, const std::string &prefix);
}
