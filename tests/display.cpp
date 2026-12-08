#include "display.h"
#include "vblank.h"
#include <chrono>
#include <atomic>
#include <cmath>
#include <doctest.h>
#include <thread>
#include <vector>

using namespace smt;
using namespace std::chrono_literals;

namespace {
using Clock = Display::Clock;

Clock::time_point getVblankTime(u32 count) {
    return Clock::time_point(
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(count / vblankRate)));
}

// Shows a frame due at `start`, two vblanks after the last.
void showFrame(Display &display, Clock::time_point start, u32 width) {
    display.vblanks += 2;
    display.setScreen({nullptr, width, 1}, start);
    Screen screen;
    REQUIRE(display.takeScreen(screen, start));
}

struct Present {
    Clock::time_point time;
    float position;
    bool image;  ///< a new image, not a repeat
};

// Runs the game on time, a frame every `frameVblanks` (30 fps by default), and the window at each slot, with the images
// between frames placed at the slots.
std::vector<Present> runSlots(Display &display, u32 frames, u32 frameVblanks = 2) {
    std::vector<Present> presents;
    std::optional<Clock::time_point> due;
    for (u32 frame = 1; frame <= frames; ++frame) {
        display.vblanks = frame * frameVblanks;
        const Clock::time_point set = getVblankTime(frame * frameVblanks);
        std::array<InBetween, maxInBetweens> times;
        const u32 count = display.getInBetweenTimes(true, display.vblanks, set, times);
        std::vector<Screen> images(count, Screen{nullptr, 2, 1});
        display.setScreen({nullptr, 1, 1}, set);
        display.setInBetweens(images, std::span(times.data(), count));
        const Clock::time_point end = getVblankTime((frame + 1) * frameVblanks);
        while ((due = display.getNextDue(true)) && *due < end) {
            if (!display.takeSlot(*due))
                break;
            Screen screen;
            const bool image = display.takeScreen(screen, *due);
            presents.push_back({*due, display.getShownPosition(), image});
        }
    }
    return presents;
}
}

TEST_CASE("images per frame without slots: the most that fit at the cap or refresh rate") {
    Display display;
    display.refreshRate = 144;
    CHECK(display.getImagesPerFrame() == 4);
    display.refreshRate = 60;
    CHECK(display.getImagesPerFrame() == 2);
    display.fpsCap = 90;
    CHECK(display.getImagesPerFrame() == 3);
    display.fpsCap = 30;
    CHECK(display.getImagesPerFrame() == 1);
    display.fpsCap = 360;
    CHECK(display.getImagesPerFrame() == maxInBetweens);
}

TEST_CASE("images per vblank: the cap or refresh rate's, rounded up") {
    Display display;
    CHECK(display.getImagesPerVblank() == 1);
    display.refreshRate = 144;
    CHECK(display.getImagesPerVblank() == 3);
    display.refreshRate = 120;
    CHECK(display.getImagesPerVblank() == 2);
    display.fpsCap = 1000;
    CHECK(display.getImagesPerVblank() == maxInBetweens);
}

TEST_CASE("slots come at the refresh rate and a late window starts them again") {
    Display display;
    display.refreshRate = 144;
    const Clock::time_point start = getVblankTime(2);
    showFrame(display, start, 1);
    CHECK_FALSE(display.getNextDue());
    REQUIRE(display.takeSlot(start));
    const Clock::duration slot = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    REQUIRE(display.getNextDue(true));
    CHECK(*display.getNextDue(true) == start + slot);
    CHECK_FALSE(display.takeSlot(start + slot - 1us));
    CHECK(display.takeSlot(start + slot));
    CHECK_FALSE(display.takeSlot(start + slot));
    CHECK(display.takeSlot(start + slot * 4));
    CHECK(*display.getNextDue(true) == start + slot * 5);
}

