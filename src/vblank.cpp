#include "vblank.h"
#include "game.h"
#include "stall.h"
#include <algorithm>
#include <utility>

namespace smt {
namespace {
using Clock = std::chrono::steady_clock;
const auto vblankPeriod = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / vblankRate));
}

void InterruptMask::lock() {
    if (owner.load(std::memory_order_relaxed) == std::this_thread::get_id()) {
        ++depth;
        return;
    }
    lockTimed();
    owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    depth = 1;
}

void InterruptMask::lockTimed() {
    if (mutex.try_lock())
        return;
    const StallTimer timer(StallKind::mask);
    mutex.lock();
}

void InterruptMask::unlock() {
    if (--depth || critical)
        return;
    owner.store({}, std::memory_order_relaxed);
    mutex.unlock();
}

void InterruptMask::enterCritical() {
    if (owner.load(std::memory_order_relaxed) == std::this_thread::get_id())
        return;
    lockTimed();
    owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    critical = true;
}

void InterruptMask::exitCritical() {
    if (owner.load(std::memory_order_relaxed) != std::this_thread::get_id() || !critical)
        return;
    critical = false;
    if (depth)
        return;
    owner.store({}, std::memory_order_relaxed);
    mutex.unlock();
}

InterruptMask::Hold InterruptMask::release() {
    if (owner.load(std::memory_order_relaxed) != std::this_thread::get_id())
        return {};
    const Hold hold{depth, critical};
    depth = 0;
    critical = false;
    owner.store({}, std::memory_order_relaxed);
    mutex.unlock();
    return hold;
}

void InterruptMask::restore(Hold hold) {
    if (!hold.depth && !hold.critical)
        return;
    mutex.lock();
    owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    depth = hold.depth;
    critical = hold.critical;
}

Vblank::Vblank(InterruptMask &mask, VblankPacing pacing) : mask(mask), pacing(pacing) {}

Vblank::~Vblank() { stop(); }

void Vblank::stop() {
    {
        std::lock_guard hold(mutex);
        stopping = true;
    }
    changed.notify_all();
    allowVblank();
    if (thread)
        thread->join();
}

void Vblank::allowVblank() {
    allowed.fetch_add(1);
    allowed.notify_all();
}

void Vblank::addHandler(VblankHandler handler, void *context, HandlerKind kind) {
    handlers.push_back({handler, context, kind});
}

void Vblank::start() { thread = std::make_unique<GameThread>([this] { run(); }); }

void Vblank::waitForCount(u32 target) {
    // Handlers need the mask, so a wait inside a critical section lets them run, as the PS1's would time out.
    const InterruptMask::Hold masked = mask.release();
    {
        const StallTimer timer(StallKind::vsync);
        std::unique_lock hold(mutex);
        this->target = target;
        waiting = static_cast<s32>(handled - target) < 0;
        changed.notify_all();
        changed.wait(hold, [&] { return static_cast<s32>(handled - target) >= 0 || stopping; });
        waiting = false;
    }
    waits.fetch_add(1, std::memory_order_relaxed);
    mask.restore(masked);
}

u32 Vblank::setCallback(u32 slot, u32 function) {
    if (slot >= callbackSlots)
        return 0;
    return callbacks[slot].exchange(function);
}

u32 Vblank::vsync(s32 mode) {
    const u32 now = getCount();
    const u32 lines = (now - lastWait) * linesPerVblank & 0xFFFF;
    if (mode < 0)
        return now;
    if (mode == 1)
        return lines;
    // Mode n > 1 waits until lastWait + n - 1, then for the vblank after it; mode 0 for the next one.
    const u32 due = lastWait + static_cast<u32>(std::max(mode, 1)) - 1;
    const u32 target = (static_cast<s32>(now - due) > 0 ? now : due) + 1;
    waitForCount(target);
    // The vblank waited for, as the PS1 returns at its interrupt: audio vblanks come in bursts (one device request
    // releases two), and the count read after waking can already be the next one, which would add a vblank to a frame.
    lastWait = target;
    return lines;
}

void Vblank::runHandlers() {
    for (const Handler &handler : handlers) {
        if (handler.kind == HandlerKind::gameMemory) {
            std::lock_guard masked(mask);
            handler.function(handler.context);
        } else
            handler.function(handler.context);
    }
    std::lock_guard masked(mask);
    for (const std::atomic<u32> &slot : callbacks) {
        if (const u32 callback = slot.load())
            reinterpret_cast<void (*)()>(static_cast<std::uintptr_t>(callback))();
    }
}

void Vblank::run() {
    setThreadName("vblank");
    auto next = Clock::now() + vblankPeriod;
    for (;;) {
        if (pacing == VblankPacing::audio) {
            // Each allowance runs one vblank, late ones in a row, so the sequencer loses no tick.
            allowed.wait(released);
        } else if (pacing == VblankPacing::timer) {
            std::unique_lock hold(mutex);
            changed.wait_until(hold, next, [&] { return stopping; });
        }
        {
            // A free vblank runs only while the game thread waits for one; it stops waiting at its target.
            std::unique_lock hold(mutex);
            if (pacing == VblankPacing::free)
                changed.wait(hold, [&] { return stopping || waiting; });
            if (stopping)
                return;
        }
        if (pacing == VblankPacing::audio)
            ++released;
        count.fetch_add(1, std::memory_order_relaxed);
        runHandlers();
        {
            std::lock_guard hold(mutex);
            handled = count.load(std::memory_order_relaxed);
            if (static_cast<s32>(handled - target) >= 0)
                waiting = false;
        }
        changed.notify_all();
        if (pacing == VblankPacing::timer) {
            next += vblankPeriod;
            const auto now = Clock::now();
            if (next < now) {
                dropped += static_cast<u64>((now - next) / vblankPeriod) + 1;
                next = now + vblankPeriod;
            }
        }
    }
}
}
