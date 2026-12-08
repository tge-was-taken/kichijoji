#include "display.h"
#include "refresh.h"
#include "vblank.h"
#include <algorithm>
#include <cmath>

namespace smt {
namespace {
// Frames further apart are pauses or loads, not the game's frame rate.
constexpr u32 longestFrameVblanks = 4;
// The lateness sinks by the time passed over this (2 ms a second), so one late frame stops delaying the next ones
// and the timeline follows an audio clock a little faster than the host's.
constexpr s64 latenessSink = 500;
// Misses each within the gap of the one before are a run; a run as long as the sustain lengthens the slots. With V-Sync
// a load burst (up to 80 ms of late presents on an RTX 3050) costs only the refreshes it missed; a GPU short of the
// rate for a second gets an even step instead of a mix of one and two refreshes. Without V-Sync two misses within a
// second raise the slots by a fraction. The slots shorten after the shortest probe delay without a miss, a delay that
// doubles up to stepProbeLongest each time a shortening is missed at once.
struct MissPolicy {
    Display::Clock::duration gap, sustain, probeShortest;
};
constexpr MissPolicy wholeMisses{std::chrono::milliseconds(100), std::chrono::seconds(1), std::chrono::milliseconds(500)},
                     freeMisses{std::chrono::seconds(1), {}, std::chrono::seconds(2)};
constexpr Display::Clock::duration probeMissWindow = std::chrono::seconds(2), stepProbeLongest = std::chrono::seconds(32);
constexpr double freeRaise = 1.15, freeStep = 1.02, freeLower = 1 / 1.05, freeMargin = 1.05;
// The delay covers the longest time a frame or its images took to be set after the frame's place in the last one to two
// windows, plus the margin. Longer times are loads and pauses: those frames show at once instead.
constexpr Display::Clock::duration delayMargin = std::chrono::milliseconds(2), needWindowLength = std::chrono::seconds(1);
constexpr u32 longestNeedVblanks = 6;
// A frame this part of a slot after it is shown in it.
constexpr s64 frameSlack = 16;

double getCapOrRefresh(const Display &display) {
    const double cap = display.fpsCap.load(std::memory_order_relaxed);
    return cap > 0 ? cap : display.refreshRate.load(std::memory_order_relaxed);
}

Display::Clock::time_point getVblankPlace(u32 count) {
    return Display::Clock::time_point(
        std::chrono::duration_cast<Display::Clock::duration>(std::chrono::duration<double>(count / vblankRate)));
}
}

Display::FramePlace Display::placeFrame(u32 count, Clock::time_point now) const {
    const u32 interval = count - screenVblanks;
    FramePlace place{{}, period, lateness};
    if (serial && interval >= 1 && interval <= longestFrameVblanks)
        place.period = (period * 3 +
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(interval / vblankRate))) / 4;
    const Clock::time_point at = getVblankPlace(count);
    const Clock::duration late = now - at, sunk = lateness - (now - setTime) / latenessSink;
    // A frame later than the timeline is shown at once and moves it; one over a frame early (vblanks run in a row
    // after a stall) moves it back.
    place.lateness = !serial || late > sunk || sunk - late > place.period ? late : sunk;
    place.due = at + place.lateness;
    return place;
}

const Display::FinishedFrame *Display::findFinished(u64 kept) const {
    const auto found = std::ranges::find(finished, kept, &FinishedFrame::kept);
    return kept && found != finished.end() ? &*found : nullptr;
}

Display::Clock::time_point Display::placeFinished(const FinishedFrame &frame) const {
    return getVblankPlace(frame.vblanks) + finishBase;
}

void Display::updateDelay(const FinishedFrame &frame, Clock::time_point now) {
    // The base follows the lateness (the audio clock's drift) by 2 ms a second at most, so the vblanks' bursts do not
    // move the timeline. The first time, and after a load or pause, it starts again from the lateness.
    const auto longest = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(longestNeedVblanks / vblankRate));
    const Clock::duration slew = (now - baseChanged) / latenessSink;
    baseChanged = now;
    if (!finishBased || now - (getVblankPlace(frame.vblanks) + lateness) > longest ||
        lateness - finishBase > longest || finishBase - lateness > longest) {
        finishBase = lateness;
        finishBased = true;
        need = needBefore = delay = {};
    } else
        finishBase += std::clamp(lateness - finishBase, -slew, slew);
    const Clock::duration taken = now - placeFinished(frame);
    if (taken > longest || taken < Clock::duration{})
        return;
    if (now - needWindow > needWindowLength) {
        needBefore = now - needWindow > needWindowLength * 2 ? Clock::duration{} : need;
        need = {};
        needWindow = now;
    }
    need = std::max(need, taken);
    // Raised at once, so the frames stay drawn before they show; lowered as the lateness sinks, so motion keeps its pace.
    const Clock::duration wanted = std::max(need, needBefore) + delayMargin;
    delay = wanted > delay ? wanted : std::max(wanted, delay - (now - delayChanged) / latenessSink);
    delayChanged = now;
}