TEST_CASE("a renderer submit just before a present waits for the window to submit it") {
    Display display;
    display.refreshRate = 144;
    const Clock::time_point start = Clock::now();
    showFrame(display, start, 1);
    REQUIRE(display.takeSlot(start));
    std::thread window([&] {
        std::this_thread::sleep_for(2ms);
        display.endPresent();
    });
    CHECK(display.waitForPresent(start) >= 2ms);
    window.join();
    // The next slot is over half a slot away.
    CHECK(display.waitForPresent(start) == Clock::duration{});
}

TEST_CASE("each slot shows an image placed at its own time, at the refresh rate or FPS cap") {
    struct Rates {
        double refresh;
        u32 cap;
    };
    for (const Rates rates :
        {Rates{60, 0}, Rates{144, 0}, Rates{165, 0}, Rates{240, 0}, Rates{240, 90}, Rates{240, 144}}) {
        CAPTURE(rates.refresh);
        CAPTURE(rates.cap);
        const double rate = rates.cap ? rates.cap : rates.refresh;
        Display display;
        display.refreshRate = rates.refresh;
        display.fpsCap = rates.cap;
        const std::vector<Present> presents = runSlots(display, 60);
        REQUIRE(presents.size() > 10);
        const double period = 2 / vblankRate, step = 1 / rate;
        // From the second frame on, a slot after the first: every present a new image, evenly apart.
        u32 images = 0, counted = 0;
        for (std::size_t i = 1; i < presents.size(); ++i) {
            if (presents[i - 1].time < getVblankTime(4))
                continue;
            ++counted;
            images += presents[i].image;
            const double interval = std::chrono::duration<double>(presents[i].time - presents[i - 1].time).count();
            CHECK(interval == doctest::Approx(1 / rate).epsilon(0.001));
            // The position moves by the slot's share of the frame, wrapping at each frame.
            double moved = presents[i].position - presents[i - 1].position;
            if (moved < 0)
                moved += 1;
            CHECK(moved == doctest::Approx(step / period).epsilon(0.02));
        }
        CHECK(images == counted);
        const double seconds = std::chrono::duration<double>(presents.back().time - presents.front().time).count();
        CHECK(static_cast<double>(presents.size() - 1) / seconds == doctest::Approx(rate).epsilon(0.001));
    }
}

TEST_CASE("a frame with more slots than images still presents at the refresh rate, its images spread evenly") {
    for (const double refresh : {144.0, 240.0}) {
        CAPTURE(refresh);
        Display display;
        display.refreshRate = refresh;
        // 15 fps: 9.6 slots a frame at 144 Hz, 16 at 240 Hz, for at most maxInBetweens images after the frame.
        const std::vector<Present> presents = runSlots(display, 30, 4);
        REQUIRE(presents.size() > 10);
        u32 repeatsInRow = 0, mostRepeatsInRow = 0;
        for (std::size_t i = 1; i < presents.size(); ++i) {
            // After the frame period settles at 4 vblanks.
            if (presents[i - 1].time < getVblankTime(60))
                continue;
            const double interval = std::chrono::duration<double>(presents[i].time - presents[i - 1].time).count();
            CHECK(interval == doctest::Approx(1 / refresh).epsilon(0.001));
            repeatsInRow = presents[i].image ? 0 : repeatsInRow + 1;
            mostRepeatsInRow = std::max(mostRepeatsInRow, repeatsInRow);
        }
        CHECK(mostRepeatsInRow == 1);
    }
}

