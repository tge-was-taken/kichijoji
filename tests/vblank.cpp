#include "compiler.h"
#include "vblank.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <doctest.h>

using namespace smt;

namespace {
struct Shared {
    std::atomic<u32> ticks = 0;  ///< timer vblanks run beside the test thread
    const Vblank *vblank = nullptr;
    bool countedFirst = true;  ///< the count advanced before every handler call
};

void tick(void *context) {
    auto &shared = *static_cast<Shared *>(context);
    ++shared.ticks;
    shared.countedFirst = shared.countedFirst && shared.vblank->getCount() == shared.ticks;
}
}

TEST_CASE("free vblanks run only for a waiter and stop at its target") {
    InterruptMask mask;
    Shared shared;
    Vblank vblank(mask, VblankPacing::free);
    shared.vblank = &vblank;
    vblank.addHandler(tick, &shared);
    vblank.start();
    for (u32 frame = 1; frame <= 100; ++frame) {
        vblank.waitForCount(vblank.getCount() + 2);
        REQUIRE(vblank.getCount() == frame * 2);
        REQUIRE(shared.ticks == frame * 2);
    }
    CHECK(shared.countedFirst);
    vblank.stop();
    CHECK(vblank.getCount() == 200);
}

TEST_CASE("timer vblanks follow the host clock") {
    InterruptMask mask;
    Shared shared;
    Vblank vblank(mask, VblankPacing::timer);
    shared.vblank = &vblank;
    vblank.addHandler(tick, &shared);
    const auto start = std::chrono::steady_clock::now();
    vblank.start();
    vblank.waitForCount(6);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    vblank.stop();
    CHECK(shared.ticks == vblank.getCount());
    // Six periods of 16.7 ms; the lower bound holds on any host, the upper one allows a slow sanitizer run.
    CHECK(elapsed >= std::chrono::duration<double>(5.9 / vblankRate));
    CHECK(elapsed < std::chrono::seconds(2));
}

TEST_CASE("stop wakes the waiter") {
    InterruptMask mask;
    Vblank vblank(mask, VblankPacing::timer);
    vblank.start();
    std::jthread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        vblank.stop();
    });
    vblank.waitForCount(1'000'000);
    CHECK(vblank.stopping);
}

namespace {
u32 callbackRuns = 0;
std::uintptr_t callbackStack = 0;
void gameCallback() {
    ++callbackRuns;
    callbackStack = reinterpret_cast<std::uintptr_t>(SMT_FRAME_ADDRESS());
}
}

TEST_CASE("VSync modes count vblanks as libetc does") {
    InterruptMask mask;
    Vblank vblank(mask, VblankPacing::free);
    vblank.start();
    CHECK(vblank.vsync(-1) == 0);
    vblank.vsync(0);
    CHECK(vblank.getCount() == 1);
    CHECK(vblank.vsync(-1) == 1);
    // VSync(1) returns the lines since the last wait without waiting.
    CHECK(vblank.vsync(1) == 0);
    // VSync(2) right after a wait: waits until lastWait + 1, then for one more vblank.
    vblank.vsync(2);
    CHECK(vblank.getCount() == 3);
    CHECK(vblank.vsync(1) == 0);
    // VSync(2) after one vblank passed has only the extra wait to do.
    vblank.waitForCount(vblank.getCount() + 1);
    CHECK(vblank.vsync(1) == linesPerVblank);
    vblank.vsync(2);
    CHECK(vblank.getCount() == 5);
    // VSync(4) waits until three vblanks passed since the last wait, then one more.
    vblank.vsync(4);
    CHECK(vblank.getCount() == 9);
    // VSync(n) never waits less than one vblank.
    vblank.waitForCount(vblank.getCount() + 10);
    vblank.vsync(2);
    CHECK(vblank.getCount() == 20);
    vblank.stop();
}