void Display::finishFrame(u64 kept, u32 count) {
    std::lock_guard hold(mutex);
    if (finished.back().kept != kept) {
        std::shift_left(finished.begin(), finished.end(), 1);
        finished.back().kept = kept;
    }
    finished.back().vblanks = count;
}

Display::Clock::duration Display::getDelay() {
    std::lock_guard hold(mutex);
    return delay;
}

void Display::setScreen(const Screen &screen, u32 count, Clock::time_point now, u64 kept) {
    {
        std::lock_guard hold(mutex);
        FramePlace place = placeFrame(count, now);
        period = place.period;
        lateness = place.lateness;
        if (const FinishedFrame *frame = slotsRunning ? findFinished(kept) : nullptr) {
            updateDelay(*frame, now);
            place.due = std::max(placeFinished(*frame) + delay, now);
        }
        // A frame not shown yet that is due before this one waits behind it, so a frame held to its time on the timeline
        // is not lost to the next one set early; of two waiting, the older goes.
        if (hasNext && next.due < place.due) {
            if (hasQueued)
                next = queued;
            queued = {};
            queued.screen = screen;
            queued.due = place.due;
            queued.serial = serial + 1;
            hasQueued = true;
        } else {
            next = {};
            next.screen = screen;
            next.due = place.due;
            next.serial = serial + 1;
            hasNext = true;
            hasQueued = false;
        }
        setTime = now;
        screenVblanks = count;
        ++serial;
    }
    if (onSet)
        onSet(onSetContext);
}

void Display::setInBetweens(std::span<const Screen> images, std::span<const InBetween> times, Clock::time_point now) {
    std::lock_guard hold(mutex);
    if (const FinishedFrame &from = finished[finished.size() - 2]; slotsRunning && from.kept && !images.empty())
        updateDelay(from, now);
    DisplayFrame &frame = hasQueued ? queued : hasNext ? next : shown;
    frame.inBetweenCount = static_cast<u32>(std::min({images.size(), times.size(), std::size_t{maxInBetweens}}));
    std::copy_n(images.begin(), frame.inBetweenCount, frame.inBetweens.begin());
    std::copy_n(times.begin(), frame.inBetweenCount, frame.inBetweenTimes.begin());
    if (!hasNext)
        inBetweensTaken = 0;
}

void Display::dropScreens() {
    std::lock_guard hold(mutex);
    for (DisplayFrame *frame : {&next, &queued, &shown}) {
        frame->screen = {};
        frame->inBetweenCount = 0;
    }
    hasNext = hasQueued = false;
    repeatInterval = {};
}

