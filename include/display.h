#pragma once
#include "config.h"
#include "types.h"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <span>

struct SDL_GPUTexture;

namespace smt {
inline constexpr u32 screenWidth = 320;
inline constexpr u32 screenHeight = 240;
/// The safe area overscan_crop keeps, in PS1 pixels: the middle 90% of the 320x240 screen, still 4:3.
inline constexpr u32 safeAreaWidth = 288;
inline constexpr u32 safeAreaHeight = 216;
/// Images drawn between two game frames at most, and images shown per frame at most: a 30 fps game at 240 Hz shows
/// 8 or 9 images per frame, none of them on the frame's own time.
inline constexpr u32 maxInBetweens = 9;

/// The screen's width in PS1 pixels: 320, or 428 (16:9) and 560 (21:9) at 240 lines. Even, so the 4:3 part sits
/// on whole pixels.
inline constexpr u32 getScreenWidth(Widescreen widescreen) {
    return widescreen == Widescreen::wide16x9 ? 428 : widescreen == Widescreen::wide21x9 ? 560 : screenWidth;
}

/// A frame to show: an RGBA8 texture of getScreenWidth() x screenHeight times the internal scale. The renderer keeps
/// its textures until it is destroyed, so a screen stays valid after the renderer moves on.
struct Screen {
    SDL_GPUTexture *texture = nullptr;
    u32 width = 0, height = 0;
    u64 image = 0;  ///< tells images apart that a reused texture held
    bool operator==(const Screen &) const = default;
};

/// When an image between frames is due and where it is between them: 0 the frame, 1 the next.
struct InBetween {
    float position = 0;
    std::chrono::steady_clock::time_point due{};
};

/// A frame set by the renderer and the images drawn between it and the next one.
struct DisplayFrame {
    Screen screen;
    std::array<Screen, maxInBetweens> inBetweens{};
    std::array<InBetween, maxInBetweens> inBetweenTimes{};
    u32 inBetweenCount = 0;
    std::chrono::steady_clock::time_point due{};  ///< when the window shows `screen`
    u64 serial = 0;  ///< frames set so far when it was set
};

/// The frames to show and the images between them. The renderer sets them after the submit that drew them, the
/// window takes them. A frame is due at its vblank on a steady timeline, so frames that the vblanks (paced by the
/// audio device's callbacks) release unevenly are shown evenly. Thread safe.
struct Display {
    using Clock = std::chrono::steady_clock;

    /// The newest frame's place on the timeline and the game's frame time when it is set.
    struct FramePlace {
        Clock::time_point due;
        Clock::duration period, lateness;
    };

