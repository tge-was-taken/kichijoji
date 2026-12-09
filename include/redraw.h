#pragma once
// Drawing a frame again outside VRAM: moved between two game frames (frame interpolation) or wider (widescreen).
#include "gte.h"
#include "renderer.h"
#include <bitset>
#include <unordered_map>
#include <unordered_set>

namespace smt {
/// A draw of a kept frame: its GP0 words and the state before them, enough to decode it again moved.
struct KeptDraw {
    DrawState state;
    u32 firstWord = 0, wordCount = 0;  ///< in KeptFrame::words
    std::array<ScreenPoint, 4> points{};  ///< polygon vertices' screen table points
    u8 pointMask = 0;    ///< vertices with a point
    bool is3d = false;   ///< a polygon with a point for every vertex
    bool wide = false;   ///< drawn across the wide target's width, as 3D is
    bool fill = false;   ///< a fill: rect and color instead of words
    bool frameCopy = false;  ///< frame art left in place, drawn only beside the panels below the 3D view
    bool effect = false;     ///< a full height screen effect (fade, flash, tint), widened to the wide view
    bool wideOnly = false;   ///< one of the game's wide only draws, not in a packet; takes its entry's move
    s32 panelShift = 0;  ///< a HUD panel's move to the wide edge, undone when a picture covers the 3D
    VramRect rect;       ///< fill
    u16 color = 0;       ///< fill
    u32 list = 0;        ///< the OT walk of the frame it came from
    u32 slot = 0;        ///< the OT entry it hangs from, in bytes from the walk's start
    u32 order = 0;       ///< its place among the draws of that entry
    u32 code = 0;        ///< GP0 command byte
    s32 x = 0, y = 0;    ///< first vertex, from the frame area's corner
    u32 texture = 0;     ///< the first UV and CLUT word, 0 untextured
    u32 entry = 0;       ///< the first renderer entry of the run of draws it joined, in the submit that runs it
    Blend blend = Blend::opaque;  ///< the recorded draw's blend and passes (Renderer::setTexelPasses)
    bool texelBlend = false;
    s32 moveX = 0, moveY = 0;  ///< 2D: its move since the last frame, used for the images between them
    /// Samples a screen copy (ScreenCopy): its texel at VRAM x, y is the wide copy's at x + copyX, y + copyY, and the
    /// copy holds `copyWide` of the wide picture (target pixels) of kept frame `copyFrame`.
    bool copied = false;
    s32 copyX = 0, copyY = 0;
    VramRect copyWide;
    u64 copyFrame = 0;
};

/// A copy the game made of a wide frame's pixels into VRAM (the dream's haze takes the 3D view's pixels and draws them
/// back over the next frame). The wide copy holds the wide picture's pixels there, widened to its edges where the
/// copy reaches the frame art.
struct ScreenCopy {
    VramRect dest;  ///< in VRAM
    VramRect wide;  ///< in target pixels at 1x, also its place in the wide copy
    s32 toWideX = 0, toWideY = 0;  ///< a VRAM pixel of `dest` plus these is its place in the wide copy
    u64 frame = 0;  ///< the kept frame copied
};

/// A frame drawn into one area of VRAM after a fill of all of it (the game's ClearImage of the back buffer).
struct KeptFrame {
    VramRect area;
    bool clean = false;  ///< every write into the area since the fill is kept
    FrameView view;
    std::vector<KeptDraw> draws;
    std::vector<u32> words;
    u32 lists = 0;
    u64 serial = 0;  ///< 0: none
    u32 paired = 0;  ///< draws given their move against the frame before and drawn again
    bool wide = false;  ///< drawn into a wide target
    u32 frameArt = 0;    ///< the first frame art draw, 0 none
    s32 bottom3d = -1;   ///< the lowest row the 3D draws before the frame art may reach, from the area's top
    bool map2d = false;  ///< the 2D map's wide draws come before the frame art: a picture covers them as it covers 3D
    s32 frameInset = 0;  ///< the frame art's width inside the 4:3 picture
    /// Rows of the 4:3 picture's left and right 3D columns that opaque 2D draws after the 3D cover (a picture over it).
    std::bitset<vramHeight> coveredLeft, coveredRight;
    bool covered = false;  ///< they cover the 3D's rows: the wide sides show black bars, not the 3D beside the picture
};

/// What the alternate targets draw for a kept draw: the vertices of one image and where they go.
struct RedrawSpan {
    u32 entry = 0;            ///< drawn after the renderer entry with this index
    u32 first = 0, count = 0; ///< vertices
    DrawKey key;              ///< key.area in the target's pixels at 1x
    DrawParts parts = 0;
};

/// A redraw target and the spans a submit draws into it.
struct RedrawJob {
    SDL_GPUTexture *target = nullptr;
    s32 originX = 0, originY = 0;  ///< the target's top left in VRAM pixels
    u32 width = 0;                 ///< in PS1 pixels
    std::vector<RedrawSpan> spans;
    u32 next = 0;  ///< the span to draw next
    bool whole = false;  ///< a wide frame drawn from its first draw
    /// Images between frames: the batch of images it belongs to, and the target pixels at 1x where the images of the
    /// batch differ. Outside them a target that holds any image of the batch holds this one.
    u64 batch = 0;
    VramRect moving;
    /// The wide target holding the frame the batch ends at, which holds each image of the batch outside `moving` (also
    /// covering the moved draws' places in that frame); null when a 3D draw moves.
    SDL_GPUTexture *frameTarget = nullptr;
};

/// An image between frames a submit left for the window to draw just before it shows it, so the images' GPU work
/// spreads over the refreshes instead of running in one go after the frame.
struct HeldImage {
    RedrawJob job;
    Screen screen;
    u32 lastEntry = 0;  ///< the job's spans up to this entry of its submit
    bool drawn = false;
    SDL_GPUBuffer *vertexBuffer = nullptr;  ///< its submit's
    u64 submit = 0;                         ///< Renderer::submitCount of its submit
    CellMask sampled;                       ///< the sample copy's cells its draws read
};

/// A HUD panel's packets: its draws, and 2D draws inside them after them (its text), move to the wide picture's edge
/// on the side of the centre the panel was on the frame before (its first draw when new); one across it stays.
struct WidePanel {
    GameAddr start = 0, end = 0;
    bool placed = false;  ///< `shift` is set, from the panel's first draw this frame
    s32 shift = 0;
    VramRect bounds;  ///< of its draws so far, before the shift
};

/// The wide view of the 2D map, the frame art and the HUD panels for one frame, given by the game before the OT walk
/// that draws it.
struct WideMap {
    std::vector<std::pair<GameAddr, GameAddr>> ranges;  ///< draws from packets in [first, second) span the width
    std::vector<std::pair<GameAddr, std::vector<u32>>> draws;  ///< GP0 words only the wide target draws, after the packet
    /// Frame art around the 4:3 picture: draws from packets in these move their vertices left of the centre `hudMargin`
    /// left and the others right, so the pieces sit at the wide picture's edges and the bars between them stretch.
    std::vector<std::pair<GameAddr, GameAddr>> frameRanges;
    std::vector<std::pair<GameAddr, GameAddr>> spreadRanges;  ///< draws from these move out as the frame art's do
    std::vector<WidePanel> panels;
    s32 margin = 0;
    s32 hudMargin = 0;   ///< the frame art's and panels' move: the margin less what the overscan crop hides
    s32 frameInset = 0;  ///< the frame art's width inside the 4:3 picture: 2D draws before it are clipped to inside it
};

/// The kept frames and the images between them. Renderer only.
struct Redraw {
    static constexpr u32 frameCount = 3;
    std::array<KeptFrame, frameCount> frames{};
    u64 serial = 0;  ///< the frame being drawn
    /// The frame before's draws by identity (list, slot, order, code), for the 2D moves.
    std::unordered_map<u64, u32> previousDraws;
    /// The frame before's 2D draws by place (list, slot, code, texture, first vertex): draws that stayed.
    std::unordered_set<u64> previousPlaces;
    /// The frame before's 2D moves by OT entry (list, slot).
    std::unordered_map<u64, std::vector<std::pair<s32, s32>>> previousMoves;
    u64 indexedSerial = 0;
    /// The kept frame each of the two wide targets holds.
    std::array<u64, 2> wideFrames{};
    GameAddr listStart = 0;  ///< the OT walk's first packet
    GameAddr slot = 0;       ///< the last empty packet (an OT entry) passed
    u32 slotOrder = 0;
    WideMap nextMap;  ///< for the next frame
    WideMap map;      ///< for the frame being drawn
    s32 wideMargin = 0;  ///< the wide picture's margin each side of the 4:3 one, 0 without widescreen
    std::vector<std::pair<GameAddr, s32>> panelShifts;  ///< the panels' shifts by start, from their bounds the frame before
    std::vector<ScreenCopy> copies;