u32 Display::getInBetweenTimes(
    bool newFrame, u32 frameVblanks, Clock::time_point now, std::span<InBetween, maxInBetweens> out) {
    std::lock_guard hold(mutex);
    Clock::time_point start = hasQueued ? queued.due : hasNext ? next.due : shown.due;
    Clock::duration framePeriod = period;
    if (newFrame) {
        const FramePlace place = placeFrame(frameVblanks, now);
        start = place.due;
        framePeriod = place.period;
    }
    // With slots, the images between the two newest finished frames, from the older one's place plus the delay to the
    // newer one's, so their positions follow the frames' own times.
    const FinishedFrame &from = finished[finished.size() - 2], &to = finished.back();
    if (slotsRunning && from.kept && from.kept + 1 == to.kept && to.vblanks > from.vblanks) {
        const Clock::time_point end = placeFinished(to) + delay;
        framePeriod = to.vblanks - from.vblanks <= longestFrameVblanks ? end - (placeFinished(from) + delay) : period;
        start = end - framePeriod;
    }
    const auto getPosition = [&](Clock::duration offset) {
        return static_cast<float>(std::chrono::duration<double>(offset) / std::chrono::duration<double>(framePeriod));
    };
    u32 count = 0;
    if (!slotsRunning || !slotInterval.count()) {
        const u32 images = countImagesPerFrame(framePeriod);
        for (; count + 1 < images; ++count) {
            const Clock::duration offset = framePeriod * (count + 1) / images;
            out[count] = {static_cast<float>(count + 1) / static_cast<float>(images), start + offset};
        }
        return count;
    }
    // The first slot at or after the frame's due; one on the due shows the frame itself.
    Clock::time_point slot = nextSlot - (nextSlot - start) / slotInterval * slotInterval;
    if (slot < start)
        slot += slotInterval;
    if (slot - start < framePeriod / 1000)
        slot += slotInterval;
    const Clock::time_point end = start + framePeriod;
    const u32 slots = slot < end ? static_cast<u32>((end - slot + slotInterval - Clock::duration(1)) / slotInterval) : 0;
    // More slots than images: the images go to slots evenly apart and the slots between repeat the one before.
    for (; count < std::min(slots, maxInBetweens); ++count) {
        const u32 index = slots <= maxInBetweens ? count : (count + 1) * (slots + 1) / (maxInBetweens + 1) - 1;
        const Clock::time_point at = slot + slotInterval * index;
        out[count] = {getPosition(at - start), at};
    }
    return count;
}

bool Display::takeScreen(Screen &out, Clock::time_point now) {
    std::lock_guard hold(mutex);
    bool taken = false;
    // With slots, a frame due a little after the slot too: the images before it were placed with a delay a little
    // shorter, so none may be left for that slot.
    const Clock::time_point frameUntil = slotsRunning ? now + slotInterval / frameSlack : now;
    // The newer of two waiting frames when both are due.
    if (hasQueued && queued.due <= frameUntil) {
        next = queued;
        hasQueued = false;
    }
    if (hasNext && next.due <= frameUntil) {
        shown = next;
        shownSerial = next.serial;
        hasNext = hasQueued;
        if (hasQueued)
            next = queued;
        hasQueued = false;
        inBetweensTaken = 0;
        hasShown = true;
        out = shown.screen;
        shownPosition = 0;
        taken = true;
    }
    // With slots, the image nearest the slot, as a late window moves the slots off the images' times.
    const Clock::time_point until = slotsRunning ? now + slotInterval / 2 : now;
    u32 due = 0;
    for (u32 i = 0; i < shown.inBetweenCount; ++i)
        if (shown.inBetweenTimes[i].due <= until)
            due = i + 1;
    if (due <= inBetweensTaken)
        return taken;
    out = shown.inBetweens[due - 1];
    shownPosition = shown.inBetweenTimes[due - 1].position;
    inBetweensTaken = due;
    return true;
}

std::optional<Display::Clock::time_point> Display::getNextDue(bool steady) {
    std::lock_guard hold(mutex);
    std::optional<Clock::time_point> due;
    if (steady) {
        if (hasShown)
            due = repeatInterval.count() && nextRepeat < repeatsEnd ? std::min(nextSlot, nextRepeat) : nextSlot;
        else if (hasNext)
            due = std::max(nextSlot, next.due);
        return due;
    }
    if (inBetweensTaken < shown.inBetweenCount)
        due = shown.inBetweenTimes[inBetweensTaken].due;
    if (hasNext && (!due || next.due < *due))
        due = next.due;
    if (repeatInterval.count() && (!due || nextRepeat < *due))
        due = nextRepeat;
    return due;
}

bool Display::takeSlot(Clock::time_point now) {
    std::lock_guard hold(mutex);
    slotsRunning = true;
    slotInterval = countSlotInterval();
    if (now < nextSlot || (!hasShown && !(hasNext && next.due <= now)))
        return false;
    // Late by over half a slot: the next slot on the grid (mailbox keeps the refresh phase), or now.
    if (now - nextSlot > slotInterval / 2)
        nextSlot = mailbox.load(std::memory_order_relaxed)
            ? nextSlot + (now - nextSlot + slotInterval / 2) / slotInterval * slotInterval : now;
    takenSlot = nextSlot;
    slotTakenAt = now;
    nextSlot += slotInterval;
    setRepeats(takenSlot, slotInterval, now);
    repeatsEnd = nextSlot - repeatInterval / 2;
    return true;
}