TEST_CASE("without slots, images between frames are due evenly in the frame") {
    Display display;
    display.refreshRate = 90;
    const Clock::time_point start = getVblankTime(2);
    showFrame(display, start, 1);
    std::array<InBetween, maxInBetweens> times;
    REQUIRE(display.getInBetweenTimes(false, display.vblanks, start, times) == 2);
    const Clock::duration period = display.getFramePeriod();
    CHECK(times[0].position == doctest::Approx(1 / 3.0));
    CHECK(times[1].due == start + period * 2 / 3);
    const Screen images[] = {{nullptr, 2, 1}, {nullptr, 3, 1}};
    display.setInBetweens(images, std::span(times.data(), 2));
    CHECK(*display.getNextDue() == start + period / 3);
    Screen screen;
    REQUIRE(display.takeScreen(screen, start + period / 3));
    CHECK(screen.width == 2);
    REQUIRE(display.takeScreen(screen, start + period * 2 / 3));
    CHECK(screen.width == 3);
    CHECK_FALSE(display.getNextDue());
}

namespace {
// The window loop against a GPU that takes `gpu` per present, with one frame in flight: the game sets a 30 fps frame
// every two vblanks, the window takes each slot and waits for the GPU to finish the present before.
struct GpuRun {
    Display &display;
    Clock::duration refresh;
    Clock::time_point now = getVblankTime(2), gpuDone = getVblankTime(2);
    u32 frame = 1, presents = 0, misses = 0;
    std::vector<Clock::duration> intervals;

    GpuRun(Display &display, Clock::duration refresh) : display(display), refresh(refresh) {}

    // `frameGpu` more for the present after a new frame: the frame's own draws.
    void run(Clock::duration gpu, Clock::duration length, Clock::duration frameGpu = {}) {
        bool newFrame = false;
        presents = misses = 0;
        intervals.clear();
        Clock::time_point last{};
        const Clock::time_point end = now + length;
        while (now < end) {
            if (now >= getVblankTime(frame * 2 + 2)) {
                ++frame;
                display.vblanks = frame * 2;
                display.setScreen({nullptr, 1, 1}, now);
                newFrame = true;
            }
            const std::optional<Clock::time_point> due = display.getNextDue(true);
            now = due ? std::max(now, *due) : now + refresh;
            if (!display.takeSlot(now))
                continue;
            const Clock::time_point slot = display.takenSlot;
            now = std::max(now, gpuDone);
            display.endSlot(now);
            misses += now - slot > display.slotInterval;
            Screen screen;
            display.takeScreen(screen, now);
            gpuDone = now + gpu + (newFrame ? frameGpu : Clock::duration{});
            newFrame = false;
            if (last != Clock::time_point{})
                intervals.push_back(now - last);
            last = now;
            ++presents;
        }
    }
};
}

TEST_CASE("a GPU that cannot draw an image per refresh gets longer slots, and shorter ones once it can") {
    Display display;
    display.refreshRate = 144;
    const Clock::duration refresh =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    GpuRun gpu{display, refresh};
    gpu.run(refresh / 2, std::chrono::seconds(2));
    CHECK(display.getSlotScale() == 1);
    CHECK(gpu.presents == doctest::Approx(288).epsilon(0.02));
    gpu.run(refresh * 3 / 2, std::chrono::seconds(2));
    CHECK(display.getSlotScale() == 2);
    gpu.run(refresh * 3 / 2, std::chrono::seconds(2));
    CHECK(display.getSlotScale() == 2);
    // A few more presents from the failed probes, each a slot or two.
    CHECK(gpu.presents == doctest::Approx(144).epsilon(0.03));
    CHECK(gpu.misses == 0);
    // The slots shorten after a few seconds without misses (the failed probes above made the delay longer).
    gpu.run(refresh / 2, std::chrono::seconds(6));
    CHECK(display.getSlotScale() == 1);
}

TEST_CASE("with V-Sync a load burst costs its own late presents, not seconds at a longer step") {
    Display display;
    display.refreshRate = 144;
    const Clock::duration refresh =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    GpuRun gpu{display, refresh};
    gpu.run(refresh / 2, std::chrono::seconds(1));
    // 80 ms of presents at 1.6 refreshes, as a scene load on an RTX 3050 at scale 6.
    gpu.run(refresh * 8 / 5, std::chrono::milliseconds(80));
    CHECK(gpu.presents < 9);
    CHECK(display.getSlotScale() == 1);
    gpu.run(refresh / 2, std::chrono::seconds(2));
    CHECK(display.getSlotScale() == 1);
    CHECK(gpu.presents == doctest::Approx(288).epsilon(0.01));
}