    /// Sets the newest frame, due on the timeline of the game's vblanks and not before `now`. With slots, a frame of
    /// kept frame `kept` (finishFrame) is due the delay after its finish instead. A frame set before it and not taken
    /// yet stays when it is due first; of three waiting, the oldest is dropped. `count`: the vblanks when the game
    /// ended the frame's recording, as the game may wait for the next vblank before the frame is set.
    void setScreen(const Screen &next, u32 count, Clock::time_point now, u64 kept = 0);
    void setScreen(const Screen &next, Clock::time_point now = Clock::now(), u64 kept = 0) {
        setScreen(next, vblanks.load(std::memory_order_relaxed), now, kept);
    }
    /// Images between the frame set last and the next one, at the times getInBetweenTimes gave.
    void setInBetweens(std::span<const Screen> images, std::span<const InBetween> times, Clock::time_point now = Clock::now());
    /// Kept frame `kept` has all its draws at vblank `count`: its time is that vblank's place. With slots, images are
    /// drawn between the two newest finished frames and shown the delay after, so both are drawn by then.
    void finishFrame(u64 kept, u32 count);
    /// How long after its finish a frame is shown: the longest a frame or its images took to be set in the last
    /// second or two, plus a margin.
    Clock::duration getDelay();
    /// Forgets the screens set and taken, whose textures went with a lost device; nothing waits to be taken after.
    void dropScreens();
    /// The times of the images to draw between the newest frame and the next one, a frame set at `now` and vblank
    /// count `frameVblanks` when `newFrame`. With the window's slots running, the slots in the frame's time, so each
    /// present shows an image placed at its own time; else evenly apart at getImagesPerFrame. @return how many
    u32 getInBetweenTimes(
        bool newFrame, u32 frameVblanks, Clock::time_point now, std::span<InBetween, maxInBetweens> out);
    /// @return whether a frame or an image due by `now` was set since the last take, the newest in `out`
    bool takeScreen(Screen &out, Clock::time_point now = Clock::now());
    /// When the next frame or image between frames is due; none when nothing is waiting. `steady`: the next present
    /// slot instead, while a frame is shown or waiting.
    std::optional<Clock::time_point> getNextDue(bool steady = false);
    /// Steady presents: whether a present slot came by `now`; takes it and starts the slots. Slots are evenly apart
    /// at the FPS cap or refresh rate; a window late by over half a slot starts them again from `now`.
    bool takeSlot(Clock::time_point now = Clock::now());
    /// Steady presents: the window got the swapchain image for the slot taken last at `now`. After a wait the next
    /// slot is an interval past `now`, so presents never queue up. Over a whole interval after the slot, or waits in
    /// two slots in a row, is a missed slot. Misses close together lengthen the slots (fewer images, each at its own
    /// slot): by a refresh with V-Sync, by a fraction without, so VRR and tearing displays get an even rate just under
    /// what the GPU keeps up with. After a while without misses they shorten again.
    void endSlot(Clock::time_point now = Clock::now());
    /// Whether the window takes present slots.
    bool hasSlots();
    /// The window submitted the present of the slot taken last, and the picture for the next one.
    void endPresent();
    /// Before a renderer submit: waits until the window submitted the present of a slot taken and not presented yet,
    /// or of one due within half a slot, so the submit's GPU work runs after that present instead of holding it back.
    /// @return how long it waited
    Clock::duration waitForPresent(Clock::time_point now = Clock::now());
    /// Without slots, the frame taken last was presented at `now`: below the VRR minimum it is presented again evenly
    /// between its due time and the next frame's (repeats), until a newer frame is taken.
    void startRepeats(Clock::time_point now = Clock::now());
    /// Whether a present of the image shown last again came by `now`; takes it. Never at or near a slot.
    bool takeRepeat(Clock::time_point now = Clock::now());
    /// Presents per image for images `imageInterval` apart: above 1 without V-Sync below the VRR minimum.
    u32 countRepeats(Clock::duration imageInterval) const;
    /// The image the window takes at the next slot when it is a new one: a frame due by then, or an image between
    /// frames due by then and not taken yet.
    bool getNextImage(Screen &out);
    /// Whether `image` is an image between frames the window may still draw: not taken yet, or the last taken.
    bool isWaiting(const Screen &image);
    /// Images shown per game frame without present slots: the most that fit at the FPS cap or refresh rate.
    u32 getImagesPerFrame();
    /// Images shown per vblank at most: the FPS cap or refresh rate's, rounded up.
    u32 getImagesPerVblank() const;
    /// Refreshes (or FPS cap intervals) per present slot: whole with V-Sync.
    double getSlotScale();
    /// When the frame taken last was due.
    Clock::time_point getShownDue();
    /// The serial of the frame taken last: frames set so far when it was set.
    u64 getShownSerial();
    /// Where the image taken last is between its frame and the next: 0 the frame itself.
    float getShownPosition();
    /// The game's time between frames: the vblanks between the last frames.
    Clock::duration getFramePeriod();
    /// The place a frame set at `now` with vblank count `count` gets; the caller holds the mutex.
    FramePlace placeFrame(u32 count, Clock::time_point now) const;
    /// Images per frame of `framePeriod` at the cap or refresh rate; the caller holds the mutex.
    u32 countImagesPerFrame(Clock::duration framePeriod) const;
    /// Time between present slots: the cap or refresh rate's, times the slot scale.
    Clock::duration countSlotInterval() const;
    /// The longest slot scale: a slot per game frame, whole with V-Sync; the caller holds the mutex.
    double countMostSlotScale() const;

    /// The refresh rate of the window's display in Hz, set by the window; 60 until then.
    std::atomic<double> refreshRate{60};
    /// The window's pixel height, set by the window: render.internal_scale auto fits the window it draws into.
    std::atomic<s32> windowPixelHeight{0};
    /// render.widescreen auto resolved for the window's display, set by the window: what the renderer draws.
    std::atomic<Widescreen> widescreen{Widescreen::off};
    /// Images shown per second at most, 0 none; set by the window: display.fps_cap, with V-Sync a whole number of
    /// refreshes apart.
    std::atomic<double> fpsCap{0};
    /// Without V-Sync, the lowest present rate the display shows steadily (its VRR minimum), 0 none; set by the window.
    /// Images at a lower rate are presented again in between.
    std::atomic<double> vrrMinimum{0};
    /// Presents wait for a refresh (FIFO), so slots are whole refreshes; set by the window.
    std::atomic<bool> vsync{true};
    /// V-Sync by mailbox: slots stay on the refresh grid and a late image misses only its own refresh; set by the window.
    std::atomic<bool> mailbox{false};
    /// Called after a frame is set, outside the mutex: wakes the window.
    void (*onSet)(void *context) = nullptr;
    void *onSetContext = nullptr;