u32 Display::countRepeats(Clock::duration imageInterval) const {
    const double minimum = vrrMinimum.load(std::memory_order_relaxed);
    if (vsync.load(std::memory_order_relaxed) || minimum <= 0 || imageInterval <= Clock::duration{})
        return 1;
    return countPresentRepeats(1 / std::chrono::duration<double>(imageInterval).count(),
        {minimum, refreshRate.load(std::memory_order_relaxed)});
}

// The first repeat at least half a repeat after `now`, so a late present is not followed at once by its repeat.
void Display::setRepeats(Clock::time_point shownAt, Clock::duration imageInterval, Clock::time_point now) {
    const u32 repeats = countRepeats(imageInterval);
    repeatInterval = repeats > 1 ? imageInterval / repeats : Clock::duration{};
    repeatsEnd = Clock::time_point::max();
    if (!repeatInterval.count())
        return;
    nextRepeat = shownAt + repeatInterval;
    if (nextRepeat < now + repeatInterval / 2)
        nextRepeat += ((now + repeatInterval / 2 - nextRepeat) / repeatInterval + 1) * repeatInterval;
}

void Display::startRepeats(Clock::time_point now) {
    std::lock_guard hold(mutex);
    setRepeats(hasShown ? std::min(shown.due, now) : now, period, now);
}

bool Display::takeRepeat(Clock::time_point now) {
    std::lock_guard hold(mutex);
    if (!repeatInterval.count() || now < nextRepeat || nextRepeat >= repeatsEnd)
        return false;
    nextRepeat += ((now - nextRepeat) / repeatInterval + 1) * repeatInterval;
    return true;
}

void Display::endSlot(Clock::time_point now) {
    std::lock_guard hold(mutex);
    const bool whole = vsync.load(std::memory_order_relaxed);
    const MissPolicy &policy = whole ? wholeMisses : freeMisses;
    if (stepProbeDelay < policy.probeShortest)
        stepProbeDelay = policy.probeShortest;
    // A window that waited for a FIFO swapchain follows the display: the next slot an interval after this one's image.
    // A mailbox wait is the GPU's. Waits in a row mean the GPU, not the display's phase, holds the presents back.
    const bool waited = now - slotTakenAt > slotInterval / 4, waitedTwice = waited && slotWaited;
    slotWaited = waited;
    if (waited && !mailbox.load(std::memory_order_relaxed))
        nextSlot = now + slotInterval;
    // Without V-Sync a wait is the GPU's. An image a quarter slot late is a miss, and so are images late in a row: a GPU
    // a little slower than the slots shows each image later than the one before until the slots restart, an even
    // present rate with uneven motion.
    const Clock::duration late = now - takenSlot;
    const bool lateTwice = late > slotInterval / 8 && slotLate;
    slotLate = late > slotInterval / 8;
    const Clock::duration presentTime = now - slotEnd;
    slotEnd = now;
    if (whole ? late > slotInterval || waitedTwice : late > slotInterval / 4 || lateTwice) {
        const bool inRun = now - lastMiss <= policy.gap;
        if (!inRun)
            missStart = now;
        lastMiss = now;
        // A shortening missed at once failed; the step it left was the GPU's.
        const bool probeFailed = stepLowered && inRun && now - lastStepChange < probeMissWindow;
        if (probeFailed || (inRun && now - missStart >= policy.sustain)) {
            if (probeFailed)
                stepProbeDelay = std::min(stepProbeDelay * 2, stepProbeLongest);
            const double most = countMostSlotScale();
            if (slotScale < most) {
                // Without V-Sync, a little over the time the GPU took for the present before when it holds them back; one
                // long present (a load) raises them by freeRaise at most.
                const double kept = presentTime / countSlotInterval() * slotScale * freeMargin;
                const double raised = waitedTwice || lateTwice
                    ? std::clamp(kept, slotScale * freeStep, slotScale * freeRaise) : slotScale * freeRaise;
                slotScale = std::min(most, whole ? std::ceil(slotScale) + 1 : raised);
                stepLowered = false;
                lastStepChange = now;
            }
            // A raise starts a new run.
            lastMiss = now - policy.gap * 2;
        }
    } else if (stepLowered && now - lastStepChange > probeMissWindow) {
        stepLowered = false;
        stepProbeDelay = policy.probeShortest;
    } else if (slotScale > 1 && now - std::max(lastMiss, lastStepChange) > stepProbeDelay) {
        slotScale = std::max(1.0, whole ? std::ceil(slotScale) - 1 : slotScale * freeLower);
        stepLowered = true;
        lastStepChange = now;
    }
    slotInterval = countSlotInterval();
}