TEST_CASE("with V-Sync a second of misses lengthens the slots, and they come back half a second after the GPU keeps up") {
    for (const bool mailbox : {false, true}) {
        CAPTURE(mailbox);
        Display display;
        display.refreshRate = 144;
        display.mailbox = mailbox;
        const Clock::duration refresh =
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
        GpuRun gpu{display, refresh};
        gpu.run(refresh / 2, std::chrono::seconds(1));
        gpu.run(refresh * 3 / 2, std::chrono::milliseconds(900));
        CHECK(display.getSlotScale() == 1);
        gpu.run(refresh * 3 / 2, std::chrono::milliseconds(200));
        CHECK(display.getSlotScale() == 2);
        // Raised about a second after the first miss; shortened half a second later.
        gpu.run(refresh / 2, std::chrono::milliseconds(300));
        CHECK(display.getSlotScale() == 2);
        gpu.run(refresh / 2, std::chrono::milliseconds(300));
        CHECK(display.getSlotScale() == 1);
    }
}

TEST_CASE("with mailbox a late image misses only its own refresh and the slots stay on the refresh grid") {
    Display display;
    display.refreshRate = 144;
    display.mailbox = true;
    const Clock::duration refresh =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    GpuRun gpu{display, refresh};
    gpu.run(refresh / 2, std::chrono::seconds(1));
    const Clock::time_point grid = display.takenSlot;
    const auto onGrid = [&] {
        const auto offset = (display.takenSlot - grid) % display.slotInterval;
        return offset == Clock::duration{} || display.slotInterval - offset < std::chrono::microseconds(1);
    };
    // One present of 2.5 refreshes: two refreshes missed, then every refresh again.
    gpu.run(refresh * 5 / 2, refresh / 2);
    gpu.run(refresh / 2, std::chrono::seconds(1));
    CHECK(onGrid());
    CHECK(display.getSlotScale() == 1);
    CHECK(gpu.presents == doctest::Approx(144).epsilon(0.01));
    // An 80 ms burst at 1.6 refreshes: about 5 refreshes missed, no change of step.
    gpu.run(refresh * 8 / 5, std::chrono::milliseconds(80));
    gpu.run(refresh / 2, std::chrono::seconds(1));
    CHECK(onGrid());
    CHECK(display.getSlotScale() == 1);
    // The first present after the burst was late on its slot; the rest are a refresh apart.
    for (std::size_t i = 2; i < gpu.intervals.size(); ++i)
        CHECK(gpu.intervals[i].count() == doctest::Approx(refresh.count()).epsilon(0.01));
}

TEST_CASE("with V-Sync a GPU that stays slow gets probes further apart, each costing a slot or two") {
    Display display;
    display.refreshRate = 144;
    const Clock::duration refresh =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    GpuRun gpu{display, refresh};
    gpu.run(refresh * 3 / 2, std::chrono::seconds(2));
    gpu.run(refresh * 3 / 2, std::chrono::seconds(60));
    MESSAGE("presents ", gpu.presents, " misses ", gpu.misses);
    CHECK(display.getSlotScale() == 2);
    // Probes at 32 s at most apart once settled; each adds a present or two.
    CHECK(gpu.presents == doctest::Approx(72 * 60).epsilon(0.002));
}