TEST_CASE("game callbacks run after the handlers, on a stack below 4 GiB") {
    InterruptMask mask;
    Vblank vblank(mask, VblankPacing::free);
    callbackRuns = 0;
    CHECK(vblank.setCallback(4, static_cast<u32>(reinterpret_cast<std::uintptr_t>(&gameCallback))) == 0);
    vblank.start();
    vblank.waitForCount(3);
    CHECK(callbackRuns == 3);
    CHECK(callbackStack <= UINT32_MAX);
    CHECK(vblank.setCallback(4, 0) != 0);
    vblank.waitForCount(5);
    CHECK(callbackRuns == 3);
    vblank.stop();
}

TEST_CASE("audio vblanks run one per allowance, late ones in a row") {
    InterruptMask mask;
    Shared shared;
    Vblank vblank(mask, VblankPacing::audio);
    shared.vblank = &vblank;
    vblank.addHandler(tick, &shared);
    vblank.start();
    // Allowances made before the wait each run one vblank.
    for (u32 i = 0; i < 5; ++i)
        vblank.allowVblank();
    vblank.waitForCount(5);
    CHECK(vblank.getCount() == 5);
    vblank.allowVblank();
    vblank.waitForCount(6);
    CHECK(shared.ticks == 6);
    CHECK(shared.countedFirst);
    vblank.stop();
    CHECK(vblank.getCount() == 6);
}

namespace {
// Allows vblanks once the game thread waits, so VSync reads a count the vblank thread has not advanced.
void allowWhenWaiting(Vblank &vblank, u32 vblanks) {
    for (;;) {
        {
            std::lock_guard hold(vblank.mutex);
            if (vblank.waiting)
                break;
        }
        std::this_thread::yield();
    }
    for (u32 i = 0; i < vblanks; ++i)
        vblank.allowVblank();
}
}

TEST_CASE("a VSync(2) frame stays two vblanks when audio vblanks come in a burst") {
    InterruptMask mask;
    Vblank vblank(mask, VblankPacing::audio);
    vblank.start();
    // One device request releases vblanks 1-3 at once; the wait for 2 ends with 3 already counted or about to be.
    {
        std::jthread device([&] { allowWhenWaiting(vblank, 3); });
        vblank.vsync(2);
    }
    while (vblank.getCount() < 3)
        std::this_thread::yield();
    // The next VSync(2) is due two vblanks after 2, at 4, not after 3.
    {
        std::jthread device([&] { allowWhenWaiting(vblank, 1); });
        vblank.vsync(2);
    }
    CHECK(vblank.getCount() == 4);
    vblank.stop();
}

TEST_CASE("a wait inside a critical section lets the handlers run") {
    InterruptMask mask;
    Shared shared;
    Vblank vblank(mask, VblankPacing::timer);
    shared.vblank = &vblank;
    vblank.addHandler(tick, &shared);
    vblank.start();
    mask.enterCritical();
    mask.enterCritical();  // the PS1 call does not count
    vblank.waitForCount(vblank.getCount() + 2);
    CHECK(shared.ticks >= 2);
    mask.exitCritical();
    mask.exitCritical();  // without a hold: nothing
    vblank.stop();
}

TEST_CASE("a critical section holds off game memory handlers") {
    InterruptMask mask;
    Shared shared;
    Vblank vblank(mask, VblankPacing::timer);
    shared.vblank = &vblank;
    vblank.addHandler(tick, &shared, HandlerKind::gameMemory);
    vblank.start();
    vblank.waitForCount(1);
    mask.enterCritical();
    const u32 ticks = shared.ticks;
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(shared.ticks == ticks);
    mask.exitCritical();
    vblank.waitForCount(vblank.getCount() + 1);
    CHECK(shared.ticks > ticks);
    vblank.stop();
}

TEST_CASE("the interrupt mask nests on its thread") {
    InterruptMask mask;
    mask.lock();
    mask.enterCritical();
    mask.lock();
    mask.unlock();
    mask.exitCritical();
    mask.unlock();
    bool taken = false;
    std::jthread other([&] {
        mask.lock();
        taken = true;
        mask.unlock();
    });
    other.join();
    CHECK(taken);
}