bool Display::hasSlots() {
    std::lock_guard hold(mutex);
    return slotsRunning;
}

void Display::endPresent() {
    {
        std::lock_guard hold(mutex);
        presentedSlot = takenSlot;
    }
    presented.notify_all();
}

Display::Clock::duration Display::waitForPresent(Clock::time_point now) {
    std::unique_lock hold(mutex);
    if (!slotsRunning)
        return {};
    const Clock::time_point slot = takenSlot > presentedSlot ? takenSlot : nextSlot;
    if (slot <= presentedSlot || slot - now > slotInterval / 2)
        return {};
    // A window that stops presenting holds the renderer a slot at most.
    presented.wait_until(hold, std::max(slot, now) + slotInterval, [&] { return presentedSlot >= slot; });
    return Clock::now() - now;
}

bool Display::isWaiting(const Screen &image) {
    std::lock_guard hold(mutex);
    // The last one taken too: the window draws it after taking it.
    for (u32 i = inBetweensTaken ? inBetweensTaken - 1 : 0; i < shown.inBetweenCount; ++i)
        if (shown.inBetweens[i] == image)
            return true;
    for (u32 i = 0; hasNext && i < next.inBetweenCount; ++i)
        if (next.inBetweens[i] == image)
            return true;
    for (u32 i = 0; hasQueued && i < queued.inBetweenCount; ++i)
        if (queued.inBetweens[i] == image)
            return true;
    return false;
}

bool Display::getNextImage(Screen &out) {
    std::lock_guard hold(mutex);
    if (!slotsRunning)
        return false;
    // As takeScreen picks at the slot: the newest frame once due, and the image nearest the slot.
    const Clock::time_point frameUntil = nextSlot + slotInterval / frameSlack;
    const bool queuedFrame = hasQueued && queued.due <= frameUntil;
    const bool newFrame = queuedFrame || (hasNext && next.due <= frameUntil);
    const DisplayFrame &frame = queuedFrame ? queued : newFrame ? next : shown;
    u32 due = 0;
    for (u32 i = 0; i < frame.inBetweenCount; ++i)
        if (frame.inBetweenTimes[i].due <= nextSlot + slotInterval / 2)
            due = i + 1;
    if (due > (newFrame ? 0 : inBetweensTaken))
        out = frame.inBetweens[due - 1];
    else if (newFrame)
        out = frame.screen;
    else
        return false;
    return true;
}

u32 Display::getImagesPerFrame() {
    std::lock_guard hold(mutex);
    return countImagesPerFrame(period);
}

u32 Display::getImagesPerVblank() const {
    constexpr double slack = 0.05;
    return static_cast<u32>(std::clamp(std::ceil(getCapOrRefresh(*this) / vblankRate - slack), 1.0,
        static_cast<double>(maxInBetweens)));
}

// A period a little under a whole number of slots (29.97 fps at a 60 cap) still takes that number.
u32 Display::countImagesPerFrame(Clock::duration framePeriod) const {
    constexpr double slack = 0.05;
    const double rate = getCapOrRefresh(*this);
    const double images = std::floor(rate * std::chrono::duration<double>(framePeriod).count() + slack);
    return static_cast<u32>(std::clamp(images, 1.0, static_cast<double>(maxInBetweens)));
}

Display::Clock::duration Display::countSlotInterval() const {
    // A scale left over from V-Sync off rounds up, as FIFO shows an image only at a refresh.
    const double scale = vsync.load(std::memory_order_relaxed) ? std::ceil(slotScale - 1e-6) : slotScale;
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(scale / getCapOrRefresh(*this)));
}

double Display::countMostSlotScale() const {
    const double most = getCapOrRefresh(*this) * std::chrono::duration<double>(period).count();
    return std::max(1.0, vsync.load(std::memory_order_relaxed) ? std::floor(most) : most);
}

double Display::getSlotScale() {
    std::lock_guard hold(mutex);
    return slotScale;
}

Display::Clock::time_point Display::getShownDue() {
    std::lock_guard hold(mutex);
    return shown.due;
}

u64 Display::getShownSerial() {
    std::lock_guard hold(mutex);
    return shownSerial;
}

float Display::getShownPosition() {
    std::lock_guard hold(mutex);
    return shownPosition;
}

Display::Clock::duration Display::getFramePeriod() {
    std::lock_guard hold(mutex);
    return period;
}
}