TEST_CASE("without V-Sync a GPU short of the refresh rate gets evenly apart slots just over its time, not whole refreshes") {
    for (const double cost : {1.1, 1.4, 1.9}) {
        CAPTURE(cost);
        Display display;
        display.refreshRate = 144;
        display.vsync = false;
        const Clock::duration refresh =
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
        GpuRun gpu{display, refresh};
        const auto gpuTime = std::chrono::duration_cast<Clock::duration>(refresh * cost);
        gpu.run(gpuTime, std::chrono::seconds(4));
        // Settled: then 20 seconds with the slots probed shorter now and then.
        gpu.run(gpuTime, std::chrono::seconds(20));
        const double rate = gpu.presents / 20.0;
        MESSAGE(rate, " of ", 144 / cost, " scale ", display.getSlotScale(), " misses ", gpu.misses);
        CHECK(rate > 144 / cost * 0.85);
        CHECK(rate <= 144 / cost * 1.001);
        CHECK(display.getSlotScale() < cost * 1.25);
        // Presents evenly apart: nearly all at the slot interval, few misses from the probes.
        CHECK(gpu.misses < gpu.presents / 50);
        u32 even = 0;
        for (std::size_t i = 1; i < gpu.intervals.size(); ++i)
            even += std::chrono::abs(gpu.intervals[i] - gpu.intervals[i - 1]) < refresh / 50;
        CHECK(even > gpu.intervals.size() * 95 / 100);
    }
}

TEST_CASE("without V-Sync the slots shorten back to the refresh rate once the GPU keeps up") {
    Display display;
    display.refreshRate = 144;
    display.vsync = false;
    const Clock::duration refresh =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    GpuRun gpu{display, refresh};
    gpu.run(refresh * 2, std::chrono::seconds(4));
    CHECK(display.getSlotScale() > 1.8);
    gpu.run(refresh / 2, std::chrono::seconds(40));
    CHECK(display.getSlotScale() == 1);
    gpu.run(refresh / 2, std::chrono::seconds(2));
    CHECK(gpu.presents == doctest::Approx(288).epsilon(0.02));
}

TEST_CASE("slot interval: cap or refresh rate times the scale, whole refreshes with V-Sync, a frame at most") {
    Display display;
    display.refreshRate = 144;
    const auto getMs = [&] { return std::chrono::duration<double, std::milli>(display.countSlotInterval()).count(); };
    CHECK(getMs() == doctest::Approx(1000 / 144.0));
    display.slotScale = 1.3;
    CHECK(getMs() == doctest::Approx(2000 / 144.0));
    display.vsync = false;
    CHECK(getMs() == doctest::Approx(1300 / 144.0));
    display.fpsCap = 30;
    display.slotScale = 1;
    CHECK(getMs() == doctest::Approx(1000 / 30.0));
    // A 30 fps game at a cap of 30 gets no longer slots: one present per frame at most.
    display.period = std::chrono::microseconds(33367);
    CHECK(display.countMostSlotScale() == doctest::Approx(1.001).epsilon(0.001));
    display.vsync = true;
    CHECK(display.countMostSlotScale() == 1);
    display.fpsCap = 0;
    CHECK(display.countMostSlotScale() == 4);
    display.vsync = false;
    CHECK(display.countMostSlotScale() == doctest::Approx(4.805).epsilon(0.001));
}

TEST_CASE("with an FPS cap of 30 and V-Sync off a 30 fps game shows every frame") {
    Display display;
    display.refreshRate = 144;
    display.fpsCap = 30;
    display.vsync = false;
    const std::vector<Present> presents = runSlots(display, 120);
    u32 images = 0;
    for (std::size_t i = 1; i < presents.size(); ++i) {
        const double interval = std::chrono::duration<double>(presents[i].time - presents[i - 1].time).count();
        CHECK(interval == doctest::Approx(1 / 30.0).epsilon(0.001));
        images += presents[i].image;
    }
    CHECK(images >= presents.size() - 2);
    CHECK(display.getSlotScale() == 1);
}