    KeptFrame *getFrame(u64 frame) {
        KeptFrame &kept = frames[frame % frameCount];
        return frame && kept.serial == frame ? &kept : nullptr;
    }
    KeptFrame *getCurrent() { return getFrame(serial); }
    /// Begins a frame at a fill of `area`.
    void startFrame(const VramRect &area, u16 color, u32 entry);
    /// A write into VRAM other than a kept draw: when it touches the frame being drawn, that frame cannot be drawn again.
    void spoil(const VramRect &rect);
    /// A copy of `source` to `dest` in VRAM. @return the wide picture's pixels the wide copy takes (target pixels),
    /// empty unless the source is inside the frame being drawn and that frame is wide.
    VramRect addCopy(const VramRect &source, const VramRect &dest);
    /// A write into `rect`: screen copies there are gone.
    void dropCopies(const VramRect &rect);
    /// Marks `draw` (GP0 `words`) as sampling a screen copy when its texels are inside one.
    void findCopy(KeptDraw &draw, std::span<const u32> words) const;
    /// Keeps a draw decoded from `words` with `before` as the state before it; `table` finds its vertices' points.
    void keepDraw(const DrawState &before, std::span<const u32> words, const Command &command, const ScreenTable *table,
        u32 entry);
    /// Moves frame art draw `draw` of `frame` out by `margin`, away from the 4:3 picture's centre.
    /// @return whether all its vertices are on one side of the centre
    bool spreadDraw(KeptFrame &frame, KeptDraw &draw, s32 margin);
    /// Widens a 2D draw across the 4:3 picture (a fade, flash or tint) to the wide picture's width.
    void widenDraw(KeptFrame &frame, KeptDraw &draw);
    /// Adds opaque 2D draw `draw` with `bounds` to the frame's cover of its 3D, black bars at the sides once covered.
    void addCover(KeptFrame &frame, const KeptDraw &draw, const VramRect &bounds);
    /// Moves draw `draw` of `frame` `dx` pixels across.
    void shiftDraw(KeptFrame &frame, KeptDraw &draw, s32 dx);
    /// Moves a draw with bounds `bounds` to the wide picture's edge with its HUD panel; @return whether it moved.
    bool placePanelDraw(KeptFrame &frame, KeptDraw &draw, GameAddr address, const VramRect &bounds);
    /// Keeps the wide view's draws `words` (GP0 commands) after a kept draw with state `before`.
    void keepWideDraws(KeptFrame &frame, const DrawState &before, std::span<const u32> words, u32 entry);
    /// Keeps a fill inside the frame's area.
    void keepFill(const VramRect &rect, u16 color, u32 entry);
    /// Gives frame `kept`'s draws from `from` on their 2D moves against the frame before it.
    void pairDraws(KeptFrame &kept, u32 from);
    /// Appends the vertices of `kept`'s draws [from, end) at `t` between the frame before (0) and it (1), with
    /// `moved` false the draws as they are. `origin`: the target's top left in VRAM pixels; `wide3d`: the 3D draws'
    /// scissor spans the target's width `targetWidth`.
    /// @return the bounds of the moved draws' vertices, at `t` and in the frame, in target pixels at 1x, empty when
    /// none moved. `moves3d` is set when a 3D draw moved (its place in the frame is not in the bounds).
    VramRect buildImage(const KeptFrame &kept, u32 from, float t, bool moved, const ScreenLookup &lookup, s32 originX,
        s32 originY, u32 targetWidth, bool wide3d, std::vector<DrawVertex> &vertices, std::vector<RedrawSpan> &spans,
        bool *moves3d = nullptr);
    /// Appends a draw of `words` to `frame` with its identity and first vertex.
    KeptDraw &addDraw(KeptFrame &frame, const DrawState &before, std::span<const u32> words, u32 entry);
    /// Whether `kept` and the frame before differ in a way the images between show.
    bool hasMotion(const KeptFrame &kept);
};

/// The SXY word an image between frames gives 3D point `point` of view `to`, the camera moved from view `from` to `t`
/// (1 is `to`): RTPS's for that camera. @return false when the camera cut between the views
bool getMovedWord(const FrameView &from, const FrameView &to, float t, const ScreenPoint &point, u32 &word);
}