    std::mutex mutex;
    DisplayFrame next;    ///< the oldest frame set and not taken
    DisplayFrame queued;  ///< a frame set after `next` while it waited for its time
    DisplayFrame shown;   ///< the frame taken last
    bool hasNext = false;
    bool hasQueued = false;
    u64 serial = 0;  ///< frames set so far
    u64 shownSerial = 0;  ///< serial of the frame taken last
    u32 inBetweensTaken = 0;  ///< of shown.inBetweens, taken or passed
    float shownPosition = 0;  ///< of the image taken last
    bool hasShown = false;  ///< a frame was taken
    bool slotsRunning = false;  ///< the window takes present slots
    Clock::time_point nextSlot{};  ///< the next present slot; the slots are this plus whole slot intervals
    Clock::duration slotInterval{};
    Clock::time_point takenSlot{};  ///< the slot taken last
    Clock::time_point slotTakenAt{};  ///< when the window took it
    Clock::time_point presentedSlot{};  ///< the slot presented last
    std::condition_variable presented;  ///< notified at endPresent
    bool slotWaited = false;  ///< the window waited for the swapchain in the last slot
    bool slotLate = false;  ///< the last slot's image was late by over an eighth of a slot
    Clock::time_point slotEnd{};  ///< when the window got the swapchain image for the last slot
    Clock::duration repeatInterval{};  ///< between presents of the image shown last; zero while it is not repeated
    Clock::time_point nextRepeat{};
    Clock::time_point repeatsEnd{};  ///< repeats stop here: half a repeat before the next slot
    /// Sets the repeats of an image shown at `shownAt` and shown until a new one `imageInterval` later.
    void setRepeats(Clock::time_point shownAt, Clock::duration imageInterval, Clock::time_point now);
    double slotScale = 1;  ///< refreshes (or cap intervals) per slot, above 1 while the GPU cannot draw an image per refresh
    Clock::time_point missStart{}, lastMiss{}, lastStepChange{};  ///< missStart: the first miss of the current run
    bool stepLowered = false;  ///< the last step change shortened the slots
    Clock::duration stepProbeDelay{};  ///< time without misses before the slots shorten; doubles when that fails
    std::atomic<u32> vblanks{0};  ///< the vblank the game's last VSync wait ended at
    u32 screenVblanks = 0;  ///< vblanks when the newest frame was set
    /// How far frames come after their vblank's place on the steady timeline (vblank n at n / vblankRate).
    Clock::duration lateness{};
    Clock::time_point setTime{};  ///< when the newest frame was set
    /// A kept frame and the vblank it finished at.
    struct FinishedFrame {
        u64 kept = 0;
        u32 vblanks = 0;
    };
    std::array<FinishedFrame, 3> finished{};  ///< newest last
    Clock::duration delay{};  ///< from a finished frame's place to when it is shown
    /// Added to a vblank's place for a finished frame's place: the lateness, followed slowly.
    Clock::duration finishBase{};
    bool finishBased = false;
    Clock::time_point baseChanged{};
    /// The longest time from a frame's place to its frame or images being set, this need window and the one before.
    Clock::duration need{}, needBefore{};
    Clock::time_point needWindow{}, delayChanged{};
    /// Kept frame `kept` among the finished frames, if still there; the caller holds the mutex.
    const FinishedFrame *findFinished(u64 kept) const;
    /// A finished frame's place: its vblank's place on the steady timeline plus the base; the caller holds the mutex.
    Clock::time_point placeFinished(const FinishedFrame &frame) const;
    /// Raises the delay to cover a frame or images of finished frame `frame` set at `now`, at once, and lowers it slowly
    /// when less is needed; the caller holds the mutex.
    void updateDelay(const FinishedFrame &frame, Clock::time_point now);
    Clock::duration period = std::chrono::microseconds(33367);
};
}