TEST_CASE("the window knows the next slot's image before the slot, so it can draw it ahead") {
    Display display;
    display.refreshRate = 144;
    u32 checked = 0, unknown = 0;
    for (u32 frame = 1; frame <= 30; ++frame) {
        display.vblanks = frame * 2;
        const Clock::time_point set = getVblankTime(frame * 2);
        std::array<InBetween, maxInBetweens> times;
        const u32 count = display.getInBetweenTimes(true, display.vblanks, set, times);
        std::vector<Screen> images;
        for (u32 i = 0; i < count; ++i)
            images.push_back({nullptr, 10 + i, frame});
        display.setScreen({nullptr, 1, frame}, set);
        display.setInBetweens(images, std::span(times.data(), count));
        const Clock::time_point end = getVblankTime(frame * 2 + 2);
        std::optional<Clock::time_point> due;
        while ((due = display.getNextDue(true)) && *due < end) {
            Screen ahead;
            const bool known = display.getNextImage(ahead);
            if (!display.takeSlot(*due))
                break;
            Screen screen;
            const bool image = display.takeScreen(screen, *due);
            if (known) {
                CHECK(image);
                CHECK(screen == ahead);
                ++checked;
            } else if (image)
                ++unknown;
        }
    }
    // Frames and the images between them; only the first slot comes before the slots run.
    CHECK(checked > 120);
    CHECK(unknown <= 1);
}

TEST_CASE("without V-Sync a frame's own GPU work costs a little of the rate, not half of it") {
    Display display;
    display.refreshRate = 144;
    display.vsync = false;
    const Clock::duration refresh =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / 144.0));
    GpuRun gpu{display, refresh};
    // Images take 0.8 of a refresh and the present after each 30 fps frame 0.5 more.
    gpu.run(refresh * 4 / 5, std::chrono::seconds(4), refresh / 2);
    gpu.run(refresh * 4 / 5, std::chrono::seconds(20), refresh / 2);
    MESSAGE(" presents/s ", gpu.presents / 20.0, " scale ", display.getSlotScale());
    CHECK(gpu.presents / 20.0 > 100);
}

TEST_CASE("a frame held to its time is shown, not dropped, when the next one is set before the window takes it") {
    Display display;
    display.refreshRate = 144;
    Screen screen;
    // A late frame moves the timeline 30 ms behind the vblanks.
    display.vblanks = 2;
    display.setScreen({nullptr, 1, 1}, getVblankTime(2) + 30ms);
    REQUIRE(display.takeScreen(screen, getVblankTime(2) + 30ms));
    // The next frames come on time, so each waits about 30 ms for its due.
    display.vblanks = 4;
    display.setScreen({nullptr, 2, 1}, getVblankTime(4));
    display.vblanks = 6;
    display.setScreen({nullptr, 3, 1}, getVblankTime(6) - 1ms);
    REQUIRE(display.getNextDue());
    CHECK(*display.getNextDue() > getVblankTime(4) + 25ms);
    REQUIRE(display.takeScreen(screen, getVblankTime(4) + 33ms));
    CHECK(screen.width == 2);
    CHECK(display.getShownSerial() == 2);
    CHECK_FALSE(display.takeScreen(screen, getVblankTime(4) + 34ms));
    REQUIRE(display.takeScreen(screen, getVblankTime(6) + 33ms));
    CHECK(screen.width == 3);
    CHECK(display.getShownSerial() == 3);
    // Of three waiting, the oldest goes.
    display.vblanks = 8;
    display.setScreen({nullptr, 4, 1}, getVblankTime(8));
    display.vblanks = 10;
    display.setScreen({nullptr, 5, 1}, getVblankTime(10) - 1ms);
    display.vblanks = 12;
    display.setScreen({nullptr, 6, 1}, getVblankTime(12) - 2ms);
    REQUIRE(display.takeScreen(screen, getVblankTime(10) + 31ms));
    CHECK(screen.width == 5);
}

namespace {
struct Motion {
    double worst = 0;  ///< the largest residual, in frames
    u32 presents = 0;
    double delayMs = 0;
};

// The game at 144 Hz with slots: frame k's present is set `setLate` after its vblank (vblanks paced unevenly), then
// frame k + 1 finishes 3 ms later and its images are set 1 ms after. Each present shows frame (serial) plus position;
// at constant speed per frame that must be the frames' finish places plus the delay, joined by straight lines.
Motion measureMotion(std::span<const u32> frameVblanks, Clock::duration (*setLate)(u32 frame)) {
    Display display;
    display.refreshRate = 144;
    display.vsync = true;
    std::vector<u32> finishes{0};
    for (u32 frame = 0; frame < 120; ++frame)
        finishes.push_back(finishes.back() + frameVblanks[frame % frameVblanks.size()]);
    Motion motion;
    std::optional<Clock::time_point> due;
    for (u32 frame = 1; frame + 1 < finishes.size(); ++frame) {
        // Frame `frame` shows from vblank finishes[frame], when frame + 1 finishes.
        display.vblanks = finishes[frame];
        const Clock::time_point set = getVblankTime(finishes[frame]) + setLate(frame);
        display.takeSlot(set);
        display.setScreen({nullptr, 1, frame}, set, frame);
        display.finishFrame(frame + 1, display.vblanks);
        std::array<InBetween, maxInBetweens> times;
        const u32 count = display.getInBetweenTimes(false, display.vblanks, set + 3ms, times);
        std::vector<Screen> images(count, Screen{nullptr, 2, frame});
        display.setInBetweens(images, std::span(times.data(), count), set + 4ms);
        const Clock::time_point end = getVblankTime(finishes[frame + 1]) + setLate(frame + 1);
        while ((due = display.getNextDue(true)) && *due < end) {
            if (!display.takeSlot(*due))
                break;
            Screen screen;
            display.takeScreen(screen, *due);
            const double content = static_cast<double>(display.getShownSerial()) + display.getShownPosition();
            // Frame k (serial k) finishes at vblank finishes[k - 1] and shows the delay after its place.
            const double shown = std::chrono::duration<double>(*due - getVblankTime(0) - display.getDelay() - display.finishBase).count() *
                vblankRate;
            u32 k = 1;
            while (k + 1 < finishes.size() && finishes[k] <= shown)
                ++k;
            const double expected = k + (shown - finishes[k - 1]) / (finishes[k] - finishes[k - 1]);
            if (frame > 30) {
                motion.worst = std::max(motion.worst, std::abs(content - expected));
                ++motion.presents;
            }
            display.endSlot(*due);
        }
    }
    motion.delayMs = std::chrono::duration<double, std::milli>(display.getDelay()).count();
    return motion;
}

Clock::duration setEven(u32) {
    return 1ms;
}

// Audio-paced vblanks: frames come up to 5 ms after their vblank's place.
Clock::duration setJittered(u32 frame) {
    return std::chrono::microseconds(1000 + frame * 7919 % 5000);
}
}

TEST_CASE("with slots, motion at constant speed is a straight line against present time") {
    SUBCASE("world map scroll: 30 fps, frames set unevenly") {
        const u32 vblanks[] = {2};
        const Motion motion = measureMotion(vblanks, setJittered);
        MESSAGE("worst ", motion.worst, " frames of ", motion.presents, " presents, delay ", motion.delayMs, " ms");
        CHECK(motion.presents > 300);
        CHECK(motion.worst < 0.03);
        CHECK(motion.delayMs < 1000 / vblankRate * 2 + 12);
    }
    SUBCASE("dungeon turn: frames of 2 and 3 vblanks") {
        const u32 vblanks[] = {2, 3};
        const Motion motion = measureMotion(vblanks, setEven);
        MESSAGE("worst ", motion.worst, " frames of ", motion.presents, " presents, delay ", motion.delayMs, " ms");
        CHECK(motion.presents > 300);
        CHECK(motion.worst < 0.03);
        CHECK(motion.delayMs < 1000 / vblankRate * 3 + 8);
    }
}
